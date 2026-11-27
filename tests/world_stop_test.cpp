// The world stop for the save watch (Melchior, M-67; world_stop.hpp).
//
//   world_stop_test            runs the cases in a child process, and fails the child if it does not end in 60 s
//   world_stop_test cases      the cases themselves
//
// 1. The crash mechanism the stop exists for: a thread whose system call writes a page made read-only (the heap fence)
//    gets an error back (ReadFile: ERROR_NOACCESS), no exception. With the world stopped while the page is read-only,
//    that thread makes no call, so it meets no error, and it runs again afterwards.
// 2. Every other thread stands still while the world is stopped, and runs again after the resume; a second stop while
//    one is in place is refused; a second resume is harmless.
// 3. A thread that holds a heap's lock when the stop comes: the stop lets it go and tries again, and the stopping thread
//    can then allocate from that heap while the world is stopped (no deadlock, no early resume). A private heap, so the
//    probe is what finds it (reading the thread list takes the process heap's lock itself); and the process heap, which
//    the stop must also come through.
// 4. A thread that holds the loader lock: the same, counted as a loader retry.
// 5. The watchdog, no progress: the stopping thread blocks on a lock a suspended thread holds; the watchdog resumes the
//    world, the holder lets the lock go, and the stopping thread goes on.
// 6. The watchdog, the deadline: a stopping thread that keeps running past the deadline gets the world resumed.
// 7. A thread that keeps starting threads: once the world is stopped, no new thread runs.
// 8. A thread that is nearly always inside a 32 MB file read (a long system call that copies into user memory): the stop
//    returns only once it has stopped, so making its buffer read-only during the stop never fails a read.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "world_stop.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

static void check(bool ok, const std::string& why) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", why.c_str());
        std::exit(1);
    }
}

// ---- 1. a system call into a read-only page ----
static unsigned char* page = nullptr;
static HANDLE source_file = INVALID_HANDLE_VALUE;
static std::atomic<long> reads{0}, read_errors{0};
static std::atomic<bool> reader_on{true};
static DWORD WINAPI reader(void*) {
    while (reader_on) {
        DWORD got = 0;
        OVERLAPPED at{};
        if (ReadFile(source_file, page, 512, &got, &at)) ++reads;
        else if (GetLastError() == ERROR_NOACCESS) ++read_errors;
    }
    return 0;
}
static void protect(DWORD protection) {
    DWORD old = 0;
    check(VirtualProtect(page, 0x1000, protection, &old) != 0, "VirtualProtect");
}

// ---- 2. a counting thread ----
static std::atomic<long long> ticks{0};
static std::atomic<bool> ticker_on{true};
static DWORD WINAPI ticker(void*) {
    while (ticker_on) ++ticks;
    return 0;
}

// ---- 3. a heap lock holder; 4. a loader lock holder ----
static HANDLE holding = nullptr;  // set once the holder holds its lock
static HANDLE held_heap = nullptr;
static DWORD WINAPI heap_holder(void*) {
    HeapLock(held_heap);
    SetEvent(holding);
    Sleep(150);
    HeapUnlock(held_heap);
    return 0;
}
using LdrLock = LONG(NTAPI*)(ULONG, ULONG*, ULONG_PTR*);
using LdrUnlock = LONG(NTAPI*)(ULONG, ULONG_PTR);
static LdrLock lock_loader = nullptr;
static LdrUnlock unlock_loader = nullptr;
static DWORD WINAPI loader_holder(void*) {
    ULONG_PTR cookie = 0;
    check(lock_loader(0, nullptr, &cookie) >= 0, "LdrLockLoaderLock");
    SetEvent(holding);
    Sleep(150);
    unlock_loader(0, cookie);
    return 0;
}

// ---- 5. a lock holder the stop suspends ----
static CRITICAL_SECTION shared_lock;
static DWORD WINAPI lock_holder(void*) {
    EnterCriticalSection(&shared_lock);
    SetEvent(holding);
    Sleep(400);
    LeaveCriticalSection(&shared_lock);
    return 0;
}

// ---- 7. a thread that keeps starting threads ----
static std::atomic<long> born{0};
static std::atomic<bool> spawner_on{true};
static std::atomic<long> alive{0};  // at most 32 children at once, so the test makes no thread storm
// Each child counts for about 5 ms: one the stop missed would still be counting while the world is stopped.
static DWORD WINAPI child_thread(void*) {
    const ULONGLONG until = GetTickCount64() + 5;
    while (GetTickCount64() < until) ++born;
    --alive;
    return 0;
}
static DWORD WINAPI spawner(void*) {
    while (spawner_on) {
        if (alive < 32) {
            ++alive;
            if (HANDLE t = CreateThread(nullptr, 0, &child_thread, nullptr, 0, nullptr)) CloseHandle(t);
            else --alive;
        }
        Sleep(0);
    }
    return 0;
}

// ---- 8. a thread that is mostly inside a long system call that writes user memory ----
constexpr DWORD big_read = 32u << 20;
static unsigned char* big_buffer = nullptr;
static HANDLE big_file = INVALID_HANDLE_VALUE;
static std::atomic<long> big_reads{0}, big_errors{0};
static std::atomic<bool> big_on{true};
static DWORD WINAPI big_reader(void*) {
    while (big_on) {
        DWORD got = 0;
        OVERLAPPED at{};
        if (ReadFile(big_file, big_buffer, big_read, &got, &at)) ++big_reads;
        else ++big_errors;
    }
    return 0;
}

static HANDLE start(LPTHREAD_START_ROUTINE routine) {
    HANDLE t = CreateThread(nullptr, 0, routine, nullptr, 0, nullptr);
    check(t != nullptr, "CreateThread");
    return t;
}

static int cases() {
    smt::configure_world_stop(200, 60000);
    holding = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    // 1.
    page = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    check(page != nullptr, "VirtualAlloc");
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    source_file = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(source_file != INVALID_HANDLE_VALUE, "open a file to read");
    HANDLE reading = start(&reader);
    while (reads < 10) Sleep(1);
    protect(PAGE_READONLY);
    Sleep(200);
    protect(PAGE_READWRITE);
    // A read that failed just before the page opened again is counted a moment later: let it land before the baseline.
    Sleep(50);
    check(read_errors > 0, "the hazard: a read into a read-only page fails with ERROR_NOACCESS, and does not trip");
    const long errors_before = read_errors;
    // Many short rounds: a stop that returned while the reader was still inside its read would show here.
    for (int round = 0; round < 200; ++round) {
        check(smt::stop_world(), "case 1: the world stops");
        protect(PAGE_READONLY);
        Sleep(2);
        protect(PAGE_READWRITE);
        smt::resume_world();
    }
    check(read_errors == errors_before, "case 1: with the world stopped, no read meets the read-only page (" +
                                            std::to_string(read_errors - errors_before) + " did)");
    const long reads_after = reads;
    Sleep(50);
    check(reads > reads_after, "case 1: the reader runs again after the resume");
    reader_on = false;
    WaitForSingleObject(reading, 5000);
    CloseHandle(reading);

    // 2.
    HANDLE counting = start(&ticker);
    while (ticks < 1000) Sleep(1);
    check(smt::stop_world(), "case 2: the world stops");
    check(smt::world_stopped(), "case 2: the stop is in place");
    check(!smt::stop_world(), "case 2: a second stop while one is in place is refused");
    const long long frozen = ticks;
    Sleep(50);
    check(ticks == frozen, "case 2: another thread stands still while the world is stopped");
    smt::resume_world();
    smt::resume_world();
    check(!smt::world_stopped(), "case 2: the resume ends the stop");
    Sleep(50);
    check(ticks > frozen, "case 2: the other thread runs again after the resume");
    smt::WorldStopTotals totals = smt::world_stop_totals();
    check(totals.most_threads >= 1 && totals.resumed_early == 0, "case 2: the stop counted its threads, nothing resumed early");

    // 3.
    held_heap = HeapCreate(0, 0, 0);
    check(held_heap != nullptr, "HeapCreate");
    HANDLE heap = start(&heap_holder);
    WaitForSingleObject(holding, 5000);
    check(smt::stop_world(), "case 3: the world stops once the private heap's lock is let go");
    void* block = HeapAlloc(held_heap, 0, 4096);  // the heap the suspended thread held, while the world is stopped
    HeapFree(held_heap, 0, block);
    smt::resume_world();
    totals = smt::world_stop_totals();
    check(totals.heap_retries >= 1, "case 3: the stop saw the held heap lock and tried again");
    check(totals.resumed_early == 0, "case 3: no early resume (the stopping thread could allocate at once)");
    WaitForSingleObject(heap, 5000);
    CloseHandle(heap);
    held_heap = GetProcessHeap();
    heap = start(&heap_holder);
    WaitForSingleObject(holding, 5000);
    check(smt::stop_world(), "case 3: the world stops once the process heap's lock is let go");
    std::free(std::malloc(4096));  // the process heap, while the world is stopped
    smt::resume_world();
    check(smt::world_stop_totals().resumed_early == 0, "case 3: no early resume over the process heap either");
    WaitForSingleObject(heap, 5000);
    CloseHandle(heap);

    // 4.
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    lock_loader = reinterpret_cast<LdrLock>(reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrLockLoaderLock")));
    unlock_loader = reinterpret_cast<LdrUnlock>(reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrUnlockLoaderLock")));
    check(lock_loader && unlock_loader, "the loader lock routines");
    HANDLE loader = start(&loader_holder);
    WaitForSingleObject(holding, 5000);
    check(smt::stop_world(), "case 4: the world stops once the loader lock is let go");
    smt::resume_world();
    totals = smt::world_stop_totals();
    check(totals.loader_retries >= 1 && totals.resumed_early == 0, "case 4: the stop saw the held loader lock and tried again");
    WaitForSingleObject(loader, 5000);
    CloseHandle(loader);

    // 5.
    InitializeCriticalSection(&shared_lock);
    HANDLE holder = start(&lock_holder);
    WaitForSingleObject(holding, 5000);
    check(smt::stop_world(), "case 5: the world stops");
    EnterCriticalSection(&shared_lock);  // held by a suspended thread: only the watchdog lets this through
    LeaveCriticalSection(&shared_lock);
    totals = smt::world_stop_totals();
    check(totals.resumed_early == 1 && !smt::world_stopped(), "case 5: the watchdog resumed the world when the stopping thread stood still");
    smt::resume_world();
    WaitForSingleObject(holder, 5000);
    CloseHandle(holder);

    // 6.
    smt::configure_world_stop(60000, 300);
    check(smt::stop_world(), "case 6: the world stops");
    const ULONGLONG spin_until = GetTickCount64() + 800;
    while (GetTickCount64() < spin_until) {}
    totals = smt::world_stop_totals();
    check(totals.resumed_early == 2 && !smt::world_stopped(), "case 6: the watchdog resumed the world at the deadline");
    smt::resume_world();
    smt::configure_world_stop(200, 60000);

    // 7.
    HANDLE spawning = start(&spawner);
    while (born < 100) Sleep(1);
    for (int round = 0; round < 20; ++round) {
        if (!smt::stop_world()) continue;  // a refusal stops nothing, which is allowed
        const long seen = born;
        Sleep(20);
        const long after = born;
        smt::resume_world();
        check(after == seen, "case 7: no new thread runs while the world is stopped");
    }
    spawner_on = false;
    WaitForSingleObject(spawning, 5000);
    CloseHandle(spawning);
    while (alive > 0) Sleep(1);  // the last children end
    Sleep(20);

    // 8. SuspendThread returns while the reader is inside its 32 MB copy; only its state says when it has stopped.
    wchar_t folder[MAX_PATH], big_path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    check(GetTempFileNameW(folder, L"wst", 0, big_path) != 0, "a temporary file");
    big_buffer = static_cast<unsigned char*>(VirtualAlloc(nullptr, big_read, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    check(big_buffer != nullptr, "VirtualAlloc 32 MB");
    for (DWORD i = 0; i < big_read; i += 4096) big_buffer[i] = static_cast<unsigned char>(i >> 12);
    HANDLE writing = CreateFileW(big_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    DWORD put = 0;
    check(writing != INVALID_HANDLE_VALUE && WriteFile(writing, big_buffer, big_read, &put, nullptr) && put == big_read, "write the temporary file");
    CloseHandle(writing);
    big_file = CreateFileW(big_path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(big_file != INVALID_HANDLE_VALUE, "open the temporary file");
    HANDLE big = start(&big_reader);
    while (big_reads < 3) Sleep(1);
    check(big_errors == 0, "case 8: the reads pass with the buffer open");
    long stopped_rounds = 0;
    for (int round = 0; round < 100; ++round) {
        if (!smt::stop_world()) continue;
        ++stopped_rounds;
        DWORD old = 0;
        check(VirtualProtect(big_buffer, big_read, PAGE_READONLY, &old) != 0, "protect the big buffer");
        Sleep(1);
        check(VirtualProtect(big_buffer, big_read, PAGE_READWRITE, &old) != 0, "open the big buffer");
        smt::resume_world();
        Sleep(3);
    }
    big_on = false;
    WaitForSingleObject(big, 10000);
    CloseHandle(big);
    CloseHandle(big_file);
    DeleteFileW(big_path);
    totals = smt::world_stop_totals();
    check(stopped_rounds >= 50, "case 8: most stops come through (" + std::to_string(stopped_rounds) + " of 100; settle retries " +
                                    std::to_string(totals.settle_retries) + ", heap " + std::to_string(totals.heap_retries) + ", loader " +
                                    std::to_string(totals.loader_retries) + ", refused " + std::to_string(totals.refused) + ": list " +
                                    std::to_string(totals.list_failures) + ", probe " + std::to_string(totals.probe_failures) +
                                    ", still appearing " + std::to_string(totals.still_appearing) + ", last list failure " + std::to_string(totals.last_list_failure) + ")");
    check(big_errors == 0, "case 8: no read inside its copy meets the read-only buffer (" + std::to_string(big_errors) + " did)");

    ticker_on = false;
    WaitForSingleObject(counting, 5000);
    CloseHandle(counting);
    totals = smt::world_stop_totals();
    std::printf("world_stop_test: a read into a read-only page fails (%ld times) and never while the world is stopped; others stand "
                "still and run again; heap lock (%llu retries) and loader lock (%llu) holders let go first; the watchdog resumes on "
                "no progress and at the deadline (%llu); no thread starts while stopped (%llu stops, %llu refused)\n",
                static_cast<long>(errors_before), static_cast<unsigned long long>(totals.heap_retries),
                static_cast<unsigned long long>(totals.loader_retries), static_cast<unsigned long long>(totals.resumed_early),
                static_cast<unsigned long long>(totals.stops), static_cast<unsigned long long>(totals.refused));
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "cases") return cases();
    check(argc == 1, "usage: world_stop_test");
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    std::string command = "\"" + std::string(self) + "\" cases";
    STARTUPINFOA startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION child{};
    check(CreateProcessA(self, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &child) != 0, "start the cases");
    // A hang is the failure this test exists to catch: the cases get 60 s.
    if (WaitForSingleObject(child.hProcess, 60000) != WAIT_OBJECT_0) {
        TerminateProcess(child.hProcess, 3);
        check(false, "the cases did not finish in 60 s (a deadlock)");
    }
    DWORD code = 1;
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    check(code == 0, "the cases pass (exit " + std::to_string(code) + ")");
    return 0;
}
