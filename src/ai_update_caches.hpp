#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature rule_cache (adopted from stellaris-perf by Yidhar, MIT: rule_cache). The AI asks the same scripted game rule
// for the same scope many times while it plans. stellaris-perf keeps the answer for a whole game day, which can hand
// out a stale one when the game state changes during the day, to the player as well as to the AI.
//
// Here the answer is kept only while one country's AI update runs on a thread, the window the AI weight cache uses
// (ai_weight_cache.hpp). The AI only queues its actions during that update, so the game state the rule's triggers read
// does not change, and a repeat gets the engine's own answer. Outside a country AI update every call is the engine's:
// the player's interface, events and the daily simulation are never answered from memory.
//
// A call that asks for the reason text is always the engine's. A game rule is told apart by the rule and by the
// scope's key (ai_scope_key); a scope without a key is evaluated by the engine.
//
// Hook: the game rule evaluator. It needs the country AI update hook, which extension.cpp installs for any feature
// that uses the window.
namespace smt {
// One thread's memory.
constexpr std::size_t rule_cache_sets = 256, rule_cache_ways = 4;

// True when the routine the feature hooks has its reviewed bytes.
bool rule_cache_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept;

// (rule, scope, reason text or null, tooltip mode, tooltip flag) -> the rule holds.
using GameRuleEvaluate = bool (*)(const void* rule, void* scope, void* reason, std::uint8_t tooltip_mode, std::uint8_t tooltip_flag);
extern GameRuleEvaluate original_game_rule;
bool game_rule_entry(const void* rule, void* scope, void* reason, std::uint8_t tooltip_mode, std::uint8_t tooltip_flag);

// What the cache did since start-up: every thread's counts added in batches, plus the calling thread's own remainder.
struct AiUpdateCacheCounts {
    std::uint64_t rules_remembered;  // game rules answered from memory
    std::uint64_t rules_evaluated;   // game rules evaluated by the engine inside an update and kept
    std::uint64_t rules_passed;      // game rules inside an update left to the engine: a reason asked, or no scope key
};
AiUpdateCacheCounts ai_update_cache_counts() noexcept;
}
