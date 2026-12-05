#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature engine_task_threads (second word, bit 54): the engine's own parallel passes use the machine's hardware threads.
//
// The engine starts its job system once, on the main thread, before the game loads anything. Its spawn routine (build
// `spawn`) sizes the normal priority group from the cores (the larger of the physical cores and half the hardware
// threads, at least 4, less one; a `threads=` launch option is clamped to that core count), builds the pool and hands it
// to the publish routine (build `publish`), which stores it in the pool global. Every parallel pass of the engine (the
// templated parallel-for, the AI dispatcher, the ship update) then makes at most the normal group's count plus one
// tasks: the calling thread takes one, the workers the rest. On a machine with two hardware threads per core, half of
// the hardware threads take no part.
//
// The hook runs the spawn routine, then grows the normal group to the hardware threads less one (at most 31, and below
// the group's slots) through the engine's own resize routine (build `resize`), the routine its Threading.TaskThreadCount
// console command calls. It runs on the main thread, before the first pass exists. Nothing else changes: the passes
// split the same work over more tasks, and give the same results for any worker count, as multiplayer between machines
// with different cores requires. It never shrinks the group: a machine or a launch option that already gives as many
// keeps its count.
//
// A start injected into a running game (the pool already published) leaves the group as it is and says so.
namespace smt {
struct EngineTaskThreadsResult {
    bool pool=false;          // a pool was published
    std::int32_t before=-1;   // the normal group's count the engine chose
    std::int32_t target=0;    // the count the feature asks for
    std::int32_t after=-1;    // the count once the resize returned
    bool resized=false;       // the resize routine ran
};

// The group size the feature asks for on a machine with `hardware` threads, within a group of `capacity` slots: the
// hardware threads less one, at most 31 and at most capacity - 1; 0 when the machine has one thread.
std::int32_t engine_task_threads_target(unsigned hardware, std::uint32_t capacity) noexcept;
// Binds the feature to the running image. `hardware_threads` 0 asks the machine (std::thread::hardware_concurrency).
void configure_engine_task_threads(unsigned char* base, const EngineTaskThreadsLayout& layout,
                                   unsigned hardware_threads=0) noexcept;
// Grows the published pool's normal group: the hook's step after the spawn routine. Writes one line to the log.
EngineTaskThreadsResult grow_engine_task_threads() noexcept;
// For an injected start: when the pool already exists, writes the line that says it was left as it is. True then.
bool note_engine_task_threads_running() noexcept;
// The normal group's count in the published pool now, or -1 when there is none.
std::int32_t engine_task_threads_count() noexcept;
// What the last grow saw and did (diagnostics and the activity line), and the last line it wrote.
EngineTaskThreadsResult engine_task_threads_last() noexcept;
const char* engine_task_threads_line() noexcept;

// The spawn routine: (the `threads=` launch option, -1 when absent); true. MinHook fills the trampoline.
using EngineSpawn = bool (*)(std::int32_t threads);
extern EngineSpawn original_engine_spawn;
bool engine_spawn_entry(std::int32_t threads);
}
