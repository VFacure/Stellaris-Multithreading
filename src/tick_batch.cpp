#include "tick_batch.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <cstring>

namespace smt {
CheckTick original_check_tick = nullptr;

namespace {
// Written by configure_tick_batch before the hook is enabled; read-only afterwards.
TickBatchLayout layout_in_use{};
unsigned char* const* game_state = nullptr;
const float* turn_times = nullptr;
std::int32_t* commands_per_turn = nullptr;
const std::int32_t* ticks_per_turn = nullptr;
std::atomic<std::uint64_t> batches{0};

template<class T> T read(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }
}

bool tick_batch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& l = build.tick_batch;
    return l.check_tick.size && l.turn_tick.size && l.check_tick.rva != l.turn_tick.rva && l.game_state_global_rva &&
           l.turn_times_rva && l.commands_per_turn_rva && l.ticks_per_turn_rva && l.speed_count &&
           l.ai_tick > 0 && l.ai_tick < l.day_ticks && l.day_ticks <= 10 &&
           expected_code(base + l.check_tick.rva, l.check_tick.size, l.check_tick.sha256) &&
           expected_code(base + l.turn_tick.rva, l.turn_tick.size, l.turn_tick.sha256);
}

TickBatchGlobals tick_batch_globals(unsigned char* base, const TickBatchLayout& layout) noexcept {
    return {reinterpret_cast<unsigned char* const*>(base + layout.game_state_global_rva),
            reinterpret_cast<const float*>(base + layout.turn_times_rva),
            reinterpret_cast<std::int32_t*>(base + layout.commands_per_turn_rva),
            reinterpret_cast<const std::int32_t*>(base + layout.ticks_per_turn_rva)};
}

void configure_tick_batch(const TickBatchLayout& layout, const TickBatchGlobals& globals) noexcept {
    layout_in_use = layout;
    game_state = globals.game_state;
    turn_times = globals.turn_times;
    commands_per_turn = globals.commands_per_turn;
    ticks_per_turn = globals.ticks_per_turn;
    batches = 0;
}

std::int32_t tick_batch_size(float turn_time, bool multiplayer, std::int32_t per_turn, std::int32_t tick,
                             std::int32_t ai_tick, std::int32_t day_ticks) noexcept {
    if (multiplayer || per_turn != 1 || turn_time != 0.0f) return 0;  // only the fastest speed has no wait
    if (tick < 0 || tick >= day_ticks) return 0;
    return tick < ai_tick ? ai_tick - tick : day_ticks - tick;           // up to and including the next AI or day tick
}

namespace {
// The activity summary (feature_activity.hpp): frames that queued a batch of ticks, and the frames that did not. A frame
// without a game is not counted: that path jumps to the engine with its registers as they were (the engine returns its
// answer in al only, and a test compares the whole register), and it says nothing about the feature's work.
ActivityCounter tick_activity{"tick_batch", tick_batch,
                              {{activity_work, "frames that queued a batch"},
                               {activity_declined, "not the fastest speed, or multiplayer"},
                               {activity_other, "batch asked, no tick due"}}};
}

std::uint64_t check_tick_entry(void* idler, float frame_seconds) {
    const auto* self = static_cast<const unsigned char*>(idler);
    const unsigned char* state = *game_state;
    const std::int32_t speed = read<std::int32_t>(self + layout_in_use.idler_speed_offset);
    if (!state || speed < 0 || static_cast<std::uint32_t>(speed) >= layout_in_use.speed_count)
        return original_check_tick(idler, frame_seconds);
    const std::int32_t batch = tick_batch_size(turn_times[speed], self[layout_in_use.idler_multiplayer_offset] != 0, *ticks_per_turn,
                                               read<std::int32_t>(state + layout_in_use.state_tick_offset),
                                               static_cast<std::int32_t>(layout_in_use.ai_tick),
                                               static_cast<std::int32_t>(layout_in_use.day_ticks));
    if (!batch) {
        tick_activity.add(1);
        return original_check_tick(idler, frame_seconds);
    }
    // CheckTick reads the define once, on this thread; nothing else reads it. It goes back right after the call.
    const std::int32_t defined = *commands_per_turn;
    *commands_per_turn = batch;
    const std::uint64_t queued = original_check_tick(idler, frame_seconds);
    *commands_per_turn = defined;
    if (queued & 0xff) {
        batches.fetch_add(1, std::memory_order_relaxed);
        tick_activity.add(0);
    } else {
        tick_activity.add(2);
    }
    return queued;
}

std::uint64_t tick_batches() noexcept { return batches.load(std::memory_order_relaxed); }
}
