#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Features ship_exp_idle (bit 2^41) and ai_ship_regen_weekly (bit 2^42), fleet row 4
// (research/Fleet Performance.md). Both act inside the per-ship daily self-update of task 101 (CShip
// DailyUpdateSelfDontReadOthers, build `update`), which every ship runs every day in parallel.
//
// That update holds neither a per-day repair amount nor a per-day experience amount, so nothing is scaled:
// - Experience (build `experience`, the update's tail call) grows only by SHIP_EXP_GAIN_COMBAT, and only while the
//   ship's fleet is in combat by the engine's own test (the fleet's combat record has participants and its combat
//   flag is set). On every other day it adds zero, after a fleet and owner lookup and two modifier lookups.
// - Repair is applied by another, serial per-ship update from three regen rates (hull, armor, shield) that this
//   update recomputes each day (build `regen`, three modifier evaluations) and nothing else reads. Repair uses a
//   rate only while the ship is below its cap.
//
// ship_exp_idle returns from the experience routine at once when the engine's own test gives a zero gain. It is
// exact for every ship, the player's included.
// ai_ship_regen_weekly skips the regen recompute, on the update's own call only, for a ship whose owner is an AI
// empire on an off day of its week (weekly_ai.hpp), whose fleet is not in combat, that is at its hull, armor and
// shield caps, and whose kept rates are all non-negative. Repair cannot use a kept rate on such a ship; from the day
// after it is damaged, or on its empire's weekday, it recomputes. What the game can show: a new drain on a
// full-strength AI ship at peace (a negative rate) starts on its empire's weekday, up to six days late, and a ship
// damaged outside combat on an off day repairs that one day at its kept rate.
namespace smt {
// True when the update, both hooked routines and the owner chain hold exactly their reviewed bytes, and the regen
// return address follows a call to the regen routine inside the update.
bool ship_daily_routines_match(const unsigned char* base, const ShipDailyLayout& layout) noexcept;
// Binds the hooks to the running image. `features` selects which of the two bits act.
void configure_ship_daily(const unsigned char* base, const WeeklyAiLayout& weekly, const ShipDailyLayout& layout,
                          std::uint64_t features) noexcept;

// The engine's combat test on a fleet, the one that picks SHIP_EXP_GAIN_COMBAT: the fleet's combat record has
// participants and its combat flag is set. Also read by the war front pass (war_front.hpp) on its own binding.
inline bool fleet_in_combat(const unsigned char* fleet, const ShipDailyLayout& layout) noexcept {
    const auto* combat = *reinterpret_cast<const unsigned char* const volatile*>(fleet + layout.fleet_combat);
    return combat && *reinterpret_cast<const volatile std::int32_t*>(combat + layout.combat_count) != 0 &&
           *reinterpret_cast<const volatile std::int32_t*>(fleet + layout.fleet_combat_flag) != 0;
}
// The same test on configure_ship_daily's binding, and the ship's fleet as the engine looks it up (the null fleet for a
// stale id). Exposed for the tests.
const unsigned char* ship_fleet(const unsigned char* ship) noexcept;
bool fleet_in_combat(const unsigned char* fleet) noexcept;
bool ship_at_full_strength(const unsigned char* ship) noexcept;

// Both routines take the ship and their result is ignored by their callers.
using ShipRoutine = std::uintptr_t (*)(void* ship);
extern ShipRoutine original_ship_experience;
extern ShipRoutine original_ship_regen;
std::uintptr_t ship_experience_entry(void* ship);
std::uintptr_t ship_regen_entry(void* ship);

std::uint64_t ship_exp_skipped() noexcept;
std::uint64_t ship_exp_passed() noexcept;
std::uint64_t ship_regen_skipped() noexcept;
std::uint64_t ship_regen_passed() noexcept;
}
