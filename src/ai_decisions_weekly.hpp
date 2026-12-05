#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature ai_decisions_weekly: an AI empire weighs its decisions on the days the planner of an empire at peace runs (its
// weekday, or its day of the month while ai_unmet_monthly holds it to the month), at war too. An empire a human controls
// weighs them every day it plans.
//
// The engine's interior minister calls the decision planner (build `planner`) once per planning run, from one call site
// (build `call_site`). The planner walks every planet and sector of the empire, weighs every decision on each (its
// ai_weight, which asks allowed, which asks potential), keeps the best one, and enacts at most that one when the empire
// can afford it. With weekly_ai an empire at peace plans only on those days already; an empire at war plans every day,
// and on its other days this hook returns before the planner, so the weighing waits for the next planning day. The rest
// of the minister's run is unchanged.
//
// The planner's first act is to ask the minister's country through the getter (build `country_of`). The hook asks the
// same getter, keeps the answer only when it is a live country of the registry, and asks the shared predicate
// ai_planning_off_day (weekly_ai.hpp). It reads the date and the country's own fields: no lock, no allocation, no write.
namespace smt {
// True when the reviewed call instruction still calls the planner (E8 and its rel32). The planner's and the getter's
// bytes are checked by hash at start-up; this ties them to the minister that runs the planner.
bool decision_call_matches(const unsigned char* base, const AiDecisionsLayout& layout) noexcept;
// Binds the feature to the running image, with the weekly AI layout whose registry fields the lookup shares.
// configure_weekly_ai() binds the predicate; call it too, before the hook is enabled.
void configure_ai_decisions_weekly(const unsigned char* base, const WeeklyAiLayout& weekly,
                                   const AiDecisionsLayout& layout) noexcept;
// The live registry country whose interior minister this is, or nullptr: the engine's getter, kept only when the
// registry holds that object under its own id (the getter falls back to a placeholder for a stale id).
const unsigned char* decision_country(void* minister) noexcept;
// Decision weighings the gate held to the planning day, and those it let run, since start-up (diagnostics).
std::uint64_t ai_decisions_held() noexcept;
std::uint64_t ai_decisions_passed() noexcept;

// The decision planner: (interior minister); its caller reads no result. MinHook fills the trampoline.
using DecisionPlanner = void (*)(void* minister);
extern DecisionPlanner original_decision_planner;
void decision_planner_entry(void* minister);
}
