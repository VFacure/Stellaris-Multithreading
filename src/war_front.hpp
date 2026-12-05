#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature war_front_cadence (second mask word, bit 47): an AI empire at war keeps the daily rhythm of the weekly
// features only while it has a live front.
//
// Every weekly gate (weekly_ai's planner, weekly_jobs' job pass, ai_ship_regen_weekly, fleet_hibernate, and the research
// cadence) asks one predicate, ai_cadence_skip (weekly_ai.hpp), and that predicate kept every AI empire at war on the
// daily rhythm. In a long game most AI empires join some war, and most of those wars have no fighting for months: a
// defensive pact's member far from the front, two empires with no common border, a war that has gone quiet. With this
// feature, an AI empire at war stays daily when, by the engine's own state:
// - one of its fleets is in combat (the engine's test, ship_daily.hpp), starbases included;
// - one of its fleets is in a system owned by another empire at war, or a fleet of another empire at war is in one of
//   its systems (the fleet -> system -> owner chain of the logistics layout, logistics_cache.hpp);
// - either held on any of the last `war_front_hold_days` days;
// - it joined a war (its war count rose) in the last `war_front_hold_days` days. A war already under way when the
//   game state was loaded counts as joined on the first day seen, so a loaded game starts daily.
// Any other AI empire at war keeps the rhythm of an empire at peace (weekly, or monthly while ai_unmet_monthly holds
// it). A fleet entering an enemy's space, or a fight starting, brings both sides back to daily from the next day's
// pass; a war joined during the day keeps the empire daily at once.
//
// The answers are taken once per game day, by the first thread that asks, from one pass over the fleet registry:
// so ai_cadence_skip stays fixed for the day, as the per-country split needs. The pass reads only (registries, ids,
// war counts, combat records, the location virtual the engine's logistics pass calls from its workers) and holds the
// last day each empire had a front. A new game state (a load, a new game) starts the history again.
//
// "Another empire at war" is not "an enemy": an ally's or a neutral's fleet in the space of an empire at war also
// keeps both daily. That errs towards the daily rhythm, which is the engine's.
namespace smt {
inline constexpr std::int32_t war_front_hold_days = 30;

// Binds the pass to the running image: the weekly AI layout's registries and war count, the ship daily layout's fleet
// registry, owner and combat record, the logistics layout's system chain. Call before set_war_daily_test.
void configure_war_front(const unsigned char* base, const WeeklyAiLayout& weekly, const ShipDailyLayout& fleets,
                         const LogisticsCacheLayout& systems) noexcept;
// The war part of every weekly gate with the feature on (weekly_ai.hpp, set_war_daily_test): for a country at war,
// true when it keeps the daily rhythm today. True whenever the day's answers cannot be taken (no game day, no memory,
// the feature not bound, a country the day's pass did not see).
bool war_front_keeps_daily(const unsigned char* country) noexcept;

// Why an AI empire at war is daily or weekly today, in the order the pass decides it.
enum class FrontReason : std::uint8_t { weekly, combat, border, recent_front, joined_war };
inline constexpr int front_reason_count = 5;
// The day's reason for `country`, taking the day's answers if needed; joined_war for anything the pass did not see.
FrontReason war_front_reason(const unsigned char* country) noexcept;

struct WarFrontTotals {
    std::uint64_t reasons[front_reason_count]{};  // AI empire-days at war, by the day's reason
    std::uint64_t passes = 0, fleets = 0;         // day passes taken, and the live fleets they read
};
WarFrontTotals war_front_totals() noexcept;
// Tests: forget every day's answers and the history (a fresh process).
void reset_war_front_for_tests() noexcept;
}
