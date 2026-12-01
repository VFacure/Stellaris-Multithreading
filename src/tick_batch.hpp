#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature tick_batch (bit 2^28, the third agent; adopted from stellaris-engine-fixes by Anodarai, MIT: batch_ticks).
// CInGameIdler::CheckTick runs once a frame and queues max(min(NUM_COMMANDS_PER_TURN, 10), g_nTicksPerTurn) tick
// commands, 2 by default, so a 10-tick game day takes 5 frames and 5 rounds of drawing. At the fastest speed (the speed
// whose wait between batches is zero), this feature queues instead the ticks up to the next AI tick (tick 4 of the
// day) or day tick (tick 10): 2 frames a day. A batch never crosses either tick, so the commands the AI posts on its
// tick, and those posted on the day tick, still run before the next tick, as with the engine's 2.
//
// The define is raised only for the duration of the engine's call and restored right after; nothing else reads it
// (tools/tick_batch.py lists its readers). Single-player only, which the DLL already enforces; the hook also passes a
// multiplayer idler through. Any other speed, a console `ticks_per_turn` above 1, or a tick it cannot read: the
// engine's own count.
namespace smt {
using CheckTick = std::uint64_t (*)(void* idler, float frame_seconds);
extern CheckTick original_check_tick;

// True when CheckTick and HandleTurnTick hold exactly their reviewed bytes and the layout is one this code reads.
bool tick_batch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// The engine globals the hook reads and writes. tick_batch_globals gives them for an executable image at `base`.
struct TickBatchGlobals {
    unsigned char* const* game_state; const float* turn_times; std::int32_t* commands_per_turn; const std::int32_t* ticks_per_turn;
};
TickBatchGlobals tick_batch_globals(unsigned char* base, const TickBatchLayout& layout) noexcept;
// Arms the hook from the build's layout and the globals. Call once, before the hook is enabled.
void configure_tick_batch(const TickBatchLayout& layout, const TickBatchGlobals& globals) noexcept;
// The pure decision: how many ticks to queue this frame, or 0 to leave the engine's count. Exposed for tests.
std::int32_t tick_batch_size(float turn_time, bool multiplayer, std::int32_t ticks_per_turn, std::int32_t tick,
                             std::int32_t ai_tick, std::int32_t day_ticks) noexcept;
// The hook.
std::uint64_t check_tick_entry(void* idler, float frame_seconds);

// Frames that queued a batch (diagnostics and tests).
std::uint64_t tick_batches() noexcept;
}
