#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature pass_grain (second word, bit 56): the engine's parallel passes hand out their items in finer chunks, and the
// main thread's wait for the workers' last tasks is measured per pass, against the engine's own chunks on control days.
//
// Every parallel pass that splits a range of items asks the engine's range split (build `split`) for a descriptor:
// begin, end, the threads (the normal group's workers plus one), the grain and the mode. The pass makes at most
// `threads` tasks, and each task claims `grain` items at a time from one shared counter until the items run out
// (tools/pass_grain.py proves the three shapes of code that take the descriptor). In modes 0, 1 and 2 the grain is the
// items per thread, a third of that or a seventh: one to seven claims per task. When one claim holds a run of costly
// items, the threads that finish first wait for it, and the main thread waits in the task wait (build `wait`). In run
// I of the canon save that wait was 84 ms a game day, 28 of it in the strike craft pass (research/Offload
// Framework.md, The passes' tails, decoded).
//
// The hook on the split runs the engine's split, then, for a call from a site the tool proved and in modes 0 to 2,
// lowers the grain to give each task pass_grain_chunks claims (never raises it, never below 1). Nothing else of the
// descriptor changes: the same items, the same number of tasks, the same bodies. Which task runs which claim, and in
// which order, already varies from run to run with the threads' timing, and where the claims end already varies with
// the machine (the grain divides the items by the thread count). Multiplayer stays in sync across machines, so no
// pass's result depends on where its claims end; finer claims are claims of the same kind.
//
// The hook on the wait times the main thread's wait for each task a worker still holds (a task already done returns
// at once, untimed) and books it to the pass (the routine the call returns into). One game day in pass_grain_control_every keeps the engine's grain, so each 30-day line compares the wait per
// pass with the engine's chunks and with the finer ones over the same stretch of the game.
namespace smt {
// The descriptor's fields, as the split writes them (tools/pass_grain.py pins its instructions).
namespace split_shape {
constexpr std::size_t begin = 0xc, end = 0x10, threads = 0x14, grain = 0x18, mode = 0x1c, size = 0x20;
}
// What the wait reads first (the same tool pins its instructions): the task behind the handle, and the task's state,
// done at 2 or 3. A task already done returns at once, untimed.
namespace wait_shape {
constexpr std::size_t handle_task = 0x10, task_state = 0x4c;
constexpr unsigned char done = 2;
}
constexpr std::int32_t pass_grain_chunks = 16;         // claims per task the finer grain aims at
constexpr std::int32_t pass_grain_control_every = 4;   // one game day in this many keeps the engine's grain
constexpr std::size_t pass_grain_site_capacity = 48;   // passes the wait is booked to; later ones share "the rest"

// The grain for a split of [begin, end) over `threads` tasks with the engine's `grain` in `mode`: for modes 0 to 2
// (the engine's grain divides the items by the thread count), the smaller of the engine's grain and
// (end - begin) / (threads * chunks), at least 1; for every other mode, or a range or thread count the engine would
// not split, the engine's grain.
std::int32_t pass_grain_finer(std::int32_t begin, std::int32_t end, std::int32_t threads, std::int32_t grain,
                              std::int32_t mode, std::int32_t chunks) noexcept;
// True on a control day: a known game day (0 or later) that is a multiple of `every` (0: never).
bool pass_grain_control_day(std::int32_t day, std::int32_t every) noexcept;

// The game day (engine_day; -1 without a game).
using PassGrainDay = std::int32_t (*)() noexcept;
// Binds the feature to the running image. `main_thread` 0 takes the process's first thread (the game loop's).
void configure_pass_grain(unsigned char* base, const PassGrainLayout& layout, PassGrainDay day,
                          std::uint32_t main_thread = 0) noexcept;

// The split: (descriptor, begin, end, mode, unused, the pool and group); returns the descriptor.
using EngineSplit = void* (*)(void* out, std::int32_t begin, std::int32_t end, std::int32_t mode, void* unused,
                              const void* pool);
extern EngineSplit original_engine_split;
void* engine_split_entry(void* out, std::int32_t begin, std::int32_t end, std::int32_t mode, void* unused,
                         const void* pool);
// The task wait: (the task's handle); returns when a worker has finished the task.
using EngineTaskWait = void (*)(void* handle);
extern EngineTaskWait original_engine_task_wait;
void engine_task_wait_entry(void* handle);

// One pass in a window: the routine the main thread waited in, and its wait per game day on each kind of day.
struct PassGrainPass {
    std::uint32_t routine = 0;        // RVA of the routine (the call site when the image has no unwind entry for it)
    double engine_ms = 0, finer_ms = 0;
    std::uint64_t engine_waits = 0, finer_waits = 0;
};
struct PassGrainWindow {
    std::uint32_t engine_days = 0, finer_days = 0;
    double engine_ms = 0, finer_ms = 0;    // every pass together
    std::size_t passes = 0;                // passes booked (the rest included when used)
    PassGrainPass top[6];                  // the largest, by the two figures together
    std::size_t shown = 0;
};
// The window since the last report (or start-up), without ending it.
PassGrainWindow pass_grain_window() noexcept;
// Writes the window's line to the log and starts the next window. Nothing when no day was booked.
void pass_grain_report() noexcept;
const char* pass_grain_line() noexcept;
// For tests: forget every booked wait and day.
void reset_pass_grain_for_tests() noexcept;
}
