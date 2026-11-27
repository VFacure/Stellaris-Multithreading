#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include "world_stop.hpp"
#include <cstddef>

namespace smt {
namespace {
constexpr std::size_t maximum_threads = 1024;
constexpr std::size_t maximum_heaps = 1024;
constexpr int maximum_tries = 20;
constexpr int snapshot_passes = 8;
constexpr DWORD probe_wait_ms = 100;        // a heap lock not taken by then is held by a suspended thread
constexpr DWORD probe_give_up_ms = 10000;   // a probe that never ends: no stop is tried again
constexpr DWORD watch_poll_ms = 10;
constexpr DWORD idle_wait_ms = 1000;        // the watchdog waits in finite steps (no infinite wait in the DLL)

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

bool known(DWORD id) noexcept {
    for (std::size_t i = 0; i < suspended_count; ++i)
        if (suspended_ids[i] == id) return true;
    return false;
}

// Suspends every thread of the process not suspended yet, but `self` and the watchdog. `added` says whether it found one.
// False when the list cannot be read or has no room left.
bool suspend_new(DWORD self, bool& added) noexcept {
    added = false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 row{};
    row.dwSize = sizeof(row);
    const DWORD process = GetCurrentProcessId();
    bool ok = true;
    for (BOOL more = Thread32First(snapshot, &row); more; more = Thread32Next(snapshot, &row)) {
        const DWORD id = row.th32ThreadID;
        if (row.th32OwnerProcessID != process || id == self || id == watchdog_id || known(id)) continue;
        if (suspended_count == maximum_threads) { ok = false; break; }
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
        if (!thread) continue;  // it has ended
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) { CloseHandle(thread); continue; }
        // SuspendThread returns before the thread has stopped; reading its context waits until it has.
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        GetThreadContext(thread, &context);
        suspended[suspended_count] = thread;
        suspended_ids[suspended_count] = id;
        ++suspended_count;
        added = true;
    }
    CloseHandle(snapshot);
    return ok;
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
        probe_request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        probe_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        watch_request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (probe_request && probe_done && watch_request) watchdog = CreateThread(nullptr, 64 * 1024, &watchdog_main, nullptr, 0, &watchdog_id);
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

void count(std::uint64_t WorldStopTotals::*field) noexcept {
    AcquireSRWLockExclusive(&lock);
    ++(totals.*field);
    ReleaseSRWLockExclusive(&lock);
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
    bool done = false, refused = busy_already;
    for (int attempt = 0; attempt < maximum_tries && !done && !refused; ++attempt) {
        // The other threads run for a moment, so the one holding a lock lets it go.
        if (attempt) Sleep(attempt < 5 ? 1 : 10);
        // The first list is read while every thread runs. Each later one only after a probe has shown that no suspended
        // thread holds a heap (reading the list can allocate), until a list holds no thread the stop has not suspended.
        bool added = false;
        if (!suspend_new(self, added)) { resume_all(); refused = true; break; }
        bool settled = false, busy = false;
        for (int pass = 0; pass < snapshot_passes && !settled; ++pass) {
            bool let_go = false;
            const int heaps_free = probe(let_go);
            if (heaps_free < 0) { if (!let_go) resume_all(); refused = true; break; }
            if (heaps_free == 0) { count(&WorldStopTotals::heap_retries); busy = true; break; }
            if (!suspend_new(self, added)) { resume_all(); refused = true; break; }
            settled = !added;
        }
        if (refused) break;
        if (busy) continue;
        if (!settled) { resume_all(); refused = true; break; }  // threads kept appearing
        if (loader_lock_held_by_other(self)) {
            resume_all();
            count(&WorldStopTotals::loader_retries);
            continue;
        }
        done = true;
    }
    AcquireSRWLockExclusive(&lock);
    if (done) {
        stopped = true;
        ++generation;
        watched = me;
        stopped_at = GetTickCount64();
        ++totals.stops;
        totals.suspended += suspended_count;
        if (suspended_count > totals.most_threads) totals.most_threads = suspended_count;
    } else if (!busy_already) {
        ++totals.refused;
    }
    ReleaseSRWLockExclusive(&lock);
    ReleaseSRWLockExclusive(&stop_lock);
    if (!done) { CloseHandle(me); return false; }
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
