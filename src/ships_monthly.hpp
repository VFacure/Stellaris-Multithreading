#pragma once
#include "build_adapter.hpp"
#include "country_safety_net.hpp"
#include <cstdint>

// Ships monthly (Feature2::ships_monthly, the first agent, A6 target #4): CGameState::MonthlyUpdate's per-fleet work runs on the
// safety net, one run per fleet, at the first fleet's turn in the monthly loop.
//
// The loop walks the game state's fleet ids and, for every live fleet, calls the fleet update, then (when the owner's
// type has the flag) the navy and growth pair. All three take the fleet alone and their results are unused. This
// feature hooks all three. At the first fleet update of a day (main thread, outside any split), one guarded pass runs
// the three for every fleet of the id array that resolves to a CFleet (its validity virtual answers true for every
// CFleet), with the owner's flag read first:
//   - the fence: every fleet object, each the own range of its run (country_safety_net.hpp's sub-page fence: a fleet is
//     0x13a8 bytes, so neighbours share boundary pages), every country object, and the write watch's globals;
//   - each run has its own random stream (seeded from the main generator, in fleet order, before any worker starts),
//     and its posts are recorded (split_enablers.hpp);
//   - a run that writes another fleet, a country or a watched global is discarded, its own fleet put back, and its fleet
//     runs the engine's three calls serially, in order, right after the pass.
// When the loop then reaches a fleet of the pass, each hooked call returns at once.
//
// What guards it, and why it is off by default. The fence covers the fleets, the countries and the watched globals; a
// fleet's ships and other heap objects are not fenced, so a run that wrote another fleet's ships would not be seen.
// That needs the A3 evidence, like the country pieces (feature_names.hpp, evidence_gated_features). Each of a run's
// writes to its own fleet is stepped with every other runner held, so the gain also waits for the owner's profile.
namespace smt {
using FleetRoutine=void(*)(void* fleet);
extern FleetRoutine original_fleet_update;
extern FleetRoutine original_fleet_navy;
extern FleetRoutine original_fleet_growth;
void fleet_update_entry(void* fleet);
void fleet_navy_entry(void* fleet);
void fleet_growth_entry(void* fleet);

// Binds the feature: the fleets and their owners (ShipsMonthlyLayout), the countries (the weekly AI registry and the
// write watch's country class) and the watched globals (the write watch's). Call once, after configure_safety_net and
// configure_split_enablers (the seeds come from the main generator's hooked entry), before the hooks are enabled.
void configure_ships_monthly(const unsigned char* base,const WeeklyAiLayout& weekly,const CountryWriteWatchLayout& countries,
                             const ShipsMonthlyLayout& ships) noexcept;

struct ShipsMonthlyCounts { SafetyNetStats net; std::uint64_t fleets=0, skipped_calls=0; };
ShipsMonthlyCounts ships_monthly_counts() noexcept;
}
