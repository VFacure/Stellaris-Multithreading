#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature fleet_reinforce_throttle (bit 33554432, the second agent; adopted from stellaris-perf by Yidhar, MIT:
// fleet_manager_reinforce_ms). While the fleet manager window is open, its update marks one frame in eight as
// "expensive" (a byte flag in the view) and on that frame recomputes every ship the empire could reinforce, its cost
// text and the navy usage text. Between setting the flag and reading it, the update calls the template grid's update
// with the view's grid controller. The hook sits on that call: from the reviewed call site only, on the GUI thread,
// it clears a set flag again when the last expensive pass was let through less than `interval_ms` ago. The window then
// shows the last pass's texts, at most `interval_ms` old. Display only: the flag is the view's own, and the engine
// clears it again at the end of every update.
namespace smt {
using ThrottleClock = std::uint64_t (*)();

// True when the grid update and the view update holding the reviewed call site hold exactly their reviewed bytes, and
// the site calls the grid update.
bool fleet_reinforce_throttle_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
void configure_fleet_reinforce_throttle(const unsigned char* base, const ReinforceThrottleLayout& layout,
                                        ThrottleClock clock = nullptr) noexcept;

// The template grid's update (controller, templates, window, grid). The registers pass through untouched.
using GridUpdate = std::uint64_t (*)(void* controller, void* templates, void* window, void* grid);
extern GridUpdate original_grid_update;
std::uint64_t grid_update_entry(void* controller, void* templates, void* window, void* grid);

// Since start-up: expensive passes held back, and let through.
std::uint64_t fleet_reinforce_throttle_held() noexcept;
std::uint64_t fleet_reinforce_throttle_passed() noexcept;
}
