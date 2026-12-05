#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature weekly_ai (task C3, with C5 folded in): every AI empire's planner runs on one day of each week,
// on its own weekday; the player's empire, and any empire a human controls, runs every day.
//
// The engine's AI planner is CCountryAI's daily update (build `country_update`), which tail-calls the base planner
// (build `planner`) that walks the AI's ministers: economy, jobs, construction, fleets and diplomacy. The base
// planner is the hook. On an AI empire's off day it returns at once, so the ministers keep the plans and cached
// values of their last run. Everything the country update does before that call (its per-day scratch reset and
// the engine's own AI/human test) still runs every day.
//
// The decision reads only the engine's date and the country's own two fields: no lock, no allocation, no write.
// It is fixed for a whole day, because the engine moves the date once, before the daily tick, so any thread asking
// at any time of that day gets the same answer (the per-country split depends on this).
namespace smt {
// The engine's AI test, exactly as the `is_ai` trigger evaluates it: no human player controls the country.
inline bool country_is_ai(const unsigned char* country, const WeeklyAiLayout& layout) noexcept {
    return *reinterpret_cast<const volatile std::int32_t*>(country+layout.human_players_offset)==0;
}
// The engine's war test, exactly as the `is_at_war` trigger evaluates it: the country's war count is not zero.
// A build without the reviewed field (offset 0) reports peace, which keeps the weekly cadence.
inline bool country_at_war(const unsigned char* country, const WeeklyAiLayout& layout) noexcept {
    return layout.at_war_offset && *reinterpret_cast<const volatile std::int32_t*>(country+layout.at_war_offset)!=0;
}
// Days since the engine's date epoch, or -1 before the game state exists or before the epoch.
std::int32_t engine_day(const unsigned char* base, const WeeklyAiLayout& layout) noexcept;
// True on the country's own weekday. The weekday is the country id's index (low 24 bits) modulo the cadence, which
// spreads the AI empires evenly over the week (task C5).
constexpr bool cadence_day(std::uint32_t country_id, std::int32_t day, std::uint32_t cadence) noexcept {
    return cadence<=1 || day<0 || (country_id&0xffffffu)%cadence==static_cast<std::uint32_t>(day)%cadence;
}
// The country an engine object reference names, looked up in the country registry as the engine does; nullptr if
// the id is stale or the registry does not exist yet.
const unsigned char* country_by_id(const unsigned char* base, const WeeklyAiLayout& layout, std::uint32_t id) noexcept;

// The war part of every weekly gate: true when `country` is at war (the engine's is_at_war) and keeps the daily rhythm
// today. Without a war test every war does; with feature war_front_cadence, only a war with a live front (war_front.hpp).
bool war_keeps_daily(const void* country) noexcept;
// Sets the test war_keeps_daily asks for a country at war; null: every war keeps the daily rhythm. Call before any hook
// that asks ai_cadence_skip is enabled.
using WarDailyTest = bool (*)(const unsigned char* country) noexcept;
void set_war_daily_test(WarDailyTest test) noexcept;

// The pure decision: true when `country` is AI-controlled, not kept daily by a war (war_keeps_daily), and today is not
// its weekday. Answers false for a human country, an AI whose war keeps it daily (its daily response), an unknown day, a
// null country, an unarmed feature, or a session that reads as multiplayer. Every weekly gate (the planner here, the job
// pass in weekly_jobs.hpp) asks this.
// The seam with the per-country split: his parallel pre-pass may call this, read-only, from any thread.
// The date part is fixed for the whole day. The war part changes when a war starts or ends during the day, so a caller
// that needs one decision for the whole day takes it once and keeps it.
bool ai_cadence_skip(const void* country) noexcept;
// An AI country (any type, never one a human controls), single player, on an off day of its WEEK, whatever the unmet
// cadence says; not kept daily by a war (war_keeps_daily) unless allow_war. For per-ship state that must refresh weekly
// (fleet_hibernate.hpp).
bool ai_week_off_day(const void* country, bool allow_war) noexcept;

// Binds the predicate to the running image (features weekly_ai and weekly_jobs). Call once, before any hook that asks
// ai_cadence_skip is enabled.
void configure_weekly_ai(const unsigned char* base, const WeeklyAiLayout& layout) noexcept;

// Feature ai_unmet_monthly (C6): an AI country that has met no human-controlled country plans on one day of every
// `unmet_cadence_days` instead of one of every `cadence_days`. "Met" is the engine's has_communications test: bit
// `communications_bit` of the relation flags, read in either direction between the AI and any country a human
// controls. The answers are taken once per game day for every country, so ai_cadence_skip stays fixed for the day and
// first contact is seen the next day. With no human country in the game (observer play) every AI counts as unmet,
// because there is nobody to meet.
// Call after configure_weekly_ai and before any hook that asks ai_cadence_skip is enabled.
void enable_unmet_cadence(bool enabled) noexcept;
// The cadence the gate uses for `country` today: cadence_days, or unmet_cadence_days for an unmet AI (C6 on).
std::uint32_t ai_cadence_days(const void* country) noexcept;
// True when the country has communications with a human-controlled country today, or the question does not apply (no
// game date, or a country the day's table does not cover). False for every AI in observer play.
bool met_a_human(const void* country) noexcept;
// An AI country (never one a human controls), single player, on a day the planner of an empire at peace would not run:
// not its weekday, or with ai_unmet_monthly not its day of the month (ai_cadence_days). Its wars are not asked. For AI
// work that keeps that rhythm at war too (ai_decisions_weekly.hpp).
bool ai_planning_off_day(const void* country) noexcept;
using RelationFlags = std::uint32_t* (*)(const void* country, std::uint32_t* out, const void* other);
// How many planner runs the gate held back, and let through, since start-up (diagnostics).
std::uint64_t weekly_ai_skipped() noexcept;
std::uint64_t weekly_ai_passed() noexcept;

// The base planner: (AI object) -> engine bool. MinHook fills the trampoline. On a day the gate holds the AI, the hook
// does the planner's own counter work instead (WeeklyAiLayout::counters): each of the week, month and year counters is
// decremented and, when it runs out, the AI's weekly, monthly or yearly virtual update runs and the counter is reset,
// exactly as the planner does after its daily update. Those updates keep the engine's days; only the daily update and
// the planner's task list wait for the AI's own day.
using AiPlanner = std::uintptr_t(*)(void* ai);
extern AiPlanner original_ai_planner;
std::uintptr_t ai_planner_entry(void* ai);
}
