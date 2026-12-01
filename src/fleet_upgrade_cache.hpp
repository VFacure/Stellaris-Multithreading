#pragma once
#include "build_adapter.hpp"
#include "gui_cache.hpp"
#include <cstdint>

// Feature fleet_upgrade_cache (bit 16777216, the second agent; adopted from stellaris-perf by Yidhar, MIT: fleet_upgrade_cache).
// The fleet window's upgrade button checks every frame, for every selected fleet, whether the owner can afford to
// upgrade it: NFleetUtil::CanAffordUpgrade prices the upgrade of every ship, component by component, against the
// treasury and income, and writes the localized cost text as the reason.
//
// The hook keeps the button's answer for a short while. Only calls that return into the reviewed button call site,
// on the GUI thread (gui_cache.hpp), with an empty reason string, are answered from the cache. Every other caller, the
// upgrade command's own check included, gets the engine's computation. A kept answer is reused for the same fleet,
// the same ship array and ship count, on the same game day, while no key or mouse button has been pressed or released
// since it was computed, for at most `max_age_ms`. An answer computed within `settle_ms` after an input is not kept,
// because the input may not have reached the game state yet. On a hit the kept reason text is appended to the empty
// reason with the engine's own CString append, which is exactly what the engine's check does.
namespace smt {
using UpgradeClock = std::uint64_t (*)();

// True when CanAffordUpgrade, the engine's CString append and the button site's routine hold exactly their reviewed
// bytes, and the site is a call to CanAffordUpgrade.
bool fleet_upgrade_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
void configure_fleet_upgrade_cache(const unsigned char* base, const WeeklyAiLayout& date, const FleetUpgradeCacheLayout& layout,
                                   UpgradeClock clock = nullptr, GuiInputSampler input = nullptr) noexcept;

// CanAffordUpgrade(fleet, reason CString or null) -> engine bool.
using CanAffordUpgrade = bool (*)(const void* fleet, void* reason);
extern CanAffordUpgrade original_can_afford_upgrade;
bool can_afford_upgrade_entry(const void* fleet, void* reason);

std::uint64_t fleet_upgrade_cache_kept() noexcept;
std::uint64_t fleet_upgrade_cache_computed() noexcept;
std::uint64_t fleet_upgrade_cache_passed() noexcept;
}
