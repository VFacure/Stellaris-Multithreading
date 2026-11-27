#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "world_stop.hpp"
#include <cstddef>
#include <cstring>

namespace smt {
namespace {
constexpr std::size_t maximum_threads = 1024;
constexpr std::size_t maximum_heaps = 1024;
constexpr int maximum_tries = 20;
constexpr int snapshot_passes = 8;
constexpr DWORD probe_wait_ms = 100;        // a heap lock not taken by then is held by a suspended thread
constexpr DWORD probe_give_up_ms = 10000;   // a probe that never ends: no stop is tried again
constexpr DWORD settle_wait_ms = 250;       // a suspended thread not in its suspended wait by then is let go
constexpr DWORD watch_poll_ms = 10;
constexpr DWORD idle_wait_ms = 1000;        // the watchdog waits in finite steps (no infinite wait in the DLL)

// The system's process and thread list (NtQuerySystemInformation, class 5), x64 layouts: a process record is 0x100
// bytes, its UniqueProcessId at +0x50 and its thread count at +0x4, followed by its thread records of 0x50 bytes each:
// the thread id at +0x30, the state at +0x44 and the wait reason at +0x48. A thread stopped by SuspendThread is
// waiting (state 5) for the reason Suspended (5). SuspendThread only queues that wait, and GetThreadContext can return
// while a thread is still inside a system call (a file system call runs with such requests held back), still writing
// user memory. Only the state says it has stopped. The list goes into memory of its own (VirtualAlloc), so reading it
// takes no heap lock, and the stop's own thread is looked for in it, which checks the layout.
using QuerySystem = LONG(NTAPI*)(ULONG, void*, ULONG, ULONG*);
QuerySystem query_system = nullptr;
constexpr ULONG process_information_class = 5;
constexpr LONG length_mismatch = static_cast<LONG>(0xC0000004);
constexpr std::size_t process_record = 0x100, thread_record = 0x50;
constexpr ULONG waiting_state = 5, suspended_reason = 5;
unsigned char* list = nullptr;
std::size_t list_bytes = 0;
// Why the list last failed: 1 no memory, 2 no record of this process, 3 it kept growing, 4 no record of the stopping
// thread, 5 no room for more threads, otherwise the system call's status.
std::uint32_t list_why = 0;

// One stop at a time: `stop_lock` is held for the whole of stop_world, which waits on the watchdog. `lock` is never held
// across a wait: it guards the published stop, the watched thread, the totals and the limits, and is taken briefly.
// The suspended list belongs to stop_world while it runs, then (once published) to whoever resumes, under `lock`.
SRWLOCK stop_lock = SRWLOCK_INIT;
SRWLOCK lock = SRWLOCK_INIT;
bool stopped = false;
std::uint64_t generation = 0;
HANDLE suspended[maximum_threads];
DWORD suspended_ids[maximum_threads];
std::size_t suspended_count = 0;
HANDLE watched = nullptr;   // the stopping thread, read for its cycles
ULONGLONG stopped_at = 0;
WorldStopTotals totals{};
std::uint32_t stall_limit = 2000, deadline_limit = 60000;
bool watchdog_broken = false;

// The watchdog, started once before any stop. It probes the heap locks when asked, and watches each stop.
SRWLOCK start_lock = SRWLOCK_INIT;
HANDLE watchdog = nullptr;
DWORD watchdog_id = 0;
HANDLE probe_request = nullptr, probe_done = nullptr, watch_request = nullptr;
HANDLE heaps[maximum_heaps];         // the watchdog's alone
volatile LONG probe_whole = 0;       // the last probe reached every heap

template <class T> T field(const unsigned char* at, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, at + offset, sizeof value);
    return value;
}

// Reads the list, growing its memory as the system asks. Null when it cannot be read.
const unsigned char* own_process_record() noexcept {
    for (int tries = 0; tries < 8; ++tries) {
        ULONG needed = 0;
        const LONG status = list ? query_system(process_information_class, list, static_cast<ULONG>(list_bytes), &needed) : length_mismatch;
        if (status == length_mismatch) {
            if (list) VirtualFree(list, 0, MEM_RELEASE);
            list_bytes = (static_cast<std::size_t>(needed) + 0x40000) * 2;
            list = static_cast<unsigned char*>(VirtualAlloc(nullptr, list_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            if (!list) { list_bytes = 0; list_why = 1; return nullptr; }
            continue;
        }
        if (status < 0) { list_why = static_cast<std::uint32_t>(status); return nullptr; }
        const auto self = static_cast<std::uintptr_t>(GetCurrentProcessId());
        for (const unsigned char* at = list;;) {
            if (field<std::uintptr_t>(at, 0x50) == self) return at;
            const ULONG next = field<ULONG>(at, 0);
            if (!next) { list_why = 2; return nullptr; }
            at += next;
        }
    }
    list_why = 3;
    return nullptr;
}
DWORD thread_id(const unsigned char* process, ULONG i) noexcept {
    return static_cast<DWORD>(field<std::uintptr_t>(process + process_record + i * thread_record, 0x30));
}
// The record of `self` must be in the list: a check of the layout above.
bool holds(const unsigned char* process, DWORD self) noexcept {
    const ULONG count = field<ULONG>(process, 0x4);
    for (ULONG i = 0; i < count; ++i)
        if (thread_id(process, i) == self) return true;
    return false;
}

bool known(DWORD id) noexcept {
    for (std::size_t i = 0; i < suspended_count; ++i)
        if (suspended_ids[i] == id) return true;
    return false;
}

// Suspends every thread of the process not suspended yet, but `self` and the watchdog. `added` says whether it found one.
// False when the list cannot be read or has no room left.
bool suspend_new(DWORD self, bool& added) noexcept {
    added = false;
    const unsigned char* process = own_process_record();
    if (!process) return false;
    if (!holds(process, self)) { list_why = 4; return false; }
    const ULONG count = field<ULONG>(process, 0x4);
    for (ULONG i = 0; i < count; ++i) {
        const DWORD id = thread_id(process, i);
        if (id == self || id == watchdog_id || known(id)) continue;
        if (suspended_count == maximum_threads) { list_why = 5; return false; }
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
        if (!thread) continue;  // it has ended
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) { CloseHandle(thread); continue; }
        suspended[suspended_count] = thread;
        suspended_ids[suspended_count] = id;
        ++suspended_count;
        added = true;
    }
    return true;
}

// Whether every suspended thread is in its suspended wait now (a thread that has ended counts as stopped). -1: the list
// cannot be read.
int all_settled(DWORD self) noexcept {
    const unsigned char* process = own_process_record();
    if (!process) return -1;
    if (!holds(process, self)) { list_why = 4; return -1; }
    const ULONG count = field<ULONG>(process, 0x4);
    for (ULONG i = 0; i < count; ++i) {
        const unsigned char* thread = process + process_record + i * thread_record;
        if (!known(thread_id(process, i))) continue;
        if (field<ULONG>(thread, 0x44) != waiting_state || field<ULONG>(thread, 0x48) != suspended_reason) return 0;
    }
    return 1;
}

void resume_all() noexcept {
    for (std::size_t i = suspended_count; i-- > 0;) {
        ResumeThread(suspended[i]);
        CloseHandle(suspended[i]);
    }
    suspended_count = 0;
}

// The loader lock (PEB +0x110, an RTL_CRITICAL_SECTION whose owning thread id is at +0x10), held by another thread.
bool loader_lock_held_by_other(DWORD self) noexcept {
    const auto* teb = reinterpret_cast<const unsigned char*>(NtCurrentTeb());
    const auto* peb = *reinterpret_cast<const unsigned char* const*>(teb + 0x60);
    const auto* loader = peb ? *reinterpret_cast<const unsigned char* const*>(peb + 0x110) : nullptr;
    if (!loader) return false;
    const auto owner = *reinterpret_cast<const volatile std::uintptr_t*>(loader + 0x10);
    return owner != 0 && owner != self;
}

// The watchdog's probe: every heap's lock, taken and given back. It allocates nothing.
void probe_heaps() noexcept {
    const DWORD count = GetProcessHeaps(static_cast<DWORD>(maximum_heaps), heaps);
    const DWORD reach = count <= maximum_heaps ? count : static_cast<DWORD>(maximum_heaps);
    for (DWORD i = 0; i < reach; ++i)
        if (HeapLock(heaps[i])) HeapUnlock(heaps[i]);
    InterlockedExchange(&probe_whole, count != 0 && count <= maximum_heaps ? 1 : 0);
}

void resume_from_watchdog(std::uint64_t seen) noexcept;

// One stop, watched until it ends: the stopped-for thread's cycles must move, and the stop must not outlast the deadline.
void watch_stop() noexcept {
    AcquireSRWLockShared(&lock);
    const bool active = stopped;
    const std::uint64_t seen = generation;
    const ULONGLONG started = stopped_at;
    const std::uint32_t stall = stall_limit, deadline = deadline_limit;
    ULONG64 last = 0;
    if (active) QueryThreadCycleTime(watched, &last);
    ReleaseSRWLockShared(&lock);
    if (!active) return;
    ULONGLONG progress = GetTickCount64();
    for (;;) {
        Sleep(watch_poll_ms);
        ULONG64 cycles = 0;
        AcquireSRWLockShared(&lock);
        const bool same = stopped && generation == seen;
        if (same) QueryThreadCycleTime(watched, &cycles);
        ReleaseSRWLockShared(&lock);
        if (!same) return;
        const ULONGLONG now = GetTickCount64();
        if (cycles != last) { last = cycles; progress = now; }
        if (now - progress >= stall || now - started >= deadline) { resume_from_watchdog(seen); return; }
    }
}

DWORD WINAPI watchdog_main(void*) {
    const HANDLE requests[2] = {probe_request, watch_request};
    for (;;) {
        const DWORD which = WaitForMultipleObjects(2, requests, FALSE, idle_wait_ms);
        if (which == WAIT_OBJECT_0) { probe_heaps(); SetEvent(probe_done); }
        else if (which == WAIT_OBJECT_0 + 1) watch_stop();
    }
}

bool start_watchdog() noexcept {
    AcquireSRWLockExclusive(&start_lock);
    if (!watchdog) {
        query_system = reinterpret_cast<QuerySystem>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
        probe_request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        probe_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        watch_request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (query_system && probe_request && probe_done && watch_request)
            watchdog = CreateThread(nullptr, 64 * 1024, &watchdog_main, nullptr, 0, &watchdog_id);
    }
    const bool running = watchdog != nullptr;
    ReleaseSRWLockExclusive(&start_lock);
    return running;
}

// Asks the watchdog to probe every heap lock. 1: every lock came; 0: one did not come in time (a suspended thread
// holds it), and the probe has finished since the world was let go; -1: the probe is stuck, or did not reach every heap.
int probe(bool& world_let_go) noexcept {
    world_let_go = false;
    ResetEvent(probe_done);
    SetEvent(probe_request);
    if (WaitForSingleObject(probe_done, probe_wait_ms) == WAIT_OBJECT_0) return InterlockedCompareExchange(&probe_whole, 0, 0) ? 1 : -1;
    // A suspended thread holds a heap: let every thread go, and wait for the probe to finish.
    resume_all();
    world_let_go = true;
    if (WaitForSingleObject(probe_done, probe_give_up_ms) != WAIT_OBJECT_0) {
        AcquireSRWLockExclusive(&lock);
        watchdog_broken = true;
        ReleaseSRWLockExclusive(&lock);
        return -1;
    }
    return 0;
}

void count(std::uint64_t WorldStopTotals::*which) noexcept {
    AcquireSRWLockExclusive(&lock);
    ++(totals.*which);
    ReleaseSRWLockExclusive(&lock);
}

// One try. 1: the world is stopped; 0: let go, try again; -1: refused.
int try_stop(DWORD self) noexcept {
    // Suspend, wait until every thread is in its suspended wait, and probe the heaps, until the list holds no thread the
    // stop has not suspended. A thread can be started by one not suspended yet, hence the passes.
    bool added = false;
    if (!suspend_new(self, added)) { resume_all(); count(&WorldStopTotals::list_failures); return -1; }
    for (int pass = 0; pass < snapshot_passes; ++pass) {
        int settled = 0;
        const ULONGLONG until = GetTickCount64() + settle_wait_ms;
        while ((settled = all_settled(self)) == 0 && GetTickCount64() < until) Sleep(0);
        if (settled < 0) { resume_all(); count(&WorldStopTotals::list_failures); return -1; }
        if (!settled) { resume_all(); count(&WorldStopTotals::settle_retries); return 0; }
        bool let_go = false;
        const int heaps_free = probe(let_go);
        if (heaps_free < 0) { if (!let_go) resume_all(); count(&WorldStopTotals::probe_failures); return -1; }
        if (heaps_free == 0) { count(&WorldStopTotals::heap_retries); return 0; }
        if (!suspend_new(self, added)) { resume_all(); count(&WorldStopTotals::list_failures); return -1; }
        if (!added) {
            if (!loader_lock_held_by_other(self)) return 1;
            resume_all();
            count(&WorldStopTotals::loader_retries);
            return 0;
        }
    }
    resume_all();  // threads kept appearing
    count(&WorldStopTotals::still_appearing);
    return -1;
}
}  // namespace

bool stop_world() noexcept {
    if (!start_watchdog()) return false;
    const DWORD self = GetCurrentThreadId();
    HANDLE me = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, self);
    if (!me) return false;
    AcquireSRWLockExclusive(&stop_lock);
    AcquireSRWLockShared(&lock);
    const bool busy_already = stopped || watchdog_broken;
    ReleaseSRWLockShared(&lock);
    int result = busy_already ? -1 : 0;
    for (int attempt = 0; attempt < maximum_tries && result == 0; ++attempt) {
        // The other threads run for a moment, so the one holding a lock lets it go.
        if (attempt) Sleep(attempt < 5 ? 1 : 10);
        result = try_stop(self);
    }
    AcquireSRWLockExclusive(&lock);
    if (result == 1) {
        stopped = true;
        ++generation;
        watched = me;
        stopped_at = GetTickCount64();
        ++totals.stops;
        totals.suspended += suspended_count;
        if (suspended_count > totals.most_threads) totals.most_threads = suspended_count;
    } else if (!busy_already) {
        ++totals.refused;
        totals.last_list_failure = list_why;
    }
    ReleaseSRWLockExclusive(&lock);
    ReleaseSRWLockExclusive(&stop_lock);
    if (result != 1) { CloseHandle(me); return false; }
    SetEvent(watch_request);
    return true;
}

namespace {
void resume_locked(bool early) noexcept {
    if (!stopped) return;
    resume_all();
    CloseHandle(watched);
    watched = nullptr;
    stopped = false;
    ++generation;
    if (early) ++totals.resumed_early;
}
void resume_from_watchdog(std::uint64_t seen) noexcept {
    AcquireSRWLockExclusive(&lock);
    if (generation == seen) resume_locked(true);
    ReleaseSRWLockExclusive(&lock);
}
}  // namespace

void resume_world() noexcept {
    AcquireSRWLockExclusive(&lock);
    resume_locked(false);
    ReleaseSRWLockExclusive(&lock);
}

bool world_stopped() noexcept {
    AcquireSRWLockShared(&lock);
    const bool now = stopped;
    ReleaseSRWLockShared(&lock);
    return now;
}

WorldStopTotals world_stop_totals() noexcept {
    AcquireSRWLockShared(&lock);
    const WorldStopTotals now = totals;
    ReleaseSRWLockShared(&lock);
    return now;
}

void configure_world_stop(std::uint32_t stall_ms, std::uint32_t deadline_ms) noexcept {
    AcquireSRWLockExclusive(&lock);
    stall_limit = stall_ms;
    deadline_limit = deadline_ms;
    ReleaseSRWLockExclusive(&lock);
}
}  // namespace smt
