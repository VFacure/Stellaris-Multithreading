#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature2::scripted_trigger_cache (Melchior, backlog C7: cache repeated trigger results within a day, engine side
// only). A scripted trigger (`my_trigger = yes` in script) is one trigger object per call site, holding its own
// instance of the template's triggers. The AI asks the same call site for the same scope many times while it plans:
// a building's or job's potential and allow per slot, decisions and edicts per planet.
//
// The answer is kept only while one country's AI update runs on a thread, the window of the AI weight cache
// (ai_weight_cache.hpp), with its scope key. The AI only queues its actions during that update, so the game state the
// triggers read does not change, and a repeat gets the engine's own answer. Outside a country AI update every
// evaluation is the engine's: the player's interface, events and the daily simulation are never answered from memory.
//
// The class's evaluation (trigger slot 3) takes no reason text: the tooltip path is another slot and is not hooked.
// A scope without a key (saved event targets, parameters, not a plain scope) is evaluated by the engine.
//
// Hooks: the scripted trigger evaluation. It needs the country AI update hook, which extension.cpp installs for any
// feature that uses the window.
namespace smt {
// One thread's memory: `scripted_trigger_sets` sets of `scripted_trigger_ways` entries, the key kept whole.
constexpr std::size_t scripted_trigger_sets = 1024, scripted_trigger_ways = 4;

// True when the evaluation the feature hooks has its reviewed bytes.
bool scripted_trigger_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept;

// (call site, scope) -> the trigger holds.
using ScriptedTriggerEvaluate = bool (*)(const void* trigger, void* scope);
extern ScriptedTriggerEvaluate original_scripted_trigger;
bool scripted_trigger_entry(const void* trigger, void* scope);

// What the cache did since start-up: every thread's counts added in batches, plus the calling thread's own remainder.
struct ScriptedTriggerCounts {
    std::uint64_t remembered;  // answered from memory
    std::uint64_t evaluated;   // evaluated by the engine inside an update and kept
    std::uint64_t passed;      // inside an update and left to the engine: the scope has no key
};
ScriptedTriggerCounts scripted_trigger_counts() noexcept;
}
