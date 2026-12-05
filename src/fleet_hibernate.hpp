#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature fleet_hibernate (second mask word, bit 29): idle AI fleets sleep (research/Fleet Plan 1.3.md, F2).
//
// A ship sleeps on a day when all of these hold, every one by the engine's own state:
// - its fleet is a live fleet (the engine's fleet lookup, ship_daily.hpp) and is not in combat (the engine's test);
// - its fleet has nothing to move: the bit of the fleet's flag word that fleet movement tests before it does any
//   work is clear (tools/fleet_hibernate.py reads the offset and the bit);
// - the ship is at its hull, armor and shield caps (ship_daily.hpp);
// - its owner is an AI empire, not kept daily by a war (at peace, or with war_front_cadence at war without a front), on
//   an off day of its week, in single player: ai_week_off_day (weekly_ai.hpp).
//
// A sleeping ship skips two per-ship daily routines and runs them on its owner's weekday, the day the weekly AI plans:
// - task 101's daily self-update (regen rates, drive cooldown flags, expired timed entries, then experience);
// - the repair core, only on the serial per-ship update's own call (the return address is checked).
// Neither result is read by its caller (tools/fleet_hibernate.py checks the instructions).
//
// This changes the simulation, so it is its own setting. What can differ on a sleeping AI ship, up to six days: a drive
// cooldown flag or a timed modifier entry that ends on an off day ends on the weekday; a new drain on a full ship
// starts on the weekday. Any move, combat, damage or war wakes the ship the same day, because each of those breaks
// one of the conditions above. The player's ships never sleep: ai_cadence_skip is false for a country a human controls.
//
// Feature lod_cold_regions (second mask word, bit 31; research/Fleet Plan 1.3.md, the galaxy level of detail, slice 1)
// lets the repair core alone sleep for an idle, full-strength ship of an AI country at war whose fleet sits in a system
// the country itself owns (the logistics layout's fleet -> system -> owner chain), on an off day. The daily self-update
// still runs every day for such a ship, so drive cooldowns, timed entries and regen, which a war reads, stay daily; an
// enemy that arrives starts combat and wakes the ship the same tick. Off by default until its A/B.
namespace smt {
bool fleet_hibernate_routines_match(const unsigned char* base, const ShipDailyLayout& ship_daily, const FleetHibernateLayout& layout) noexcept;
// Binds the gate. ship_daily.hpp's configure_ship_daily must have bound the ship and fleet lookups first.
void configure_fleet_hibernate(const unsigned char* base, const WeeklyAiLayout& weekly, const ShipDailyLayout& ship_daily,
                               const FleetHibernateLayout& layout, const LogisticsCacheLayout* cold_regions = nullptr) noexcept;

// The gate on one ship. Exposed for the tests.
bool ship_sleeps(const unsigned char* ship) noexcept;
bool fleet_moving(const unsigned char* fleet) noexcept;
// Cold regions (feature lod_cold_regions, second word, bit 31): the fleet is in a system its owner owns.
bool fleet_in_own_system(const unsigned char* fleet, std::uint32_t owner_id) noexcept;
// The repair core's gate: ship_sleeps, or, with cold regions, an idle full-strength ship of an AI country at war whose fleet
// is in its own system. The daily self-update never sleeps for the latter (ship_sleeps stays the 1.3 rule).
bool ship_repair_sleeps(const unsigned char* ship) noexcept;

using SleepRoutine = std::uintptr_t (*)(void* ship);
extern SleepRoutine original_sleep_update;
extern SleepRoutine original_sleep_repair;
std::uintptr_t sleep_update_entry(void* ship);
std::uintptr_t sleep_repair_entry(void* ship);

// Why a ship slept or ran its daily update, decided in this order: a stale fleet; the owner's own day (its weekday, at
// war, a player's, or any day the weekly cadence does not skip); then, on the owner's off day, the first of combat,
// moving and damage that keeps it awake. ship_sleeps is `ship_sleep_reason == slept`: the same conditions as before.
enum class SleepReason : std::uint8_t { slept, owner_day, stale_fleet, combat, moving, damaged };
inline constexpr int sleep_reason_count = 6;
SleepReason ship_sleep_reason(const unsigned char* ship) noexcept;

struct FleetHibernateTotals {
    std::uint64_t update_skipped = 0, update_run = 0, repair_skipped = 0, repair_run = 0;
    std::uint64_t cold_checks = 0, cold_sleeps = 0;  // lod_cold_regions: at-war ship checks, and the ones that slept
    // The daily update's calls by reason (indexed by SleepReason); [slept] equals update_skipped.
    std::uint64_t reasons[sleep_reason_count]{};
};
FleetHibernateTotals fleet_hibernate_totals() noexcept;

// The log. Every 30 game days (read from the game on the main thread's repair calls) one line goes to stellaris_mt.log:
// the share of ship-days asleep on their owners' off days, why the rest of those stayed awake, the ship-days on their
// owners' own days, and the repair core's calls. A new game state (a load) starts a new window. Rate: one line a month.
inline constexpr std::int32_t fleet_hibernate_window_days = 30;
// The window's line from the totals' growth `d` over days first..last, stamped `when`. False when nothing ran.
bool fleet_hibernate_window_line(const FleetHibernateTotals& d, std::int32_t first_day, std::int32_t last_day, const char* when,
                                 bool cold_regions, char* out, std::size_t size) noexcept;
// Where the lines go (tests); null restores stellaris_mt.log.
void set_fleet_hibernate_sink(void (*sink)(const char* line)) noexcept;
}
