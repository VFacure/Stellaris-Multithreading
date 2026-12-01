#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature render_cap (bit 16384, the second agent; adopted from stellaris-perf by Yidhar, MIT: tick_render_fps and
// render_cap_between_ticks). While the simulation runs, the engine draws frames from inside its ticks and from its main
// loop between ticks, each one walking and drawing the whole GUI on the simulation thread. This feature lets at most
// `max_fps` of those frames through per second, and only while the simulation is running: a tick (the engine's micro
// update) started within the last `running_window_ms`. Paused, in a menu or while loading, every frame is drawn.
// Display only: no game state is read or written, a dropped frame is simply not drawn.
//
// Hooks: RenderFrame (the one function all 35 inlined "render if needed" call sites call; it returns nothing and its
// callers read nothing it leaves behind) and the micro update's entry, which only stamps the time and calls through.
namespace smt {
// The clock the policy reads, in ticks of `clock_frequency`. QueryPerformanceCounter unless a test replaces it.
using RenderClock = std::uint64_t (*)();

// True when RenderFrame and the micro update hold exactly their reviewed bytes. Nothing is hooked unless this holds.
bool render_cap_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Arms the policy from the build's layout. Call once, before the hooks are enabled.
void configure_render_cap(const RenderCapLayout& layout, RenderClock clock = nullptr, std::uint64_t clock_frequency = 0) noexcept;
// The pure decision for a frame at `now`, given the last tick and the last frame drawn under the cap. Exposed for tests.
bool render_cap_allows(std::uint64_t now, std::uint64_t last_tick, std::uint64_t last_frame, std::uint64_t frequency,
                       std::uint32_t max_fps, std::uint32_t running_window_ms) noexcept;

using RenderFrame = void (*)(void*, void*, void*, void*);
using MicroUpdate = void (*)(void*, void*, void*, void*);
extern RenderFrame original_render_frame;
extern MicroUpdate original_micro_update;
void render_frame_entry(void* a, void* b, void* c, void* d);
void micro_update_entry(void* a, void* b, void* c, void* d);

// Frames drawn and dropped since start-up (diagnostics and tests).
std::uint64_t render_cap_drawn() noexcept;
std::uint64_t render_cap_dropped() noexcept;
}
