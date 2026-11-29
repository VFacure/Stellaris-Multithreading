#pragma once
#include <cstdint>

// The engine's shared scripted trigger instances, served under one lock (part of mimalloc_heap, C-108).
//
// A scripted trigger call site with parameters shares its instance with every call site of the same template and
// parameter text, through a global cache with a use count. The engine builds those instances on several threads while
// it loads, and nothing serializes the cache: the builder publishes a new instance in its cache entry before it reads
// the template into it, and counts a shared use with a plain increment. A second thread can then take an instance that
// is still being read, and walk a child list the first thread is about to grow and free. The Win32 heap leaves a freed
// block's old contents in place for a while; mimalloc hands the block out again at once, and the walk reads a garbage
// pointer (the modded boot crash, stellaris.exe+0x3dcd03). tools/heap_swap.py checks that shape on the executable.
//
// Both routines run under one recursive lock, so an instance is visible only once it is built, and the use count is
// exact. The builder reads nested call sites (the same thread takes the lock again). A wait for the lock is bounded:
// past `instance_lock_wait_ms` the call goes on without it, as the engine's own code would, and is counted, so a lock
// order the engine might hold elsewhere can slow a load but never hang it.
namespace smt {
constexpr unsigned instance_lock_wait_ms = 5000;

using InstanceRoutine = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);
extern InstanceRoutine original_instance_build;
extern InstanceRoutine original_instance_release;

// Creates the lock. Call once, before the hooks are enabled. False when it cannot be made (then do not hook).
// `report` (may be null) gets one line the first time a wait passes the bound.
bool instance_lock_start(void (*report)(const char*)) noexcept;
// The hook entries: the routine's own four argument registers, passed on, under the lock.
std::uintptr_t instance_build_entry(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);
std::uintptr_t instance_release_entry(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);

struct InstanceLockCounts {
    std::uint64_t calls;      // builder and release calls served
    std::uint64_t contended;  // calls that waited for another thread
    std::uint64_t timeouts;   // calls that went on without the lock after the bounded wait
};
InstanceLockCounts instance_lock_counts() noexcept;

// Tests only: run `routine` under the same lock and wait, as the hook entries do.
std::uintptr_t instance_lock_call(InstanceRoutine routine, std::uintptr_t a, std::uintptr_t b, std::uintptr_t c,
                                  std::uintptr_t d, unsigned wait_ms = instance_lock_wait_ms);
}
