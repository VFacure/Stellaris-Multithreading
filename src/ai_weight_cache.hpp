#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature ai_weight_cache (adopted from stellaris-perf by Yidhar, MIT: ai_weight_cache). The AI scores its
// choices (ship components, buildings, technologies, resolutions) with scripted weights: a base factor and a list of
// modifiers, each behind script triggers. One routine evaluates them all. Inside one country's AI update the same
// weight is asked for the same scope many times, and the game state does not change during that update: the AI only
// queues its actions, and the engine applies them afterwards.
//
// With the cache, while a country's AI update runs on a thread, that thread remembers the factor of each
// (weight, scope) pair it evaluated and answers a repeat from memory. The memory lasts for that one update.
//
// A scope is told apart by its own identity fields and those of the three scopes it links to. A scope that carries
// saved event targets or parameters, and anything that is not a plain scope object, is evaluated by the engine.
// Outside a country's AI update every evaluation is the engine's: the player's ship designer, tooltips and events.
//
// Hooks: the weight factor routine and the country AI update.
namespace smt {
// One thread's memory: `ai_weight_sets` sets of `ai_weight_ways` entries. The scope's identity is kept whole, so a
// repeat is answered only for the same weight and the same scopes, never for a hash that happens to match.
constexpr std::size_t ai_weight_sets = 512, ai_weight_ways = 4;
// The identity bytes kept per scope. A build whose scopes hold more is refused by ai_weight_routines_match.
constexpr std::size_t ai_weight_identity_limit = 32;

// True when the routines the cache hooks, and the scope constructor its layout was read from, have their reviewed
// bytes, and the layout fits the cache.
bool ai_weight_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the hooks to the running image. Call once, before the hooks are enabled.
void configure_ai_weight_cache(const unsigned char* base, const AiWeightLayout& layout) noexcept;

// The country AI update open on the calling thread: its number, or zero when none is open. Other memories that last for
// one update (ai_update_caches.hpp) ask this. The number of an update is never zero and never used again on its thread.
std::uint64_t ai_update_open() noexcept;
// While one is alive on a thread, the AI-update caches on that thread answer nothing and keep nothing: the weight cache,
// the rule cache and the scripted trigger cache evaluate through the engine, as they do outside an update. The window
// itself stays open (ai_update_open). An offload whose workers evaluate outside every update suspends them while it
// computes on the thread that forked it, so both sides evaluate the same way (mega_scores.hpp, job_values.hpp).
struct AiCacheSuspend {
    AiCacheSuspend() noexcept;
    ~AiCacheSuspend();
    AiCacheSuspend(const AiCacheSuspend&) = delete;
    AiCacheSuspend& operator=(const AiCacheSuspend&) = delete;
};
// The update the caches answer for on this thread: ai_update_open(), or zero while an AiCacheSuspend is alive.
std::uint64_t ai_cache_update() noexcept;
// What tells one scope from another: its identity bytes, and those of each scope it links to when the link points to
// another scope. `links` has bit n set when linked scope n is in slot n + 1. Unused bytes are zero, so two keys of the
// same scope compare equal byte for byte.
struct AiScopeKey {
    std::uint64_t links;
    unsigned char identity[4][ai_weight_identity_limit];
};
// Fills `key` for a scope object. False when the engine must evaluate: the scope carries saved event targets or
// parameters, or it or a scope it links to is not a plain scope object. Needs configure_ai_weight_cache.
bool ai_scope_key(const void* scope, AiScopeKey& key) noexcept;

using WeightFactor = void* (*)(void* weight, void* out, const void* scope);
using CountryAiUpdate = std::uintptr_t (*)(void* ai);
extern WeightFactor original_weight_factor;
extern CountryAiUpdate original_country_ai_update;
void* weight_factor_entry(void* weight, void* out, const void* scope);
std::uintptr_t country_ai_update_entry(void* ai);
// The window's timing of each update (ai_item_order.hpp): called on the update's thread after the engine's routine
// returns, with its QueryPerformanceCounter ticks before and after. Set before the hooks are enabled; null: untimed.
using AiUpdateTiming = void (*)(void* ai, std::int64_t start, std::int64_t end) noexcept;
void set_ai_update_timing(AiUpdateTiming timing) noexcept;

// What the cache did since start-up: every thread's counts added in batches, plus the calling thread's own remainder.
struct AiWeightCounts {
    std::uint64_t updates;    // country AI updates run with the cache
    std::uint64_t remembered; // evaluations answered from memory
    std::uint64_t evaluated;  // evaluations made by the engine inside an update and kept
    std::uint64_t passed;     // evaluations inside an update left to the engine: targets, parameters, not a plain scope
};
AiWeightCounts ai_weight_counts() noexcept;
}
