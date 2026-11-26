#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Features rule_cache and opinion_cache (Caspar; adopted from stellaris-perf by Yidhar, MIT: rule_cache and
// opinion_cache). The AI asks the same scripted game rule for the same scope, and one country's opinion of another,
// many times while it plans. stellaris-perf keeps both answers for a whole game day, which can hand out a stale one
// when the game state changes during the day, to the player as well as to the AI.
//
// Here both answers are kept only while one country's AI update runs on a thread, the window the AI weight cache uses
// (ai_weight_cache.hpp). The AI only queues its actions during that update, so the game state the rule's triggers and
// the opinion read does not change, and a repeat gets the engine's own answer. Outside a country AI update every call
// is the engine's: the player's interface, events and the daily simulation are never answered from memory.
//
// A call that asks for the reason text is always the engine's. A game rule is told apart by the rule and by the
// scope's key (ai_scope_key); a scope without a key is evaluated by the engine. An opinion is told apart by the two
// countries.
//
// Hooks: the game rule evaluator (rule_cache) and the opinion routine (opinion_cache). Both need the country AI
// update hook, which extension.cpp installs for any feature that uses the window.
namespace smt {
// One thread's memory of each kind.
constexpr std::size_t rule_cache_sets = 256, rule_cache_ways = 4, opinion_cache_entries = 1024;

// True when the routine the feature hooks has its reviewed bytes.
bool rule_cache_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept;
bool opinion_cache_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept;

// (rule, scope, reason text or null, tooltip mode, tooltip flag) -> the rule holds.
using GameRuleEvaluate = bool (*)(const void* rule, void* scope, void* reason, std::uint8_t tooltip_mode, std::uint8_t tooltip_flag);
// (country, other country, reason text or null) -> opinion.
using CountryOpinion = std::int32_t (*)(const void* country, const void* other, void* reason);
extern GameRuleEvaluate original_game_rule;
extern CountryOpinion original_country_opinion;
bool game_rule_entry(const void* rule, void* scope, void* reason, std::uint8_t tooltip_mode, std::uint8_t tooltip_flag);
std::int32_t country_opinion_entry(const void* country, const void* other, void* reason);

// What the caches did since start-up: every thread's counts added in batches, plus the calling thread's own remainder.
struct AiUpdateCacheCounts {
    std::uint64_t rules_remembered;     // game rules answered from memory
    std::uint64_t rules_evaluated;      // game rules evaluated by the engine inside an update and kept
    std::uint64_t rules_passed;         // game rules inside an update left to the engine: a reason asked, or no scope key
    std::uint64_t opinions_remembered;  // opinions answered from memory
    std::uint64_t opinions_evaluated;   // opinions computed by the engine inside an update and kept
    std::uint64_t opinions_passed;      // opinions inside an update left to the engine: a reason asked
};
AiUpdateCacheCounts ai_update_cache_counts() noexcept;
}
