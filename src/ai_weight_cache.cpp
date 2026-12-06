#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_weight_cache.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <new>

namespace smt {
WeightFactor original_weight_factor = nullptr;
CountryAiUpdate original_country_ai_update = nullptr;

namespace {
// Written by configure_ai_weight_cache before the hooks are enabled; read-only afterwards.
AiWeightLayout cache;
std::uintptr_t scope_table = 0;  // the address every plain scope object starts with

struct Key {
    const void* weight;
    AiScopeKey scope;
};
struct Entry {
    Key key;
    std::uint64_t factor;
    std::uint64_t update;  // the update this entry belongs to; zero for an empty entry
};
struct Set {
    Entry way[ai_weight_ways];
};

// One thread's state. `depth` counts the country AI updates open on the thread; `update` numbers them.
struct Memory {
    std::uint32_t depth = 0;
    std::uint64_t update = 0;
    std::unique_ptr<Set[]> sets;
};
thread_local Memory memory;
thread_local std::uint32_t suspended = 0;   // AiCacheSuspend objects alive on the thread
std::atomic<AiUpdateTiming> update_timing{nullptr};

constexpr std::uint32_t batch = 1024;
enum Counter : std::size_t { updates, remembered, evaluated, passed, counters };
std::atomic<std::uint64_t> totals[counters];
thread_local std::uint32_t pending[counters];

void tally(Counter counter) noexcept {
    if (++pending[counter] == batch) {
        pending[counter] = 0;
        totals[counter].fetch_add(batch, std::memory_order_relaxed);
    }
}

template <class Value> Value read(const unsigned char* at) noexcept {
    Value value;
    std::memcpy(&value, at, sizeof value);
    return value;
}

bool plain_scope(const unsigned char* scope) noexcept { return scope && read<std::uintptr_t>(scope) == scope_table; }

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

// Closes the thread's update when the engine's routine returns, however it returns.
struct UpdateScope {
    UpdateScope() noexcept {
        if (memory.depth++ == 0) ++memory.update;
    }
    ~UpdateScope() { --memory.depth; }
};
}

std::uint64_t ai_update_open() noexcept { return memory.depth ? memory.update : 0; }
std::uint64_t ai_cache_update() noexcept { return memory.depth && !suspended ? memory.update : 0; }
AiCacheSuspend::AiCacheSuspend() noexcept { ++suspended; }
AiCacheSuspend::~AiCacheSuspend() { --suspended; }

bool ai_scope_key(const void* object, AiScopeKey& key) noexcept {
    const auto* scope = static_cast<const unsigned char*>(object);
    if (!plain_scope(scope) || read<const void*>(scope + cache.scope_targets) != nullptr ||
        read<std::int32_t>(scope + cache.scope_parameter_count) != 0)
        return false;
    std::memset(&key, 0, sizeof key);
    std::memcpy(key.identity[0], scope + cache.scope_identity, cache.scope_identity_size);
    std::size_t slot = 0;
    for (const std::size_t link : {cache.scope_root, cache.scope_from, cache.scope_previous}) {
        const auto* linked = read<const unsigned char*>(scope + link);
        // A link to the scope itself, and no link, add nothing to tell apart: the slot stays zero.
        if (linked && linked != scope) {
            if (!plain_scope(linked)) return false;
            key.links |= 1ull << slot;
            std::memcpy(key.identity[slot + 1], linked + cache.scope_identity, cache.scope_identity_size);
        }
        ++slot;
    }
    return true;
}

bool ai_weight_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& layout = build.ai_weight_cache;
    for (const Routine* routine : {&layout.weight_factor, &layout.country_update, &layout.scope_constructor})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    return layout.scope_identity_size != 0 && layout.scope_identity_size <= ai_weight_identity_limit;
}

void configure_ai_weight_cache(const unsigned char* base, const AiWeightLayout& layout) noexcept {
    cache = layout;
    scope_table = reinterpret_cast<std::uintptr_t>(base) + layout.scope_table_rva;
}

void set_ai_update_timing(AiUpdateTiming timing) noexcept { update_timing.store(timing, std::memory_order_release); }

std::uintptr_t country_ai_update_entry(void* ai) {
    const UpdateScope scope;
    tally(updates);
    const AiUpdateTiming timing = update_timing.load(std::memory_order_acquire);
    if (!timing) return original_country_ai_update(ai);
    LARGE_INTEGER start{}, end{};
    QueryPerformanceCounter(&start);
    const std::uintptr_t result = original_country_ai_update(ai);
    QueryPerformanceCounter(&end);
    timing(ai, start.QuadPart, end.QuadPart);
    return result;
}

void* weight_factor_entry(void* weight, void* out, const void* scope) {
    Memory& mine = memory;
    if (!mine.depth || suspended) return original_weight_factor(weight, out, scope);
    Key key;
    if (!ai_scope_key(scope, key.scope)) {
        tally(passed);
        return original_weight_factor(weight, out, scope);
    }
    key.weight = weight;
    if (!mine.sets) {
        mine.sets.reset(new (std::nothrow) Set[ai_weight_sets]());
        if (!mine.sets) return original_weight_factor(weight, out, scope);
    }
    const std::uint64_t hashed = hash(key);
    Set& set = mine.sets[hashed % ai_weight_sets];
    for (const Entry& entry : set.way)
        if (entry.update == mine.update && !std::memcmp(&entry.key, &key, sizeof key)) {
            std::memcpy(out, &entry.factor, sizeof entry.factor);
            tally(remembered);
            return out;
        }
    const std::uint64_t update = mine.update;
    void* result = original_weight_factor(weight, out, scope);
    // The place is chosen after the evaluation, which may have run other weights and kept them in this set: the last way
    // left from an earlier update is taken, and only when every way holds this update's entries is the way the hash
    // names replaced.
    Entry* place = &set.way[(hashed >> 40) % ai_weight_ways];
    for (Entry& entry : set.way)
        if (entry.update != update) place = &entry;
    place->key = key;
    std::memcpy(&place->factor, out, sizeof place->factor);
    place->update = update;
    tally(evaluated);
    return result;
}

AiWeightCounts ai_weight_counts() noexcept {
    const auto total = [](Counter counter) { return totals[counter].load(std::memory_order_relaxed) + pending[counter]; };
    return {total(updates), total(remembered), total(evaluated), total(passed)};
}
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_weight_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    const smt::AiWeightCounts c = smt::ai_weight_counts();
    t[0] = c.remembered;
    t[1] = c.updates;
    t[2] = c.evaluated;
    t[3] = c.passed;
}
smt::ActivityCounter weight_activity{"ai_weight_cache", smt::ai_weight_cache,
                                     {{smt::activity_work, "answered from memory"},
                                      {smt::activity_other, "AI updates"},
                                      {smt::activity_other, "evaluated and kept"},
                                      {smt::activity_declined, "left to the engine (targets, parameters, not a plain scope)"}},
                                     &read_weight_activity};
}
