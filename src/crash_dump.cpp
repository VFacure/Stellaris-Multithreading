#include "crash_dump.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>  // the minidump format's types only: nothing in dbghelp.dll is loaded or called
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <initializer_list>
#include <tlhelp32.h>

namespace smt {
namespace {
using EnumModules = BOOL (WINAPI*)(HANDLE, HMODULE*, DWORD, LPDWORD);
using ModuleName = DWORD (WINAPI*)(HANDLE, HMODULE, LPWSTR, DWORD);
using GetVersion = LONG (WINAPI*)(OSVERSIONINFOW*);
using QueryThread = LONG (NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);

constexpr std::size_t path_chars = 1024;
wchar_t dump_folder[path_chars];
HANDLE request_ready = nullptr, request_done = nullptr;
SRWLOCK request_lock = SRWLOCK_INIT;  // one dump at a time
SRWLOCK note_lock = SRWLOCK_INIT;
std::atomic<bool> installed{false}, crash_taken{false}, heap_taken{false};
std::atomic<unsigned> written{0};
DWORD dump_thread_id = 0;
std::uintptr_t own_start = 0, own_end = 0, game_start = 0, game_end = 0;
// Read at install, so a dump calls nothing that takes the loader lock. The two module routines read the loader's list
// through ReadProcessMemory, without the loader lock.
EnumModules enum_modules = nullptr;
ModuleName module_file_name = nullptr;
SYSTEM_INFO system_info{};
QueryThread query_thread = nullptr;
OSVERSIONINFOW os_version{};

// The request the dump thread serves; written under request_lock by the thread that wants the dump.
struct Request {
    const char* kind;
    DWORD thread;
    std::uintptr_t teb, stack_base, stack_limit;
    bool has_record;
    EXCEPTION_RECORD record;
    alignas(16) CONTEXT context;
    std::uintptr_t extra[20];  // addresses whose surrounding memory goes into the dump
    int extra_count;
} request;

bool in_module(std::uintptr_t address, std::uintptr_t start, std::uintptr_t end) { return address >= start && address < end; }

void module_range(HMODULE module, std::uintptr_t& start, std::uintptr_t& end) {
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    start = base;
    end = base + nt->OptionalHeader.SizeOfImage;
}

// ---- The memory the dump keeps ----
struct Range { std::uintptr_t base; std::size_t size; };
constexpr int range_room = 192;
constexpr std::size_t data_room = std::size_t{96} << 20;  // all the memory one dump keeps
Range ranges[range_room];
int range_count = 0;
std::size_t range_bytes = 0;
Range stack{};  // the faulting thread's stack, kept apart: the thread record points at it
// Every other thread of the process, with the committed stack next to its limit (where its frames are), read from its
// TEB while it runs: none is suspended, so these are a moment's picture without a context.
struct Other { DWORD id; std::uintptr_t teb; Range stack; };
constexpr int other_room = 160;
constexpr std::size_t other_stack_room = 0x40000;
Other others[other_room];
int other_count = 0;

bool readable(const MEMORY_BASIC_INFORMATION& region) {
    return region.State == MEM_COMMIT && !(region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && (region.Protect & 0xee);
}

// A range that continues the last one kept extends it. A module's data section is many regions to VirtualQuery
// (pages written since load and pages not yet written differ in protection), and one record per region would use up the
// room before the game's own data is reached.
void keep(std::uintptr_t start, std::uintptr_t end) {
    if (end <= start || range_bytes >= data_room) return;
    if (end - start > data_room - range_bytes) end = start + (data_room - range_bytes);
    if (range_count && ranges[range_count - 1].base + ranges[range_count - 1].size == start) {
        ranges[range_count - 1].size += end - start;
    } else {
        if (range_count >= range_room) return;
        ranges[range_count++] = {start, end - start};
    }
    range_bytes += end - start;
}

// The committed, readable parts of [start, end).
void keep_span(std::uintptr_t start, std::uintptr_t end) {
    for (std::uintptr_t at = start; at < end;) {
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<const void*>(at), &region, sizeof(region))) return;
        const auto next = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;
        if (readable(region)) keep(at, next < end ? next : end);
        if (next <= at) return;
        at = next;
    }
}

// Up to 64 KiB around `address`, inside the committed, readable region that holds it.
void keep_around(std::uintptr_t address) {
    if (address < 0x10000) return;
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) || !readable(region)) return;
    const auto lo = reinterpret_cast<std::uintptr_t>(region.BaseAddress), hi = lo + region.RegionSize;
    std::uintptr_t start = (address & ~std::uintptr_t{0xfff}) - 0x8000, end = start + 0x10000;
    if (start < lo || start > address) start = lo;
    if (end > hi) end = hi;
    keep(start, end);
}

void keep_writable_sections(std::uintptr_t base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
        if (section->Characteristics & IMAGE_SCN_MEM_WRITE)
            keep_span(base + section->VirtualAddress, base + section->VirtualAddress + section->Misc.VirtualSize);
}

// Takes `reserved` (a thread's stack, described by its thread record) out of the kept ranges.
void cut(const Range& reserved) {
    if (!reserved.size) return;
    const std::uintptr_t s0 = reserved.base, s1 = reserved.base + reserved.size;
    for (int i = 0; i < range_count; ++i) {
        const std::uintptr_t start = ranges[i].base, end = start + ranges[i].size;
        if (end <= s0 || start >= s1) continue;
        const bool before = start < s0, after = end > s1;
        if (before && after && range_count < range_room) {
            for (int j = range_count; j > i + 1; --j) ranges[j] = ranges[j - 1];
            ++range_count;
            ranges[i + 1] = {s1, end - s1};
        }
        if (before) ranges[i] = {start, s0 - start};
        else if (after) ranges[i] = {s1, end - s1};
        else ranges[i].size = 0;
    }
    int n = 0;
    for (int i = 0; i < range_count; ++i)
        if (ranges[i].size) ranges[n++] = ranges[i];
    range_count = n;
}

// Sorted, merged, and without the threads' stacks (their records' own memory), so no byte is described twice.
void settle_ranges() {
    for (int i = 1; i < range_count; ++i)
        for (int j = i; j > 0 && ranges[j].base < ranges[j - 1].base; --j) {
            const Range t = ranges[j]; ranges[j] = ranges[j - 1]; ranges[j - 1] = t;
        }
    int n = 0;
    for (int i = 0; i < range_count; ++i) {
        std::uintptr_t start = ranges[i].base, end = start + ranges[i].size;
        if (n && start <= ranges[n - 1].base + ranges[n - 1].size) {
            const std::uintptr_t last = ranges[n - 1].base + ranges[n - 1].size;
            if (end > last) ranges[n - 1].size = end - ranges[n - 1].base;
            continue;
        }
        ranges[n++] = {start, end - start};
    }
    range_count = n;
    cut(stack);
    for (int i = 0; i < other_count; ++i) cut(others[i].stack);
}

// The committed part of [start, end) that holds its lowest page: a stack's live end, next to its limit.
Range committed_from(std::uintptr_t start, std::uintptr_t end) {
    MEMORY_BASIC_INFORMATION region{};
    if (start >= end || !VirtualQuery(reinterpret_cast<const void*>(start), &region, sizeof(region)) || !readable(region)) return {};
    std::uintptr_t stop = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;
    if (stop > end) stop = end;
    return stop > start ? Range{start, stop - start} : Range{};
}

void find_other_threads(DWORD faulting) {
    other_count = 0;
    if (!query_thread) return;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    const DWORD process = GetCurrentProcessId();
    for (BOOL more = Thread32First(snapshot, &entry); more && other_count < other_room; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process || entry.th32ThreadID == faulting || entry.th32ThreadID == dump_thread_id) continue;
        HANDLE thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
        if (!thread) continue;
        struct { LONG exit_status; PVOID teb; struct { HANDLE process, thread; } client; ULONG_PTR affinity; LONG priority, base_priority; } basic{};
        const bool known = query_thread(thread, 0 /* ThreadBasicInformation */, &basic, sizeof(basic), nullptr) >= 0 && basic.teb;
        CloseHandle(thread);
        if (!known) continue;
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(basic.teb, &region, sizeof(region)) || !readable(region)) continue;  // a thread that just ended
        const auto* tib = static_cast<const NT_TIB*>(basic.teb);
        const auto limit = reinterpret_cast<std::uintptr_t>(tib->StackLimit), base = reinterpret_cast<std::uintptr_t>(tib->StackBase);
        Range kept = base > limit ? committed_from(limit, base - limit > other_stack_room ? limit + other_stack_room : base) : Range{};
        if (kept.size > data_room - range_bytes) kept = {};
        range_bytes += kept.size;
        others[other_count++] = {entry.th32ThreadID, reinterpret_cast<std::uintptr_t>(basic.teb), kept};
    }
    CloseHandle(snapshot);
}

// ---- The minidump's metadata, laid out in one static buffer, then the memory written straight from the process ----
unsigned char meta[std::size_t{2} << 20];  // 512 modules with their names and debug records fit
std::size_t meta_used = 0;

template<class T> T* place(std::size_t align = 4) {
    meta_used = (meta_used + align - 1) & ~(align - 1);
    if (meta_used + sizeof(T) > sizeof(meta)) return nullptr;
    T* at = reinterpret_cast<T*>(meta + meta_used);
    std::memset(static_cast<void*>(at), 0, sizeof(T));
    meta_used += sizeof(T);
    return at;
}

RVA place_bytes(const void* bytes, std::size_t size) {
    meta_used = (meta_used + 3) & ~std::size_t{3};
    if (meta_used + size > sizeof(meta)) return 0;
    const RVA at = static_cast<RVA>(meta_used);
    std::memcpy(meta + meta_used, bytes, size);
    meta_used += size;
    return at;
}

// A MINIDUMP_STRING: its byte length, the UTF-16 text and a terminator.
RVA place_string(const wchar_t* text) {
    const std::size_t chars = text ? std::wcslen(text) : 0;
    meta_used = (meta_used + 3) & ~std::size_t{3};
    if (meta_used + 4 + (chars + 1) * 2 > sizeof(meta)) return 0;
    const RVA at = static_cast<RVA>(meta_used);
    const ULONG32 bytes = static_cast<ULONG32>(chars * 2);
    std::memcpy(meta + meta_used, &bytes, 4);
    if (chars) std::memcpy(meta + meta_used + 4, text, chars * 2);
    std::memset(meta + meta_used + 4 + chars * 2, 0, 2);
    meta_used += 4 + (chars + 1) * 2;
    return at;
}

template<class T> RVA rva_of(const T* at) { return static_cast<RVA>(reinterpret_cast<const unsigned char*>(at) - meta); }

// The module's CodeView record (its debug file's name and identity), when it has one.
void place_debug_record(std::uintptr_t base, MINIDUMP_MODULE& module) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& debug = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (!debug.VirtualAddress || debug.Size < sizeof(IMAGE_DEBUG_DIRECTORY)) return;
    const auto* entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + debug.VirtualAddress);
    for (DWORD i = 0; i < debug.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i)
        if (entries[i].Type == IMAGE_DEBUG_TYPE_CODEVIEW && entries[i].AddressOfRawData && entries[i].SizeOfData &&
            entries[i].SizeOfData <= 1024) {
            module.CvRecord.Rva = place_bytes(reinterpret_cast<const void*>(base + entries[i].AddressOfRawData), entries[i].SizeOfData);
            module.CvRecord.DataSize = module.CvRecord.Rva ? entries[i].SizeOfData : 0;
            return;
        }
}

HMODULE modules[512];
wchar_t module_path[MAX_PATH * 2];
unsigned char zeros[0x10000];

bool put(HANDLE file, const void* bytes, std::size_t size) {
    while (size) {
        const DWORD part = static_cast<DWORD>(size > 0x100000 ? 0x100000 : size);
        DWORD done = 0;
        if (!WriteFile(file, bytes, part, &done, nullptr) || done != part) return false;
        bytes = static_cast<const unsigned char*>(bytes) + part;
        size -= part;
    }
    return true;
}

// A block freed since it was kept cannot be read: its place in the file is filled with zeros, so every offset holds.
bool put_memory(HANDLE file, std::uintptr_t base, std::size_t size) {
    for (std::size_t done = 0; done < size;) {
        const std::size_t page = (base + done + 0x1000) & ~std::uintptr_t{0xfff};
        std::size_t part = page - (base + done);
        if (part > size - done) part = size - done;
        MEMORY_BASIC_INFORMATION region{};
        const bool ok = VirtualQuery(reinterpret_cast<const void*>(base + done), &region, sizeof(region)) && readable(region);
        if (!put(file, ok ? reinterpret_cast<const void*>(base + done) : zeros, part)) return false;
        done += part;
    }
    return true;
}

bool write_minidump(HANDLE file, const Request& r) {
    meta_used = 0;
    auto* header = place<MINIDUMP_HEADER>();
    constexpr ULONG32 stream_room = 5;
    auto* directory = reinterpret_cast<MINIDUMP_DIRECTORY*>(meta + meta_used);
    meta_used += sizeof(MINIDUMP_DIRECTORY) * stream_room;
    ULONG32 streams = 0;
    auto add_stream = [&](ULONG32 type, RVA at, ULONG32 size) {
        directory[streams].StreamType = type;
        directory[streams].Location = {size, at};
        ++streams;
    };

    // The system.
    auto* system = place<MINIDUMP_SYSTEM_INFO>();
    system->ProcessorArchitecture = system_info.wProcessorArchitecture;
    system->ProcessorLevel = system_info.wProcessorLevel;
    system->ProcessorRevision = system_info.wProcessorRevision;
    system->NumberOfProcessors = static_cast<UCHAR>(system_info.dwNumberOfProcessors > 255 ? 255 : system_info.dwNumberOfProcessors);
    system->ProductType = VER_NT_WORKSTATION;
    system->MajorVersion = os_version.dwMajorVersion;
    system->MinorVersion = os_version.dwMinorVersion;
    system->BuildNumber = os_version.dwBuildNumber;
    system->PlatformId = VER_PLATFORM_WIN32_NT;
    system->CSDVersionRva = place_string(L"");
    add_stream(SystemInfoStream, rva_of(system), sizeof(MINIDUMP_SYSTEM_INFO));

    // The faulting (or reporting) thread, as it stood.
    // Then every other thread, whose record has an empty context (ContextFlags 0): only its stack's memory is known.
    const RVA context_rva = place_bytes(&r.context, sizeof(CONTEXT));
    alignas(16) static CONTEXT no_context{};
    const RVA no_context_rva = place_bytes(&no_context, sizeof(CONTEXT));
    auto* threads = place<ULONG32>();
    *threads = static_cast<ULONG32>(1 + other_count);
    auto* thread = place<MINIDUMP_THREAD>();
    thread->ThreadId = r.thread;
    thread->Teb = r.teb;
    thread->ThreadContext = {static_cast<ULONG32>(sizeof(CONTEXT)), context_rva};
    thread->Stack.StartOfMemoryRange = stack.base;
    MINIDUMP_THREAD* other_records[other_room];
    for (int i = 0; i < other_count; ++i) {
        other_records[i] = place<MINIDUMP_THREAD>();
        if (!other_records[i]) return false;
        other_records[i]->ThreadId = others[i].id;
        other_records[i]->Teb = others[i].teb;
        other_records[i]->ThreadContext = {static_cast<ULONG32>(sizeof(CONTEXT)), no_context_rva};
        other_records[i]->Stack.StartOfMemoryRange = others[i].stack.base;
    }
    add_stream(ThreadListStream, rva_of(threads),
               static_cast<ULONG32>(sizeof(ULONG32) + sizeof(MINIDUMP_THREAD) * (1 + other_count)));

    if (r.has_record) {
        auto* exception = place<MINIDUMP_EXCEPTION_STREAM>();
        exception->ThreadId = r.thread;
        exception->ExceptionRecord.ExceptionCode = r.record.ExceptionCode;
        exception->ExceptionRecord.ExceptionFlags = r.record.ExceptionFlags;
        exception->ExceptionRecord.ExceptionAddress = reinterpret_cast<std::uintptr_t>(r.record.ExceptionAddress);
        exception->ExceptionRecord.NumberParameters = r.record.NumberParameters;
        for (DWORD i = 0; i < r.record.NumberParameters && i < EXCEPTION_MAXIMUM_PARAMETERS; ++i)
            exception->ExceptionRecord.ExceptionInformation[i] = r.record.ExceptionInformation[i];
        exception->ThreadContext = {static_cast<ULONG32>(sizeof(CONTEXT)), context_rva};
        add_stream(ExceptionStream, rva_of(exception), sizeof(MINIDUMP_EXCEPTION_STREAM));
    }

    // The modules, each with its file name and debug record.
    DWORD needed = 0;
    const HANDLE self = GetCurrentProcess();
    ULONG32 module_count = 0;
    if (enum_modules && enum_modules(self, modules, sizeof(modules), &needed))
        module_count = static_cast<ULONG32>((needed < sizeof(modules) ? needed : sizeof(modules)) / sizeof(HMODULE));
    auto* module_list = place<ULONG32>();
    *module_list = module_count;
    // The records stay together (the list's layout); their names and debug records follow them.
    const std::size_t records = meta_used;
    meta_used += sizeof(MINIDUMP_MODULE) * module_count;
    if (meta_used > sizeof(meta)) return false;
    std::memset(meta + records, 0, sizeof(MINIDUMP_MODULE) * module_count);
    for (ULONG32 i = 0; i < module_count; ++i) {
        auto& module = reinterpret_cast<MINIDUMP_MODULE*>(meta + records)[i];
        const auto base = reinterpret_cast<std::uintptr_t>(modules[i]);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        module.BaseOfImage = base;
        module.SizeOfImage = nt->OptionalHeader.SizeOfImage;
        module.CheckSum = nt->OptionalHeader.CheckSum;
        module.TimeDateStamp = nt->FileHeader.TimeDateStamp;
        module_path[0] = 0;
        if (module_file_name) module_file_name(self, modules[i], module_path, sizeof(module_path) / sizeof(module_path[0]));
        module.ModuleNameRva = place_string(module_path);
        place_debug_record(base, module);
    }
    add_stream(ModuleListStream, rva_of(module_list),
               static_cast<ULONG32>(sizeof(ULONG32) + sizeof(MINIDUMP_MODULE) * module_count));

    // The memory: the stack first, then every kept range. Their bytes follow the metadata, in this order.
    auto* memory_list = place<ULONG32>();
    int other_stacks = 0;
    for (int i = 0; i < other_count; ++i) other_stacks += others[i].stack.size ? 1 : 0;
    *memory_list = static_cast<ULONG32>(range_count + other_stacks + (stack.size ? 1 : 0));
    const std::size_t descriptors = meta_used;
    meta_used += sizeof(MINIDUMP_MEMORY_DESCRIPTOR) * *memory_list;
    if (meta_used > sizeof(meta)) return false;
    add_stream(MemoryListStream, rva_of(memory_list),
               static_cast<ULONG32>(sizeof(ULONG32) + sizeof(MINIDUMP_MEMORY_DESCRIPTOR) * *memory_list));
    std::uint64_t at = (meta_used + 15) & ~std::size_t{15};
    if (at + range_bytes > 0xffffffffull) return false;  // RVAs are 32 bits; range_bytes counts every stack too
    const std::size_t padding = at - meta_used;
    auto* descriptor = reinterpret_cast<MINIDUMP_MEMORY_DESCRIPTOR*>(meta + descriptors);
    if (stack.size) {
        *descriptor = {stack.base, {static_cast<ULONG32>(stack.size), static_cast<RVA>(at)}};
        thread->Stack.Memory = descriptor->Memory;
        at += stack.size;
        ++descriptor;
    }
    for (int i = 0; i < other_count; ++i) {
        if (!others[i].stack.size) continue;
        *descriptor = {others[i].stack.base, {static_cast<ULONG32>(others[i].stack.size), static_cast<RVA>(at)}};
        other_records[i]->Stack.Memory = descriptor->Memory;
        at += others[i].stack.size;
        ++descriptor;
    }
    for (int i = 0; i < range_count; ++i, ++descriptor) {
        *descriptor = {ranges[i].base, {static_cast<ULONG32>(ranges[i].size), static_cast<RVA>(at)}};
        at += ranges[i].size;
    }

    header->Signature = MINIDUMP_SIGNATURE;
    header->Version = MINIDUMP_VERSION;
    header->NumberOfStreams = streams;
    header->StreamDirectoryRva = sizeof(MINIDUMP_HEADER);
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const std::uint64_t ticks = (std::uint64_t{now.dwHighDateTime} << 32) | now.dwLowDateTime;
    header->TimeDateStamp = static_cast<ULONG32>(ticks / 10000000ull - 11644473600ull);
    header->Flags = MiniDumpWithDataSegs | MiniDumpWithIndirectlyReferencedMemory;
    // Unused directory slots are written as unused streams.
    for (ULONG32 i = streams; i < stream_room; ++i) directory[i] = {UnusedStream, {0, 0}};
    header->NumberOfStreams = stream_room;

    if (!put(file, meta, meta_used) || !put(file, zeros, padding)) return false;
    if (stack.size && !put_memory(file, stack.base, stack.size)) return false;
    for (int i = 0; i < other_count; ++i)
        if (others[i].stack.size && !put_memory(file, others[i].stack.base, others[i].stack.size)) return false;
    for (int i = 0; i < range_count; ++i)
        if (!put_memory(file, ranges[i].base, ranges[i].size)) return false;
    return true;
}

void path_of(wchar_t* path, const wchar_t* name) {
    std::swprintf(path, path_chars, L"%ls%ls", dump_folder, name);
}

void serve(const Request& r) {
    range_count = 0;
    range_bytes = 0;
    stack = {};
    // The thread's stack, from the page of its stack pointer to its base, at most 1 MiB.
    const std::uintptr_t rsp = static_cast<std::uintptr_t>(r.context.Rsp);
    if (r.stack_base > rsp) {
        std::uintptr_t start = rsp & ~std::uintptr_t{0xfff};
        if (r.stack_base - start > 0x100000) start = r.stack_base - 0x100000;
        keep_span(start, r.stack_base);
        if (range_count) {  // the committed part next to the base: the frames
            stack = ranges[range_count - 1];
            if (range_count > 1) {  // a guard page split it: keep the run that holds the stack pointer, if readable
                for (int i = 0; i < range_count; ++i)
                    if (ranges[i].base <= rsp && rsp < ranges[i].base + ranges[i].size) stack = ranges[i];
            }
            range_count = 0;
            range_bytes = stack.size;
        }
    }
    find_other_threads(r.thread);
    // The thread's TEB and the process's PEB, which debuggers read for the thread and the loaded modules.
    if (r.teb) {
        keep_span(r.teb, r.teb + 0x2000);
        keep_span(*reinterpret_cast<const std::uintptr_t*>(r.teb + 0x60), *reinterpret_cast<const std::uintptr_t*>(r.teb + 0x60) + 0x1000);
    }
    for (int i = 0; i < r.extra_count; ++i) keep_around(r.extra[i]);
    const CONTEXT& c = r.context;
    for (const DWORD64 value : {c.Rip, c.Rsp, c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.R8, c.R9, c.R10, c.R11, c.R12, c.R13,
                                c.R14, c.R15})
        keep_around(static_cast<std::uintptr_t>(value));
    keep_writable_sections(own_start);
    keep_writable_sections(game_start);
    settle_ranges();
    range_bytes = stack.size;
    for (int i = 0; i < other_count; ++i) range_bytes += others[i].stack.size;
    for (int i = 0; i < range_count; ++i) range_bytes += ranges[i].size;

    wchar_t name[64], path[path_chars];
    std::swprintf(name, 64, L"stellaris_mt_%hs.dmp", r.kind);
    path_of(path, name);
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    if (write_minidump(file, r)) written.fetch_add(1, std::memory_order_relaxed);
    CloseHandle(file);
}

DWORD WINAPI dump_thread(void*) {
    // Finite steps, never an infinite wait (tools/lifecycle_audit.py): the thread idles for the life of the game.
    for (;;) {
        const DWORD woke = WaitForSingleObject(request_ready, 60000);
        if (woke == WAIT_TIMEOUT) continue;
        if (woke != WAIT_OBJECT_0) return 0;
        serve(request);
        SetEvent(request_done);
    }
}

// Hands one dump to the dump thread and waits for it (a minute at most). `exception` is null for a report.
void take(const char* kind, EXCEPTION_POINTERS* exception, const std::uintptr_t* extra, int extra_count) {
    if (!installed.load(std::memory_order_acquire) || GetCurrentThreadId() == dump_thread_id) return;
    AcquireSRWLockExclusive(&request_lock);
    request.kind = kind;
    request.thread = GetCurrentThreadId();
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    request.teb = reinterpret_cast<std::uintptr_t>(tib);
    request.stack_base = reinterpret_cast<std::uintptr_t>(tib->StackBase);
    request.stack_limit = reinterpret_cast<std::uintptr_t>(tib->StackLimit);
    request.has_record = exception && exception->ExceptionRecord;
    if (request.has_record) request.record = *exception->ExceptionRecord;
    if (exception && exception->ContextRecord) request.context = *exception->ContextRecord;
    else RtlCaptureContext(&request.context);
    request.extra_count = 0;
    for (int i = 0; i < extra_count && i < 20; ++i) request.extra[request.extra_count++] = extra[i];
    ResetEvent(request_done);
    SetEvent(request_ready);
    WaitForSingleObject(request_done, 60000);
    ReleaseSRWLockExclusive(&request_lock);
}

const char* module_name(std::uintptr_t address) {
    if (in_module(address, own_start, own_end)) return "stellaris_mt.dll";
    if (in_module(address, game_start, game_end)) return "stellaris.exe";
    return "elsewhere";
}

std::uintptr_t module_base(std::uintptr_t address) {
    if (in_module(address, own_start, own_end)) return own_start;
    if (in_module(address, game_start, game_end)) return game_start;
    return 0;
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* pointers) {
    const EXCEPTION_RECORD& e = *pointers->ExceptionRecord;
    const DWORD code = e.ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto where = reinterpret_cast<std::uintptr_t>(e.ExceptionAddress);
    if (!module_base(where) || crash_taken.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
    const CONTEXT& c = *pointers->ContextRecord;
    char line[640];
    std::snprintf(line, sizeof(line),
                  "crash: exception 0x%08lx at %s+0x%llx, %s address 0x%llx, thread %lu; rax %llx rbx %llx rcx %llx rdx %llx "
                  "rsi %llx rdi %llx rsp %llx r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx",
                  code, module_name(where), static_cast<unsigned long long>(where - module_base(where)),
                  e.NumberParameters >= 2 ? (e.ExceptionInformation[0] == 1 ? "write" : e.ExceptionInformation[0] == 8 ? "execute" : "read") : "-",
                  static_cast<unsigned long long>(e.NumberParameters >= 2 ? e.ExceptionInformation[1] : 0), GetCurrentThreadId(),
                  c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.Rsp, c.R8, c.R9, c.R10, c.R11, c.R12, c.R13, c.R14, c.R15);
    crash_note(line);
    const std::uintptr_t fault = e.NumberParameters >= 2 ? static_cast<std::uintptr_t>(e.ExceptionInformation[1]) : 0;
    take("crash", pointers, &fault, fault ? 1 : 0);
    return EXCEPTION_CONTINUE_SEARCH;
}
}

bool install_crash_dump(const wchar_t* folder) noexcept {
    if (installed.load(std::memory_order_acquire) || !folder || std::wcslen(folder) + 32 >= path_chars) return false;
    std::wcscpy(dump_folder, folder);
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!kernel || !ntdll) return false;
    enum_modules = reinterpret_cast<EnumModules>(reinterpret_cast<void*>(GetProcAddress(kernel, "K32EnumProcessModules")));
    module_file_name = reinterpret_cast<ModuleName>(reinterpret_cast<void*>(GetProcAddress(kernel, "K32GetModuleFileNameExW")));
    GetNativeSystemInfo(&system_info);
    os_version.dwOSVersionInfoSize = sizeof(os_version);
    if (const auto version = reinterpret_cast<GetVersion>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion"))))
        version(&os_version);
    query_thread = reinterpret_cast<QueryThread>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQueryInformationThread")));
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&install_crash_dump), &self))
        return false;
    module_range(self, own_start, own_end);
    module_range(GetModuleHandleW(nullptr), game_start, game_end);
    request_ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    request_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!request_ready || !request_done) return false;
    // A small stack is enough: the dump's buffers are static. The thread lives as long as the game.
    HANDLE thread = CreateThread(nullptr, 256 * 1024, &dump_thread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, &dump_thread_id);
    if (!thread) return false;
    CloseHandle(thread);
    if (!AddVectoredExceptionHandler(0, &on_exception)) return false;
    installed.store(true, std::memory_order_release);
    return true;
}

void crash_note(const char* line) noexcept {
    if (!line || !dump_folder[0]) return;
    wchar_t path[path_chars];
    path_of(path, L"stellaris_mt_crash.log");
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char text[800];
    const int n = std::snprintf(text, sizeof(text), "%04u-%02u-%02u %02u:%02u:%02u.%03u %s\r\n", now.wYear, now.wMonth, now.wDay,
                                now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, line);
    if (n <= 0) return;
    AcquireSRWLockExclusive(&note_lock);
    // The first line of a game start replaces an older start's file; the later ones are appended.
    static bool started = false;
    HANDLE file = CreateFileW(path, started ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              started ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    started = started || file != INVALID_HANDLE_VALUE;
    if (file != INVALID_HANDLE_VALUE) {
        DWORD done = 0;
        WriteFile(file, text, static_cast<DWORD>(n < static_cast<int>(sizeof(text)) ? n : sizeof(text) - 1), &done, nullptr);
        CloseHandle(file);
    }
    ReleaseSRWLockExclusive(&note_lock);
}

void crash_dump_now(const char* kind, std::uintptr_t address) noexcept {
    const bool heap = kind && std::strcmp(kind, "heap") == 0;
    if (!heap && !(kind && std::strcmp(kind, "crash") == 0)) return;
    if ((heap ? heap_taken : crash_taken).exchange(true)) return;
    take(heap ? "heap" : "crash", nullptr, &address, address ? 1 : 0);
}

unsigned crash_dumps_written() noexcept { return written.load(std::memory_order_relaxed); }
}
