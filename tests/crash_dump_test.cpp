// Crash evidence (crash_dump.hpp): the dump is complete, and a lock another thread holds only delays it (C-108).
//
// The modded boot crash left a 10.6 MB stellaris_mt_crash.dmp whose stream directory was never written (dbghelp's
// MiniDumpWriteDump, run inside the game), and the game froze. That freeze is not reproduced here: dbghelp completes
// beside the locks below too. What is checked is this file's own writer. A child process starts the evidence, has
// another thread take the loader's lock and the process heap's, and faults while that thread holds them (it lets go
// after two seconds, as a running thread would). The child must die of the fault within seconds, and its dump must
// read as a minidump: every stream in the directory, the exception and its address, the
// faulting thread's context, its stack from the stack pointer (holding the faulting routine's return address), and the
// module list with the child itself. It must also keep the last page of a writable section that VirtualQuery sees as
// more regions than the dump has records (B-39: the modded crash dumps lost the game's data that way). A heap report's
// dump, written while the process goes on, must read the same way, without an exception and with the reported block's
// memory.
// Usage: crash_dump_test.exe                 (the test)
//        crash_dump_test.exe fault <folder>  (the child)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include "crash_dump.hpp"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

std::wstring own_folder() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring folder(path, n);
    return folder.substr(0, folder.find_last_of(L'\\') + 1);
}

std::string read_file(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    std::string data;
    char buffer[1 << 16];
    DWORD got = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &got, nullptr) && got) data.append(buffer, got);
    CloseHandle(file);
    return data;
}

// ---- The child ----
HANDLE heap_held = nullptr;
using LoaderLock = LONG (NTAPI*)(ULONG, ULONG*, ULONG_PTR*);
using LoaderUnlock = LONG (NTAPI*)(ULONG, ULONG_PTR);
DWORD WINAPI hold_process_heap(void*) {
    // The locks a running thread holds for a moment: the process heap's, and the loader's (as at a thread's start or
    // exit, or a DLL's load). ntdll's own exports, looked up by name.
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto lock = reinterpret_cast<LoaderLock>(reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrLockLoaderLock")));
    const auto unlock = reinterpret_cast<LoaderUnlock>(reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrUnlockLoaderLock")));
    ULONG_PTR cookie = 0;
    const bool loader = lock && unlock && lock(0, nullptr, &cookie) >= 0;
    HeapLock(GetProcessHeap());
    SetEvent(heap_held);
    Sleep(2000);
    HeapUnlock(GetProcessHeap());
    if (loader) unlock(0, cookie);
    return 0;
}

__attribute__((noinline)) void fault_here() {
    *reinterpret_cast<volatile int*>(0x10) = 1;
}

// A writable section that VirtualQuery sees as many regions, as a module's data is once some of its pages are written:
// every other page read-only, more regions than the dump has records. Its last page holds a mark made from the child's
// process id, so no copy of the mark sits in the code the dump keeps around the instruction pointer.
constexpr std::size_t fragmented_pages = 512;
alignas(4096) unsigned char fragmented[fragmented_pages * 4096];
std::uint64_t tail_mark(DWORD process, int i) { return (i ? 0x4c4941542d474146ull : 0x5452454d47415246ull) ^ process; }

void fragment_data() {
    const std::uint64_t mark[2] = {tail_mark(GetCurrentProcessId(), 0), tail_mark(GetCurrentProcessId(), 1)};
    std::memcpy(fragmented + (fragmented_pages - 1) * 4096, mark, sizeof(mark));
    for (std::size_t page = 1; page < fragmented_pages; page += 2) {
        DWORD old = 0;
        VirtualProtect(fragmented + page * 4096, 4096, PAGE_READONLY, &old);
    }
}

int child(const wchar_t* folder) {
    fragment_data();
    if (!smt::install_crash_dump(folder)) return 3;
    heap_held = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE holder = CreateThread(nullptr, 0, &hold_process_heap, nullptr, 0, nullptr);
    if (!holder || WaitForSingleObject(heap_held, 10000) != WAIT_OBJECT_0) return 4;
    fault_here();
    return 5;
}

// ---- Reading a minidump ----
struct Dump {
    std::string bytes;
    bool ok = false;
    const MINIDUMP_SYSTEM_INFO* system = nullptr;
    const MINIDUMP_THREAD* thread = nullptr;
    const CONTEXT* context = nullptr;
    const MINIDUMP_EXCEPTION_STREAM* exception = nullptr;
    std::vector<const MINIDUMP_MODULE*> modules;
    std::vector<const MINIDUMP_MEMORY_DESCRIPTOR*> memory;
    int other_threads = 0, other_stacks = 0;

    template<class T> const T* at(std::uint64_t rva, std::uint64_t size = sizeof(T)) const {
        return rva + size <= bytes.size() ? reinterpret_cast<const T*>(bytes.data() + rva) : nullptr;
    }
    std::wstring name(RVA rva) const {
        const auto* length = at<ULONG32>(rva);
        if (!length || !at<char>(rva + 4, *length)) return {};
        return std::wstring(reinterpret_cast<const wchar_t*>(bytes.data() + rva + 4), *length / 2);
    }
    // The bytes the dump holds at `address`, or null.
    const unsigned char* memory_at(std::uint64_t address, std::uint64_t size) const {
        for (const auto* d : memory)
            if (address >= d->StartOfMemoryRange && address + size <= d->StartOfMemoryRange + d->Memory.DataSize)
                return at<unsigned char>(d->Memory.Rva + (address - d->StartOfMemoryRange), size);
        return nullptr;
    }
};

Dump parse(const std::string& bytes) {
    Dump d;
    d.bytes = bytes;
    const auto* header = d.at<MINIDUMP_HEADER>(0);
    if (!header || header->Signature != MINIDUMP_SIGNATURE || (header->Version & 0xffff) != MINIDUMP_VERSION) return d;
    const auto* directory = d.at<MINIDUMP_DIRECTORY>(header->StreamDirectoryRva, sizeof(MINIDUMP_DIRECTORY) * header->NumberOfStreams);
    if (!directory) return d;
    for (ULONG32 i = 0; i < header->NumberOfStreams; ++i) {
        const auto& s = directory[i];
        if (s.StreamType != UnusedStream && !d.at<char>(s.Location.Rva, s.Location.DataSize)) return d;
        switch (s.StreamType) {
        case SystemInfoStream: d.system = d.at<MINIDUMP_SYSTEM_INFO>(s.Location.Rva); break;
        case ThreadListStream: {
            const auto* count = d.at<ULONG32>(s.Location.Rva);
            if (count && *count >= 1) {
                d.thread = d.at<MINIDUMP_THREAD>(s.Location.Rva + 4);
                if (d.thread) d.context = d.at<CONTEXT>(d.thread->ThreadContext.Rva, d.thread->ThreadContext.DataSize);
                for (ULONG32 k = 1; k < *count; ++k)
                    if (const auto* t = d.at<MINIDUMP_THREAD>(s.Location.Rva + 4 + std::uint64_t{k} * sizeof(MINIDUMP_THREAD))) {
                        ++d.other_threads;
                        d.other_stacks += t->Stack.Memory.DataSize && d.at<char>(t->Stack.Memory.Rva, t->Stack.Memory.DataSize) ? 1 : 0;
                    }
            }
            break;
        }
        case ExceptionStream: d.exception = d.at<MINIDUMP_EXCEPTION_STREAM>(s.Location.Rva); break;
        case ModuleListStream: {
            const auto* count = d.at<ULONG32>(s.Location.Rva);
            for (ULONG32 k = 0; count && k < *count; ++k)
                if (const auto* m = d.at<MINIDUMP_MODULE>(s.Location.Rva + 4 + std::uint64_t{k} * sizeof(MINIDUMP_MODULE))) d.modules.push_back(m);
            break;
        }
        case MemoryListStream: {
            const auto* count = d.at<ULONG32>(s.Location.Rva);
            for (ULONG32 k = 0; count && k < *count; ++k) {
                const auto* m = d.at<MINIDUMP_MEMORY_DESCRIPTOR>(s.Location.Rva + 4 + std::uint64_t{k} * sizeof(MINIDUMP_MEMORY_DESCRIPTOR));
                if (!m || !d.at<char>(m->Memory.Rva, m->Memory.DataSize)) return d;
                d.memory.push_back(m);
            }
            break;
        }
        default: break;
        }
    }
    d.ok = d.system && d.thread && d.context && !d.modules.empty() && !d.memory.empty();
    return d;
}

const MINIDUMP_MODULE* module_named(const Dump& d, const wchar_t* tail) {
    for (const auto* m : d.modules) {
        const std::wstring name = d.name(m->ModuleNameRva);
        if (name.size() >= std::wcslen(tail) && _wcsicmp(name.c_str() + name.size() - std::wcslen(tail), tail) == 0) return m;
    }
    return nullptr;
}

bool inside(const MINIDUMP_MODULE* m, std::uint64_t address) {
    return m && address >= m->BaseOfImage && address < m->BaseOfImage + m->SizeOfImage;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wcscmp(argv[1], L"fault") == 0) return child(argv[2]);
    const std::wstring folder = own_folder() + L"crash_dump_test_evidence\\";
    CreateDirectoryW(folder.c_str(), nullptr);
    for (const wchar_t* name : {L"stellaris_mt_crash.dmp", L"stellaris_mt_heap.dmp", L"stellaris_mt_crash.log"})
        DeleteFileW((folder + name).c_str());

    // 1. A fault while another thread holds the loader's and the process heap's locks.
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    // The folder's trailing backslash is doubled: before the closing quote a single one would escape it.
    std::wstring command = L"\"" + std::wstring(self) + L"\" fault \"" + folder + L"\\\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    // No error dialog, no Windows Error Reporting wait: the child just dies of its fault.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process);
    check(started, "the child starts");
    const DWORD child_id = started ? process.dwProcessId : 0;
    if (started) {
        const ULONGLONG t0 = GetTickCount64();
        const DWORD waited = WaitForSingleObject(process.hProcess, 45000);
        const ULONGLONG ms = GetTickCount64() - t0;
        DWORD code = 0;
        GetExitCodeProcess(process.hProcess, &code);
        if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        check(waited == WAIT_OBJECT_0 && ms < 30000,
              "a fault while another thread holds the loader's and the process heap's locks must end the process within "
              "seconds (C-108)");
        check(code == 0xC0000005u, "the child dies of its own access violation");
        const Dump d = parse(read_file(folder + L"stellaris_mt_crash.dmp"));
        check(d.ok, "the crash dump reads as a minidump: its directory, system, thread, modules and memory (C-108)");
        if (d.ok) {
            const auto* exe = module_named(d, L"crash_dump_test.exe");
            check(exe != nullptr, "the module list names the child");
            check(module_named(d, L"ntdll.dll") != nullptr, "the module list names ntdll");
            check(exe && exe->CvRecord.DataSize > 0, "the child's module carries its debug record");
            check(d.exception && d.exception->ExceptionRecord.ExceptionCode == 0xC0000005u &&
                  d.exception->ExceptionRecord.NumberParameters >= 2 && d.exception->ExceptionRecord.ExceptionInformation[1] == 0x10,
                  "the exception stream holds the access violation and its address");
            check(d.exception && d.exception->ExceptionRecord.ExceptionAddress == d.context->Rip && inside(exe, d.context->Rip),
                  "the context is the faulting thread's, at the fault in the child");
            check(d.thread->Stack.StartOfMemoryRange <= d.context->Rsp &&
                  d.context->Rsp < d.thread->Stack.StartOfMemoryRange + d.thread->Stack.Memory.DataSize,
                  "the thread's stack starts at or below its stack pointer");
            bool return_address = false;
            for (std::uint64_t slot = d.context->Rsp; slot < d.context->Rsp + 256; slot += 8)
                if (const auto* word = d.memory_at(slot, 8)) {
                    std::uint64_t value;
                    std::memcpy(&value, word, 8);
                    return_address = return_address || (inside(exe, value) && value != d.context->Rip);
                }
            check(return_address, "the stack above the stack pointer holds a return address into the child");
            check(d.other_threads >= 1 && d.other_stacks == d.other_threads,
                  "the other thread (the one holding the locks) is listed, with its stack's memory");
            check(d.system->ProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 && d.system->MajorVersion >= 10,
                  "the system stream names x64 Windows");
            const std::uint64_t mark[2] = {tail_mark(child_id, 0), tail_mark(child_id, 1)};
            check(d.bytes.find(std::string(reinterpret_cast<const char*>(mark), sizeof(mark))) != std::string::npos,
                  "the dump keeps the last page of a writable section split into more regions than it has records (B-39: "
                  "the modded crash dumps lost the game's data and most of the DLL's)");
        }
        check(read_file(folder + L"stellaris_mt_crash.log").find("crash: exception 0xc0000005") != std::string::npos,
              "the crash line was written");
    }

    // 2. A heap report: the process goes on, and its dump holds the reported block.
    check(smt::install_crash_dump(folder.c_str()), "the evidence installs in the test");
    auto* block = static_cast<std::uint64_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    block[0] = 0x5245504f52544544ull;  // "DETROPER"
    smt::crash_dump_now("heap", reinterpret_cast<std::uintptr_t>(block));
    check(smt::crash_dumps_written() == 1, "the heap dump was written while the process went on");
    const Dump h = parse(read_file(folder + L"stellaris_mt_heap.dmp"));
    check(h.ok && !h.exception, "the heap dump reads as a minidump without an exception");
    if (h.ok) {
        const unsigned char* kept = h.memory_at(reinterpret_cast<std::uintptr_t>(block), 8);
        check(kept && std::memcmp(kept, block, 8) == 0, "the heap dump holds the reported block's bytes");
        check(h.thread->ThreadId == GetCurrentThreadId(), "the heap dump's thread is the one that reported");
    }

    if (failures) return 1;
    for (const wchar_t* name : {L"stellaris_mt_crash.dmp", L"stellaris_mt_heap.dmp", L"stellaris_mt_crash.log"})
        DeleteFileW((folder + name).c_str());
    RemoveDirectoryW(folder.c_str());
    std::printf("crash dump: a fault beside held loader and heap locks ends the process with a complete minidump; the "
                "heap report's dump holds the block\n");
    return 0;
}
