#include "scripted_trigger_cache.hpp"
#include "ai_weight_cache.hpp"
#include "build_guard.hpp"
#include "script_mark.hpp"
#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include "feature_activity.hpp"

namespace smt {
ScriptedTriggerEvaluate original_scripted_trigger = nullptr;

namespace {
// The engine's evaluation, marked for the script watch's sampler (script_mark.hpp; a no-op unless it runs).
bool engine_evaluation(const void* trigger, void* scope) {
    ScriptMarkScope mark(trigger, ScriptKind::scripted_trigger);
    return original_scripted_trigger(trigger, scope);
}
struct Key {
    const void* trigger;
    AiScopeKey scope;
};
struct Entry {
    Key key;
    std::uint64_t update;  // the update this entry belongs to; zero for an empty entry
    bool holds;
};
struct Set {
    Entry way[scripted_trigger_ways];
};
thread_local std::unique_ptr<Set[]> memory;

constexpr std::uint32_t batch = 1024;
enum Counter : std::size_t { remembered, evaluated, passed, counters };
std::atomic<std::uint64_t> totals[counters];
thread_local std::uint32_t pending[counters];

void tally(Counter counter) noexcept {
    if (++pending[counter] == batch) {
        pending[counter] = 0;
        totals[counter].fetch_add(batch, std::memory_order_relaxed);
    }
}

std::uint64_t hash(const Key& key) noexcept {
    std::uint64_t value = 0x9e3779b97f4a7c15ull;
    const auto* bytes = reinterpret_cast<const unsigned char*>(&key);
    for (std::size_t i = 0; i < sizeof key; i += 8) {
        std::uint64_t word;
        std::memcpy(&word, bytes + i, 8);
        value = (value ^ word) * 0xff51afd7ed558ccdull;
        value ^= value >> 32;
    }
    return value;
}
static_assert(sizeof(Key) % 8 == 0, "the key hashes in whole words");
}

bool scripted_trigger_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept {
    const Routine& routine = build.scripted_trigger_cache.evaluate;
    return routine.size && expected_code(base + routine.rva, routine.size, routine.sha256);
}

bool scripted_trigger_entry(const void* trigger, void* scope) {
    const std::uint64_t update = ai_cache_update();
    if (!update) return engine_evaluation(trigger, scope);
    Key key;
    if (!ai_scope_key(scope, key.scope)) {
        tally(passed);
        return engine_evaluation(trigger, scope);
    }
    key.trigger = trigger;
    if (!memory) {
        memory.reset(new (std::nothrow) Set[scripted_trigger_sets]());
        if (!memory) return engine_evaluation(trigger, scope);
    }
    const std::uint64_t hashed = hash(key);
    Set& set = memory[hashed % scripted_trigger_sets];
    for (const Entry& entry : set.way)
        if (entry.update == update && !std::memcmp(&entry.key, &key, sizeof key)) {
            tally(remembered);
            return entry.holds;
        }
    const bool holds = engine_evaluation(trigger, scope);
    // The place is chosen after the evaluation, which may have asked other scripted triggers and kept them in this set:
    // the last way left from an earlier update is taken, and only when every way holds this update's entries is the way
    // the hash names replaced.
    Entry* place = &set.way[(hashed >> 40) % scripted_trigger_ways];
    for (Entry& entry : set.way)
        if (entry.update != update) place = &entry;
    place->key = key;
    place->update = update;
    place->holds = holds;
    tally(evaluated);
    return holds;
}

ScriptedTriggerCounts scripted_trigger_counts() noexcept {
    const auto total = [](Counter counter) { return totals[counter].load(std::memory_order_relaxed) + pending[counter]; };
    return {total(remembered), total(evaluated), total(passed)};
}
}

// The 30-day activity summary (feature_activity.hpp): the cache's own counts.
namespace smt {
namespace {
void read_trigger_cache_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const ScriptedTriggerCounts c = scripted_trigger_counts();
    out[0] = c.remembered;
    out[1] = c.evaluated;
    out[2] = c.passed;
}
ActivityCounter trigger_cache_activity{"scripted_trigger_cache", Feature2::scripted_trigger_cache,
                                       {{activity_work, "answered from memory"}, {activity_work, "evaluated and kept"},
                                        {activity_declined, "scope without a key"}},
                                       &read_trigger_cache_activity};
}
}
