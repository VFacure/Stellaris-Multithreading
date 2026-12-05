#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature fleet_power_cache (bit 8388608; adopted from stellaris-perf by Yidhar, MIT: ui_power_cache and
// fleet_manager_cache). The in-game GUI asks CFleet::CalcMilitaryPower for the same fleets every frame: the fleet
// window, the fleet manager's rows and templates, the outliner's fleet rows, the military power widget and the fleet
// tooltips. Each call sums every ship's power again, most of them "from scratch" (every ship's stats recomputed), and
// none of this depends on whether the fleets move.
//
// The hook keeps the GUI's answers for a short while. A call is answered from the cache only when it returns into
// one of the reviewed GUI call sites of the build (each one a call to CalcMilitaryPower inside a routine whose bytes
// are checked at start-up), on the thread that runs the GUI. Every other caller, the simulation and the AI included,
// gets the engine's computation, and so does a type or flag other than 0 or 1 (every reviewed site passes 0 or 1).
// A kept answer is reused only for the same fleet, type and flag, the same ship array
// and ship count (a merge, split or loss asks again), on the same game day, for at most `max_age_ms` of real time.
// Display only: no game state is read beyond those keys, and nothing is written.
//
// The AI's and the simulation's calls stay with the engine on purpose. They pass the cached flag (1), so each ship's
// power is the value the ship already keeps, and the whole routine is a walk over the ship array; in a late-game
// capture (4.6.1, 2260 to 2265 at the fastest speed) it held about 0.1% of the busiest threads' samples. An exact
// answer for them would need that same walk, so there is nothing to keep.
namespace smt {
// Milliseconds of real time. GetTickCount64 unless a test replaces it.
using PowerClock = std::uint64_t (*)();

// True when CalcMilitaryPower and every reviewed site's routine hold exactly their reviewed bytes, and each site is a
// call to CalcMilitaryPower. Nothing is hooked unless this holds.
bool fleet_power_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Arms the cache: the image the sites and the game date are read from, the date fields of the weekly AI layout, the
// cache layout. Call once, before the hook is enabled.
void configure_fleet_power_cache(const unsigned char* base, const WeeklyAiLayout& date, const FleetPowerCacheLayout& layout,
                                 PowerClock clock = nullptr) noexcept;

// CalcMilitaryPower(fleet, out, type, cached) -> out. The type and flag registers are passed through untouched.
using CalcMilitaryPower = std::int64_t* (*)(const void* fleet, std::int64_t* out, std::uint64_t type, std::uint64_t cached);
extern CalcMilitaryPower original_calc_military_power;
std::int64_t* calc_military_power_entry(const void* fleet, std::int64_t* out, std::uint64_t type, std::uint64_t cached);

// Since start-up: GUI calls answered from the cache, GUI calls computed by the engine, every call passed to the engine,
// and of those the calls from a reviewed GUI site (the feature's own chances it could not take).
std::uint64_t fleet_power_cache_kept() noexcept;
std::uint64_t fleet_power_cache_computed() noexcept;
std::uint64_t fleet_power_cache_passed() noexcept;
std::uint64_t fleet_power_cache_gui_passed() noexcept;
}
