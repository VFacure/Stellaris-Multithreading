#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature frame_day_batch (second word, bit 24, Balthazar; B-35). A frame of the in-game idler runs the queued tick
// commands first (the tick runner, called from one site in the idler frame), then the idler's slot +0x118, then the
// whole GUI pass and the draw. CheckTick, inside the GUI pass (the idler's per-frame slot +0x110), queues the next
// batch, which runs at the start of the next frame. At the fastest speed with tick_batch a game day therefore takes two
// frames, and the GUI pass and the draw run twice a day, on the simulation thread, at about half its time (B-35's
// profile of the owner's 2271 save: 51 % of the modded main thread).
//
// With this feature, at the fastest speed in single player, a frame whose first batch ran and did not reach the day
// boundary runs what the next frame would run first, in the same order: the idler's slot +0x118, CheckTick (with no
// frame time, through tick_batch when that is on) and the tick runner. It stops at the first day boundary, so a frame
// runs at most one day's ticks (10, the most the engine's own CheckTick ever queues in one frame), and every day still
// reaches the GUI. It also stops once `budget_ms` have passed since the frame's first batch began, so a slow day keeps
// the GUI's pace, and whenever a round makes no progress (paused, a stopped queue, another game state). Only the GUI
// passes between batches of one day are left out; commands the AI or the player post still run before the next batch.
namespace smt {
using TickRunner = void (*)(void* session);
using IdlerCall = void (*)(void* idler);
using FrameCheckTick = std::uint64_t (*)(void* idler, float frame_seconds);
using FrameClock = std::uint64_t (*)();
extern TickRunner original_tick_runner;

// True when the tick runner, the idler frame, its per-frame slot and slot +0x118 hold exactly their reviewed bytes and
// the in-game idler's vtable names those three at their slots. Needs the build's tick_batch layout (the same CheckTick
// and the same globals). Nothing is hooked unless this holds.
bool frame_day_batch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;

// What the hook reads and calls in the running image.
struct FrameDayWorld {
    unsigned char* const* game_state;      // the game state global (tick_batch's)
    const float* turn_times;               // seconds per tick, per speed; the fastest is 0
    const std::int32_t* ticks_per_turn;    // g_nTicksPerTurn
    void* const* in_game_idler;            // the in-game idler global
    std::uintptr_t idler_vtable;           // the in-game idler's vtable, as an address
    FrameCheckTick check_tick;             // CheckTick's entry (tick_batch's hook when that is on)
};
FrameDayWorld frame_day_world(unsigned char* base, const BuildAdapter& build) noexcept;
// Arms the hook. Call once, before the hook is enabled. `clock` and `frequency` are for tests (QueryPerformanceCounter).
void configure_frame_day_batch(const BuildAdapter& build, const FrameDayWorld& world, FrameClock clock = nullptr,
                               std::uint64_t frequency = 0) noexcept;

// The pure decision after a batch: run another round? `progressed` says the last batch moved the tick of the day or the
// day; `tick` is the tick of the day it left; `elapsed_ms` counts from the frame's first batch.
bool frame_day_continues(float turn_time, bool multiplayer, std::int32_t ticks_per_turn, bool progressed,
                         std::int32_t tick, std::int32_t day_ticks, std::uint64_t elapsed_ms, std::uint32_t budget_ms) noexcept;

// The hook on the tick runner's entry.
void tick_runner_entry(void* session);

// Rounds added to frames, and frames that added at least one (diagnostics and tests).
std::uint64_t frame_day_rounds() noexcept;
std::uint64_t frame_day_frames() noexcept;
}
