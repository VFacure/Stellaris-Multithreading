#include "frame_day_batch.hpp"
#include "build_guard.hpp"
#include <windows.h>
#include <atomic>
#include <cstring>

namespace smt {
TickRunner original_tick_runner = nullptr;

namespace {
template<class T> T read(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }

std::uint64_t qpc() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<std::uint64_t>(now.QuadPart);
}

// Written by configure_frame_day_batch before the hook is enabled; read-only afterwards.
FrameDayBatchLayout layout{};
TickBatchLayout ticks{};
FrameDayWorld world{};
FrameClock clock_now = &qpc;
std::uint64_t frequency = 0;
std::atomic<std::uint64_t> rounds{0}, frames{0};
// The tick runner is called from the idler frame only, on the main thread; a nested call (none is known) passes through.
thread_local bool inside = false;

bool slot_holds(const unsigned char* base, std::uintptr_t vtable_rva, std::uint32_t slot, std::uintptr_t rva) noexcept {
    return read<std::uintptr_t>(base + vtable_rva + slot) == reinterpret_cast<std::uintptr_t>(base + rva);
}
}

bool frame_day_batch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& l = build.frame_day_batch;
    const auto& t = build.tick_batch;
    const Routine* routines[] = {&l.tick_runner, &l.idler_frame, &l.per_frame, &l.after_run};
    for (const Routine* r : routines)
        if (!r->size || !r->sha256) return false;
    if (!t.check_tick.size || !t.game_state_global_rva || !t.turn_times_rva || !t.ticks_per_turn_rva || !t.speed_count ||
        !t.day_ticks || t.day_ticks > 10 || !l.idler_global_rva || !l.idler_vtable_rva || !l.session_offset ||
        !l.state_day_offset || !l.budget_ms || !l.frame_slot || !l.per_frame_slot || !l.after_run_slot ||
        l.frame_slot % 8 || l.per_frame_slot % 8 || l.after_run_slot % 8)
        return false;
    for (const Routine* r : routines)
        if (!expected_code(base + r->rva, r->size, r->sha256)) return false;
    return slot_holds(base, l.idler_vtable_rva, l.frame_slot, l.idler_frame.rva) &&
           slot_holds(base, l.idler_vtable_rva, l.per_frame_slot, l.per_frame.rva) &&
           slot_holds(base, l.idler_vtable_rva, l.after_run_slot, l.after_run.rva);
}

FrameDayWorld frame_day_world(unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& t = build.tick_batch;
    const auto& l = build.frame_day_batch;
    return {reinterpret_cast<unsigned char* const*>(base + t.game_state_global_rva),
            reinterpret_cast<const float*>(base + t.turn_times_rva),
            reinterpret_cast<const std::int32_t*>(base + t.ticks_per_turn_rva),
            reinterpret_cast<void* const*>(base + l.idler_global_rva),
            reinterpret_cast<std::uintptr_t>(base + l.idler_vtable_rva),
            reinterpret_cast<FrameCheckTick>(base + t.check_tick.rva)};
}

void configure_frame_day_batch(const BuildAdapter& build, const FrameDayWorld& w, FrameClock clock,
                               std::uint64_t clock_frequency) noexcept {
    layout = build.frame_day_batch;
    ticks = build.tick_batch;
    world = w;
    clock_now = clock ? clock : &qpc;
    if (clock_frequency) {
        frequency = clock_frequency;
    } else {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        frequency = static_cast<std::uint64_t>(f.QuadPart);
    }
    rounds = 0;
    frames = 0;
}

bool frame_day_continues(float turn_time, bool multiplayer, std::int32_t per_turn, bool progressed, std::int32_t tick,
                         std::int32_t day_ticks, std::uint64_t elapsed_ms, std::uint32_t budget_ms) noexcept {
    if (multiplayer || per_turn != 1 || turn_time != 0.0f) return false;  // only the fastest speed, in single player
    if (!progressed) return false;                                         // paused, stopped, or nothing queued
    if (tick <= 0 || tick >= day_ticks) return false;                      // at the day boundary (or a tick it cannot read)
    return elapsed_ms < budget_ms;                                         // a slow day keeps the GUI's pace
}

void tick_runner_entry(void* session) {
    if (inside) { original_tick_runner(session); return; }
    struct Inside { Inside() { inside = true; } ~Inside() { inside = false; } } guard;
    const std::uint64_t start = clock_now();
    const unsigned char* state = *world.game_state;
    const std::int32_t first_tick = state ? read<std::int32_t>(state + ticks.state_tick_offset) : -1;
    const std::int32_t first_day = state ? read<std::int32_t>(state + layout.state_day_offset) : -1;
    original_tick_runner(session);

    // Only the in-game idler whose frame this is: its global, its vtable and its session.
    auto* idler = static_cast<unsigned char*>(*world.in_game_idler);
    if (!state || !idler || read<std::uintptr_t>(idler) != world.idler_vtable ||
        read<void*>(idler + layout.session_offset) != session)
        return;
    const auto vtable = reinterpret_cast<const unsigned char*>(world.idler_vtable);
    const auto after_run = read<IdlerCall>(vtable + layout.after_run_slot);
    std::int32_t tick = first_tick, day = first_day;
    std::uint32_t added = 0;
    const unsigned char* const frame_state = state;
    for (std::uint32_t round = 0; round < ticks.day_ticks; ++round) {
        state = *world.game_state;
        if (state != frame_state) break;                                   // another game state (a load, the menu)
        const std::int32_t now_tick = read<std::int32_t>(state + ticks.state_tick_offset);
        const std::int32_t now_day = read<std::int32_t>(state + layout.state_day_offset);
        const bool progressed = now_tick != tick || now_day != day;
        tick = now_tick;
        day = now_day;
        const std::int32_t speed = read<std::int32_t>(idler + ticks.idler_speed_offset);
        if (speed < 0 || static_cast<std::uint32_t>(speed) >= ticks.speed_count) break;
        const std::uint64_t elapsed_ms = frequency ? (clock_now() - start) * 1000 / frequency : 0;
        if (!frame_day_continues(world.turn_times[speed], idler[ticks.idler_multiplayer_offset] != 0, *world.ticks_per_turn,
                                 progressed, tick, static_cast<std::int32_t>(ticks.day_ticks), elapsed_ms, layout.budget_ms))
            break;
        // What the next frame would run first, in its order: slot +0x118 after the batch, CheckTick (inside the GUI
        // pass, here with no frame time), then the tick runner.
        after_run(idler);
        world.check_tick(idler, 0.0f);
        original_tick_runner(session);
        ++added;
    }
    if (added) {
        rounds.fetch_add(added, std::memory_order_relaxed);
        frames.fetch_add(1, std::memory_order_relaxed);
    }
}

std::uint64_t frame_day_rounds() noexcept { return rounds.load(std::memory_order_relaxed); }
std::uint64_t frame_day_frames() noexcept { return frames.load(std::memory_order_relaxed); }
}
