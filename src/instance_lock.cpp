#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "instance_lock.hpp"
#include <atomic>

namespace smt {
InstanceRoutine original_instance_build = nullptr;
InstanceRoutine original_instance_release = nullptr;

namespace {
// A mutex: recursive for its owner, and its wait takes a bound. Written before the hooks are enabled.
HANDLE lock = nullptr;
void (*reporter)(const char*) = nullptr;
std::atomic<std::uint64_t> calls{0}, contended{0}, timeouts{0};
std::atomic<bool> reported{false};
}

bool instance_lock_start(void (*report)(const char*)) noexcept {
    if (lock) return true;
    reporter = report;
    lock = CreateMutexW(nullptr, FALSE, nullptr);
    return lock != nullptr;
}

std::uintptr_t instance_lock_call(InstanceRoutine routine, std::uintptr_t a, std::uintptr_t b, std::uintptr_t c,
                                  std::uintptr_t d, unsigned wait_ms) {
    calls.fetch_add(1, std::memory_order_relaxed);
    DWORD woke = WaitForSingleObject(lock, 0);
    if (woke == WAIT_TIMEOUT) {
        contended.fetch_add(1, std::memory_order_relaxed);
        woke = WaitForSingleObject(lock, wait_ms);
    }
    // WAIT_ABANDONED: a thread ended while it held the lock; the lock is now this thread's.
    const bool held = woke == WAIT_OBJECT_0 || woke == WAIT_ABANDONED;
    if (!held) {
        timeouts.fetch_add(1, std::memory_order_relaxed);
        if (reporter && !reported.exchange(true))
            reporter("trigger instance lock: a wait passed its bound; that call went on without the lock");
    }
    const std::uintptr_t result = routine(a, b, c, d);
    if (held) ReleaseMutex(lock);
    return result;
}

std::uintptr_t instance_build_entry(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    return instance_lock_call(original_instance_build, a, b, c, d);
}

std::uintptr_t instance_release_entry(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    return instance_lock_call(original_instance_release, a, b, c, d);
}

InstanceLockCounts instance_lock_counts() noexcept {
    return {calls.load(std::memory_order_relaxed), contended.load(std::memory_order_relaxed),
            timeouts.load(std::memory_order_relaxed)};
}
}
