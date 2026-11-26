#include "ai_weight_cache.hpp"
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

constexpr std::size_t linked_scopes = 3;
struct Key {
    const void* weight;
    std::uint64_t links;  // bit n set: linked scope n is another scope, and its identity is in slot n + 1
    unsigned char identity[1 + linked_scopes][ai_weight_identity_limit];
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

// The key of (weight, scope), or false when the engine must evaluate: the scope carries saved event targets or
// parameters, or it or a scope it links to is not a plain scope object.
bool make_key(const void* weight, const unsigned char* scope, Key& key) noexcept {
    if (!plain_scope(scope) || read<const void*>(scope + cache.scope_targets) != nullptr ||
        read<std::int32_t>(scope + cache.scope_parameter_count) != 0)
        return false;
    std::memset(&key, 0, sizeof key);
    key.weight = weight;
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

std::uintptr_t country_ai_update_entry(void* ai) {
    const UpdateScope scope;
    tally(updates);
    return original_country_ai_update(ai);
}

void* weight_factor_entry(void* weight, void* out, const void* scope) {
    Memory& mine = memory;
    if (!mine.depth) return original_weight_factor(weight, out, scope);
    Key key;
    if (!make_key(weight, static_cast<const unsigned char*>(scope), key)) {
        tally(passed);
        return original_weight_factor(weight, out, scope);
    }
    if (!mine.sets) {
        mine.sets.reset(new (std::nothrow) Set[ai_weight_sets]());
        if (!mine.sets) return original_weight_factor(weight, out, scope);
    }
    const std::uint64_t hashed = hash(key);
    Set& set = mine.sets[hashed % ai_weight_sets];
    Entry* place = &set.way[(hashed >> 40) % ai_weight_ways];  // every way holds this update's entries: replace one
    for (Entry& entry : set.way) {
        if (entry.update != mine.update) {
            place = &entry;
        } else if (!std::memcmp(&entry.key, &key, sizeof key)) {
            std::memcpy(out, &entry.factor, sizeof entry.factor);
            tally(remembered);
            return out;
        }
    }
    const std::uint64_t update = mine.update;
    void* result = original_weight_factor(weight, out, scope);
    // The evaluation may have run other weights, which may have filled this place meanwhile; that entry is replaced.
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
