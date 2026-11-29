#include "crash_dump.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <initializer_list>

namespace smt {
namespace {
using WriteDump = BOOL (WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                 PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

constexpr std::size_t path_chars = 1024;
wchar_t dump_folder[path_chars];
WriteDump write_dump = nullptr;
HANDLE request_ready = nullptr, request_done = nullptr;
SRWLOCK request_lock = SRWLOCK_INIT;  // one dump at a time
SRWLOCK note_lock = SRWLOCK_INIT;
std::atomic<bool> installed{false}, crash_taken{false}, heap_taken{false};
std::atomic<unsigned> written{0};
DWORD dump_thread_id = 0;
std::uintptr_t own_start = 0, own_end = 0, game_start = 0, game_end = 0;

// The request the dump thread serves; written under request_lock.
struct Request {
    const char* kind;
    DWORD thread;
    EXCEPTION_POINTERS* exception;
    std::uintptr_t extra[20];  // addresses whose surrounding memory goes into the dump
    int extra_count;
} request;

// The memory regions the callback hands to MiniDumpWriteDump, worked out by the dump thread.
struct Range { std::uintptr_t base; ULONG size; };
Range ranges[24];
int range_count = 0, range_next = 0;

bool in_module(std::uintptr_t address, std::uintptr_t start, std::uintptr_t end) { return address >= start && address < end; }

void module_range(HMODULE module, std::uintptr_t& start, std::uintptr_t& end) {
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    start = base;
    end = base + nt->OptionalHeader.SizeOfImage;
}

// Up to 64 KiB around `address`, clipped to the committed, readable region that holds it.
void add_range(std::uintptr_t address) {
    if (range_count >= static_cast<int>(sizeof(ranges) / sizeof(ranges[0])) || address < 0x10000) return;
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) || region.State != MEM_COMMIT ||
        (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(region.Protect & 0xee))
        return;
    const auto lo = reinterpret_cast<std::uintptr_t>(region.BaseAddress), hi = lo + region.RegionSize;
    std::uintptr_t start = (address & ~std::uintptr_t{0xfff}) - 0x8000, end = start + 0x10000;
    if (start < lo || start > address) start = lo;
    if (end > hi) end = hi;
    if (end > start) ranges[range_count++] = {start, static_cast<ULONG>(end - start)};
}

BOOL CALLBACK dump_callback(PVOID, const PMINIDUMP_CALLBACK_INPUT input, PMINIDUMP_CALLBACK_OUTPUT output) {
    switch (input->CallbackType) {
    case ModuleCallback:
        // Data segments only for this DLL (mimalloc's and the features' state) and the game.
        if (!in_module(input->Module.BaseOfImage, own_start, own_end) && !in_module(input->Module.BaseOfImage, game_start, game_end))
            output->ModuleWriteFlags &= ~ModuleWriteDataSeg;
        return TRUE;
    case MemoryCallback:
        if (range_next >= range_count) return FALSE;
        output->MemoryBase = ranges[range_next].base;
        output->MemorySize = ranges[range_next].size;
        ++range_next;
        return TRUE;
    case IncludeThreadCallback:
    case IncludeModuleCallback:
    case ThreadCallback:
    case ThreadExCallback:
        return TRUE;
    default:
        return FALSE;
    }
}

void path_of(wchar_t* path, const wchar_t* name) {
    std::swprintf(path, path_chars, L"%ls%ls", dump_folder, name);
}

void serve(const Request& r) {
    range_count = range_next = 0;
    for (int i = 0; i < r.extra_count; ++i) add_range(r.extra[i]);
    if (r.exception && r.exception->ContextRecord) {
        const CONTEXT& c = *r.exception->ContextRecord;
        for (const DWORD64 value : {c.Rip, c.Rsp, c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.R8, c.R9, c.R10, c.R11, c.R12,
                                    c.R13, c.R14, c.R15})
            add_range(static_cast<std::uintptr_t>(value));
    }
    wchar_t name[64], path[path_chars];
    std::swprintf(name, 64, L"stellaris_mt_%hs.dmp", r.kind);
    path_of(path, name);
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION exception{r.thread, r.exception, FALSE};
    MINIDUMP_CALLBACK_INFORMATION callback{&dump_callback, nullptr};
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithDataSegs | MiniDumpWithIndirectlyReferencedMemory |
                                                 MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    if (write_dump(GetCurrentProcess(), GetCurrentProcessId(), file, type, r.exception ? &exception : nullptr, nullptr, &callback))
        written.fetch_add(1, std::memory_order_relaxed);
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

// Hands one dump to the dump thread and waits for it (a minute at most).
void take(const char* kind, EXCEPTION_POINTERS* exception, const std::uintptr_t* extra, int extra_count) {
    if (!installed.load(std::memory_order_acquire) || GetCurrentThreadId() == dump_thread_id) return;
    AcquireSRWLockExclusive(&request_lock);
    request.kind = kind;
    request.thread = GetCurrentThreadId();
    request.exception = exception;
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
    // dbghelp from the system folder by full path, never a copy planted beside the game.
    wchar_t system[MAX_PATH], path[MAX_PATH + 16];
    const UINT n = GetSystemDirectoryW(system, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    std::swprintf(path, MAX_PATH + 16, L"%ls\\dbghelp.dll", system);
    HMODULE dbghelp = LoadLibraryExW(path, nullptr, 0);
    if (!dbghelp) return false;
    write_dump = reinterpret_cast<WriteDump>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")));
    if (!write_dump) return false;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&install_crash_dump), &self))
        return false;
    module_range(self, own_start, own_end);
    module_range(GetModuleHandleW(nullptr), game_start, game_end);
    request_ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    request_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!request_ready || !request_done) return false;
    // A small stack is enough for MiniDumpWriteDump; the thread lives as long as the game.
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
