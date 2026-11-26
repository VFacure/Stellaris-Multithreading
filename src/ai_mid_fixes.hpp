#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// AI fixes on mid-routine hooks (Melchior, M-58; backlog P4). Adopted from stellaris-engine-fixes by Anodarai (MIT,
// https://github.com/Anodarai/stellaris-engine-fixes: colonizer_idle_days, constructor_idle_days, boss_threat_floor)
// and re-implemented on the reviewed 4.6.0 sites (tools/ai_mid_fixes.py). They change how the AI plays, never a save.
//
// - ai_colony_ships: BuildColonizer builds no colony ship while any of the empire's colony ships is idle. A ship that
//   can reach no target stays idle for ever and stops every later one. The idle count's load (the hook's run) answers
//   0 for a fleet that has been idle for colony_idle_days, so it no longer blocks; the engine's other limit (ships and
//   queued ships below the number of targets) stays.
// - ai_construction_ships: BuildStation (hooked at its entry) notes how long each construction ship has found no work.
//   From construction_idle_days its two searches take half of CONSTRUCTION_SHIP_DISTANCE_PENALTY per jump, from twice
//   that none, so a ship next to targets just past the penalty's reach gets work. The factor is per thread and lives
//   only for that BuildStation call; any other caller of the searches loads the define unchanged.
// - ai_boss_threat_floor: the hostile-fleet power estimate of a boss is at least the fleet's own cached military power.
// - ai_opportunist_wars: an opportunist AI weighing war on a target already at war adds half the fleet power of the
//   target's enemies in each of the target's wars (itself excepted), with the engine's rounding, instead of half of one
//   side of each of its own wars, which is nothing at peace, when war is planned.
// - ai_war_plan_check: a positive war score for a target the game's own rules forbid declaring war on becomes 0, judged
//   by the declare-war diplomatic action's own IsPossible; and when an AI stops preparing a war, its strategic-refresh
//   bit is set, the one the strategic update clears after it has rebuilt its targets, so other targets are picked up.
//
// A fleet's idle span ends when it is not seen idle for a gap of days (it had work, or its id now names a new fleet), or
// when the date goes backwards (a loaded save). The spans are kept per fleet id under one lock; AI updates run on worker
// threads.
namespace smt {
constexpr std::int64_t colony_idle_days = 180, colony_idle_gap = 45;
constexpr std::int64_t construction_idle_days = 60, construction_idle_gap = 30;

// True when every routine the requested features name holds its reviewed bytes and each run its original bytes.
bool ai_mid_fixes_match(const unsigned char* base, const AiMidFixesLayout& layout, std::uint64_t features) noexcept;
// Binds the handlers. `weekly` gives the game date. Call before prepare_ai_mid_fixes.
void configure_ai_mid_fixes(const unsigned char* base, const WeeklyAiLayout& weekly, const AiMidFixesLayout& layout) noexcept;
// The mid hooks of the requested features (colony: 1, construction: 2, boss: 1, opportunist: 1, war plan: 1), in
// `out` (room for 6); their count.
std::size_t ai_mid_fix_specs(unsigned char* base, const AiMidFixesLayout& layout, std::uint64_t features, MidHookSpec* out) noexcept;

// The handlers (tests run them through real stubs).
void colony_idle_handler(MidContext& context) noexcept;
void outpost_penalty_handler(MidContext& context) noexcept;
void station_penalty_handler(MidContext& context) noexcept;
void boss_threat_handler(MidContext& context) noexcept;
void opportunist_handler(MidContext& context) noexcept;
void war_refresh_handler(MidContext& context) noexcept;
// What the handler adds for (our country, target): half the power of the target's enemies in the target's wars.
std::int64_t opportunist_power(const unsigned char* our, const unsigned char* target) noexcept;

// BuildStation(minister, fleet, ...): returns the engine's bool in its low byte. MinHook fills the trampoline. Six
// arguments are forwarded, a superset of the five the routine reads.
using BuildStation = std::uint64_t (*)(void*, void*, void*, std::uint64_t, void*, void*);
extern BuildStation original_build_station;
std::uint64_t build_station_entry(void* minister, void* fleet, void* a3, std::uint64_t a4, void* a5, void* a6);

// CalcGoingToWarScoreAgainst(minister, score out, relation, truce out, attacker, war data): returns `score`. MinHook
// fills the trampoline.
using WarScore = std::int64_t* (*)(void*, std::int64_t*, const unsigned char*, bool*, const unsigned char*, void*);
extern WarScore original_war_score;
std::int64_t* war_score_entry(void* minister, std::int64_t* score, const unsigned char* relation, bool* truce,
                              const unsigned char* attacker, void* war_data);
// War scores zeroed because the declaration is not possible, and stopped preparations that asked for a refresh.
std::uint64_t war_plans_refused() noexcept;
std::uint64_t war_refreshes_requested() noexcept;

// Diagnostics: idle colony fleets left out of the count, BuildStation calls with a widened search, boss estimates raised.
std::uint64_t colony_ships_released() noexcept;
std::uint64_t construction_searches_widened() noexcept;
std::uint64_t boss_estimates_raised() noexcept;
// Forgets every idle span (tests).
void reset_ai_mid_fixes() noexcept;
}
