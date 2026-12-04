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
CountryOpinion original_country_opinion = nullptr;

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
struct OpinionEntry {
    std::uint64_t update;  // zero for an empty entry
    const void* country;
    const void* other;
    std::int32_t opinion;
};
thread_local std::unique_ptr<RuleSet[]> rules;
thread_local std::unique_ptr<OpinionEntry[]> opinions;

constexpr std::uint32_t batch = 1024;
enum Counter : std::size_t { rules_remembered, rules_evaluated, rules_passed, opinions_remembered, opinions_evaluated, opinions_passed, counters };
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

bool opinion_cache_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept {
    const Routine& routine = build.ai_update_caches.country_opinion;
    return routine.size && expected_code(base + routine.rva, routine.size, routine.sha256);
}

bool game_rule_entry(const void* rule, void* scope, void* reason, std::uint8_t tooltip_mode, std::uint8_t tooltip_flag) {
    const std::uint64_t update = ai_update_open();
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
    RuleEntry* place = &set.way[(hashed >> 40) % rule_cache_ways];  // every way holds this update's entries: replace one
    for (RuleEntry& entry : set.way) {
        if (entry.update != update) {
            place = &entry;
        } else if (!std::memcmp(&entry.key, &key, sizeof key)) {
            tally(rules_remembered);
            return entry.holds;
        }
    }
    const bool holds = original_game_rule(rule, scope, reason, tooltip_mode, tooltip_flag);
    // The evaluation may have asked other rules, which may have filled this place meanwhile; that entry is replaced.
    place->key = key;
    place->update = update;
    place->holds = holds;
    tally(rules_evaluated);
    return holds;
}

std::int32_t country_opinion_entry(const void* country, const void* other, void* reason) {
    const std::uint64_t update = ai_update_open();
    if (!update) return original_country_opinion(country, other, reason);
    if (reason) {
        tally(opinions_passed);
        return original_country_opinion(country, other, reason);
    }
    if (!opinions) {
        opinions.reset(new (std::nothrow) OpinionEntry[opinion_cache_entries]());
        if (!opinions) return original_country_opinion(country, other, reason);
    }
    const std::uint64_t hashed = mix(mix(0x9e3779b97f4a7c15ull, reinterpret_cast<std::uintptr_t>(country)), reinterpret_cast<std::uintptr_t>(other));
    OpinionEntry& entry = opinions[hashed % opinion_cache_entries];
    if (entry.update == update && entry.country == country && entry.other == other) {
        tally(opinions_remembered);
        return entry.opinion;
    }
    const std::int32_t opinion = original_country_opinion(country, other, reason);
    // The computation may have asked for other opinions, which may have taken this entry meanwhile; it is replaced.
    entry.update = update;
    entry.country = country;
    entry.other = other;
    entry.opinion = opinion;
    tally(opinions_evaluated);
    return opinion;
}

AiUpdateCacheCounts ai_update_cache_counts() noexcept {
    const auto total = [](Counter counter) { return totals[counter].load(std::memory_order_relaxed) + pending[counter]; };
    return {total(rules_remembered), total(rules_evaluated), total(rules_passed),
            total(opinions_remembered), total(opinions_evaluated), total(opinions_passed)};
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
void read_opinion_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    const smt::AiUpdateCacheCounts c = smt::ai_update_cache_counts();
    t[0] = c.opinions_remembered;
    t[1] = c.opinions_evaluated;
    t[2] = c.opinions_passed;
}
smt::ActivityCounter rule_activity{"rule_cache", smt::rule_cache,
                                   {{smt::activity_work, "answered from memory"},
                                    {smt::activity_other, "evaluated and kept"},
                                    {smt::activity_declined, "left to the engine (a reason asked, or no scope key)"}},
                                   &read_rule_activity};
smt::ActivityCounter opinion_activity{"opinion_cache", smt::opinion_cache,
                                      {{smt::activity_work, "answered from memory"},
                                       {smt::activity_other, "computed and kept"},
                                       {smt::activity_declined, "left to the engine (a reason asked)"}},
                                      &read_opinion_activity};
}
