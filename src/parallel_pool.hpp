#pragma once
#include <cstddef>
#include <cstdint>

// The project's own worker pool for the parallel line (bits 128 and up). A parallel hook splits a serial engine loop
// over indices [0, count) with parallel_for and returns only after every index ran exactly once (a full join), so
// nothing after the hook can observe a partial result.
//
// It runs the loop serially, on the calling thread, in index order, whenever:
//   - the multiplayer guard does not allow parallel work (parallel_guard.hpp), or
//   - the call comes from inside a parallel_for (no nesting, no pool deadlock), or
//   - count is below `minimum_parallel`, or the pool has no workers.
// Work is claimed in chunks with one atomic counter. The caller works too. The first exception a body throws is
// rethrown on the calling thread after the join; indices not yet claimed when it was thrown are skipped.
namespace smt {
using ParallelBody=void(*)(void* context,std::size_t index);

struct ParallelStats { std::uint64_t parallel_calls=0, serial_calls=0; };

// Starts `workers` threads (0 = hardware threads - 1, capped at 31). Idempotent; returns the worker count.
std::size_t start_parallel_pool(std::size_t workers=0) noexcept;
// For tests: lets parallel_for split work without an armed multiplayer guard. The DLL never calls it.
void allow_parallel_without_guard_for_tests(bool allow) noexcept;
void parallel_for(std::size_t count,ParallelBody body,void* context,std::size_t chunk=1,std::size_t minimum_parallel=2);
ParallelStats parallel_stats() noexcept;
bool inside_parallel_for() noexcept;
// The lean join (feature offload_lean, offload.hpp): once the caller has run out of chunks it spins briefly while the
// workers finish theirs, and sleeps only if one is still inside the job after that; a worker wakes it only when it is
// the last to leave. Off: the caller sleeps at once and every leaving worker wakes it. Either way parallel_for returns
// only after every index ran. Set once at start-up, before any parallel_for.
void set_parallel_lean_join(bool on) noexcept;
struct ParallelJoinStats { std::uint64_t lean = 0, slept = 0; };   // lean joins, and of them those that slept
ParallelJoinStats parallel_join_stats() noexcept;
// The wake tree (feature pool_wake_tree): a submitter wakes two sleeping workers instead of all of them, and each
// worker that wakes to a job with chunks still unclaimed wakes two more, so the submitting thread (the game's main
// thread) makes two wake calls a pass instead of one per sleeping worker, and every worker is up within three steps.
// Who takes which chunk changes; what runs does not: every index runs exactly once and parallel_for returns after the
// full join, as before. Off: one broadcast wakes every worker. Set once at start-up, before any parallel_for.
void set_parallel_wake_tree(bool on) noexcept;
struct ParallelWakeStats { std::uint64_t passes = 0, submitter = 0, workers = 0; };   // tree passes; wake calls by each side
ParallelWakeStats parallel_wake_stats() noexcept;
// Starts one more detached thread that runs `loop` until the process ends (the offload lanes, offload.hpp). Every
// std::thread of the DLL starts in parallel_pool.cpp, which is what the lifecycle audit checks. False when the system
// refuses the thread.
bool start_detached_thread(void (*loop)() noexcept) noexcept;
}
