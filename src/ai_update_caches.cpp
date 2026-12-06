#include "ai_update_caches.hpp"
#include "feature_activity.hpp"
#include "ai_weight_cache.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <cstring>
#include <memory>
#include <new>

namespace smt {
GameRuleEvaluate original_game_rule = nullptr;

namespace {
struct RuleKey {
    const void* rule;
    AiScopeKey scope;
};
struct RuleEntry {
    RuleKey key;
    std::uint64_t update;  // the update this entry belongs to; zero for an empty entry
    bool holds;
};
struct RuleSet {
    RuleEntry way[rule_cache_ways];
};
thread_local std::unique_ptr<RuleSet[]> rules;

constexpr std::uint32_t batch = 1024;
enum Counter : std::size_t { rules_remembered, rules_evaluated, rules_passed, counters };
std::atomic<std::uint64_t> totals[counters];
thread_local std::uint32_t pending[counters];

void tally(Counter counter) noexcept {
    if (++pending[counter] == batch) {
        pending[counter] = 0;
        totals[counter].fetch_add(batch, std::memory_order_relaxed);
    }
}

std::uint64_t mix(std::uint64_t value, std::uint64_t word) noexcept {
    value = (value ^ word) * 0xff51afd7ed558ccdull;
    return value ^ (value >> 32);
}

// Where a new entry of `update` goes in its set: the last way that holds no entry of this update, else the way the hash
// names.
RuleEntry* rule_place(RuleSet& set, std::uint64_t hashed, std::uint64_t update) noexcept {
    RuleEntry* place = &set.way[(hashed >> 40) % rule_cache_ways];
    for (RuleEntry& entry : set.way)
        if (entry.update != update) place = &entry;
    return place;
}

std::uint64_t hash(const RuleKey& key) noexcept {
    std::uint64_t value = 0x9e3779b97f4a7c15ull;
    const auto* bytes = reinterpret_cast<const unsigned char*>(&key);
    for (std::size_t i = 0; i < sizeof key; i += 8) {
        std::uint64_t word;
        std::memcpy(&word, bytes + i, 8);
        value = mix(value, word);
    }
    return value;
}
}

bool rule_cache_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept {
    const Routine& routine = build.ai_update_caches.game_rule;
    return routine.size && expected_code(base + routine.rva, routine.size, routine.sha256);
}

bool game_rule_entry(const void* rule, void* scope, void* reason, std::uint8_t tooltip_mode, std::uint8_t tooltip_flag) {
    const std::uint64_t update = ai_cache_update();
    if (!update) return original_game_rule(rule, scope, reason, tooltip_mode, tooltip_flag);
    RuleKey key;
    if (reason || !ai_scope_key(scope, key.scope)) {
        tally(rules_passed);
        return original_game_rule(rule, scope, reason, tooltip_mode, tooltip_flag);
    }
    key.rule = rule;
    if (!rules) {
        rules.reset(new (std::nothrow) RuleSet[rule_cache_sets]());
        if (!rules) return original_game_rule(rule, scope, reason, tooltip_mode, tooltip_flag);
    }
    const std::uint64_t hashed = hash(key);
    RuleSet& set = rules[hashed % rule_cache_sets];
    for (const RuleEntry& entry : set.way)
        if (entry.update == update && !std::memcmp(&entry.key, &key, sizeof key)) {
            tally(rules_remembered);
            return entry.holds;
        }
    const bool holds = original_game_rule(rule, scope, reason, tooltip_mode, tooltip_flag);
    // The place is chosen after the evaluation, which may have asked other rules and kept them in this set: a way left
    // from an earlier update is taken, and only when every way holds this update's entries is one replaced.
    RuleEntry* place = rule_place(set, hashed, update);
    place->key = key;
    place->update = update;
    place->holds = holds;
    tally(rules_evaluated);
    return holds;
}

AiUpdateCacheCounts ai_update_cache_counts() noexcept {
    const auto total = [](Counter counter) { return totals[counter].load(std::memory_order_relaxed) + pending[counter]; };
    return {total(rules_remembered), total(rules_evaluated), total(rules_passed)};
}
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_rule_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    const smt::AiUpdateCacheCounts c = smt::ai_update_cache_counts();
    t[0] = c.rules_remembered;
    t[1] = c.rules_evaluated;
    t[2] = c.rules_passed;
}
smt::ActivityCounter rule_activity{"rule_cache", smt::rule_cache,
                                   {{smt::activity_work, "answered from memory"},
                                    {smt::activity_other, "evaluated and kept"},
                                    {smt::activity_declined, "left to the engine (a reason asked, or no scope key)"}},
                                   &read_rule_activity};
}
