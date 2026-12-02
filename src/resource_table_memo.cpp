#include "resource_table_memo.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

namespace smt {
ModifierStep original_upkeep_step = nullptr;
ModifierStep original_second_step = nullptr;

namespace {
constexpr std::size_t arena_limit = (8u << 20) / sizeof(std::uint64_t);  // words per thread
constexpr std::size_t slot_count = 1u << 14;                              // open addressing, power of two
constexpr std::size_t slot_limit = slot_count / 2;
constexpr std::size_t category_limit = 4096;
constexpr int parent_limit = 64;
constexpr std::int32_t window_days = 30;

struct Config {
    ResourceTableMemoLayout layout{};
    ResourceMemoPlaces places{};
    ResourceMemoWorld world{};
} config;

std::atomic<std::uint64_t> calls{0}, hits{0}, misses{0}, scripted{0}, passed{0};
SRWLOCK window_lock = SRWLOCK_INIT;
std::int32_t window_start = -1;
std::uint64_t window_epoch = 0;
std::uint64_t window_base[4]{};

void emit(const char* line) noexcept {
    if (config.world.sink) config.world.sink(line); else append_dll_log(line);
}

template<class T> T load(std::uintptr_t at) noexcept { T v; std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v); return v; }

std::uint64_t mix(std::uint64_t h, std::uint64_t v) noexcept {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

// One thread's memory. An entry in the arena: [key length, key words..., scripted flag, output count, outputs...].
struct Memo {
    std::vector<std::uint64_t> arena;
    std::vector<std::uint64_t> slot_hash;   // 0: empty
    std::vector<std::uint32_t> slot_entry;  // arena offset
    std::size_t used = 0;
    std::uint64_t epoch = ~0ull;
    // The rule ids a step consults for a category, its parents included: (category << 1 | step) -> sorted ids.
    std::vector<std::pair<std::uintptr_t, std::vector<std::int32_t>>> categories;
    std::vector<std::uint64_t> key;
    void clear() {
        arena.clear();
        slot_hash.assign(slot_count, 0);
        slot_entry.assign(slot_count, 0);
        used = 0;
        categories.clear();
    }
};
thread_local Memo memo;

bool valid(std::uintptr_t category) noexcept {
    using Valid = bool (*)(std::uintptr_t);
    const std::uintptr_t table = load<std::uintptr_t>(category);
    return reinterpret_cast<Valid>(load<std::uintptr_t>(table + config.layout.valid_slot))(category);
}

// The modifier ids whose presence in the ship's list makes the step run a rule's trigger, for the rules of `kind` of the
// category and of every parent the step visits. `ok` is false when the chain cannot be read (never answered from memory).
const std::vector<std::int32_t>* rule_ids(std::uintptr_t category, int step, std::size_t kind,
                                          const std::vector<std::int32_t>& resources, bool& ok) {
    const std::uintptr_t key = category << 1 | static_cast<std::uintptr_t>(step);
    for (const auto& c : memo.categories)
        if (c.first == key) return &c.second;
    if (memo.categories.size() >= category_limit) memo.categories.clear();
    const ResourceTableMemoLayout& l = config.layout;
    std::vector<std::int32_t> ids;
    std::uintptr_t c = category;
    for (int depth = 0;; ++depth) {
        if (depth == parent_limit) { ok = false; return nullptr; }
        const std::uintptr_t list = c + l.rule_lists + kind * l.rule_list_stride;
        const std::uintptr_t rules = load<std::uintptr_t>(list);
        const std::int32_t count = load<std::int32_t>(list + l.rule_list_count);
        for (std::int32_t i = 0; i < count; ++i) {
            const std::uintptr_t rule = rules + static_cast<std::size_t>(i) * l.rule_stride;
            ids.push_back(load<std::int32_t>(rule + l.rule_id));
            const std::uintptr_t table = load<std::uintptr_t>(rule + l.rule_ids);
            if (!table) continue;
            for (std::int32_t index : resources) {
                ids.push_back(load<std::int32_t>(table + static_cast<std::size_t>(index) * 8));
                ids.push_back(load<std::int32_t>(table + static_cast<std::size_t>(index) * 8 + 4));
            }
        }
        c = load<std::uintptr_t>(c + l.category_parent);
        if (!c || !valid(c)) break;
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    ids.erase(std::remove(ids.begin(), ids.end(), static_cast<std::int32_t>(l.no_modifier)), ids.end());
    memo.categories.emplace_back(key, std::move(ids));
    return &memo.categories.back().second;
}

void count_window() noexcept {
    if (!config.world.day_key) return;
    const std::int64_t key = config.world.day_key(config.world.context);
    if (!key) return;
    const std::uint64_t epoch = static_cast<std::uint64_t>(key) >> 32;
    const std::int32_t day = static_cast<std::int32_t>(key & 0xffffffff) - 1;
    if (!TryAcquireSRWLockExclusive(&window_lock)) return;
    const std::uint64_t now[4] = {calls.load(std::memory_order_relaxed), hits.load(std::memory_order_relaxed),
                                  scripted.load(std::memory_order_relaxed), passed.load(std::memory_order_relaxed)};
    if (window_start < 0 || epoch != window_epoch || day < window_start) {
        window_start = day;
        window_epoch = epoch;
        std::memcpy(window_base, now, sizeof now);
    } else if (day - window_start >= window_days) {
        char line[256];
        const std::uint64_t c = now[0] - window_base[0], h = now[1] - window_base[1];
        std::snprintf(line, sizeof line,
                      "resource_table_memo: %d days, %llu table steps, %llu answered from memory (%.1f%%), %llu ran a "
                      "script, %llu outside the reviewed call sites",
                      day - window_start, static_cast<unsigned long long>(c), static_cast<unsigned long long>(h),
                      c ? 100.0 * static_cast<double>(h) / static_cast<double>(c) : 0.0,
                      static_cast<unsigned long long>(now[2] - window_base[2]),
                      static_cast<unsigned long long>(now[3] - window_base[3]));
        emit(line);
        window_start = day;
        std::memcpy(window_base, now, sizeof now);
    }
    ReleaseSRWLockExclusive(&window_lock);
}

void step(int which, ModifierStep original, const void* expected_return, const void* return_address, void* unused,
          void* category, void* scope, void* modifiers, std::int64_t multiplier, void* vector, void* scratch,
          void* breakdown) {
    const ResourceTableMemoLayout& l = config.layout;
    const ResourceMemoPlaces& p = config.places;
    if (return_address != expected_return || breakdown || !category || !modifiers || !vector || !p.profiler_flag ||
        *p.profiler_flag || (config.world.allowed && !config.world.allowed(config.world.context))) {
        passed.fetch_add(1, std::memory_order_relaxed);
        original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
        return;
    }
    calls.fetch_add(1, std::memory_order_relaxed);
    if (memo.slot_hash.empty()) memo.clear();
    if (config.world.day_key) {
        const std::uint64_t epoch = static_cast<std::uint64_t>(config.world.day_key(config.world.context)) >> 32;
        if (epoch != memo.epoch) { memo.clear(); memo.epoch = epoch; }
    }
    // The inputs.
    const std::uintptr_t descriptor = load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(vector));
    const std::uintptr_t data = load<std::uintptr_t>(descriptor);
    const std::int32_t count = load<std::int32_t>(descriptor + l.vector_count);
    const std::uintptr_t list = reinterpret_cast<std::uintptr_t>(modifiers);
    const std::uintptr_t ids = load<std::uintptr_t>(list + l.list_ids);
    const std::int32_t entries = load<std::int32_t>(list + l.list_count);
    const std::uintptr_t values = load<std::uintptr_t>(list + l.list_values);
    if (count < 0 || entries < 0 || count > 4096 || entries > 65536) {
        passed.fetch_add(1, std::memory_order_relaxed);
        original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
        return;
    }
    std::vector<std::uint64_t>& key = memo.key;
    key.clear();
    key.push_back(static_cast<std::uint64_t>(which));
    key.push_back(reinterpret_cast<std::uintptr_t>(category));
    key.push_back(static_cast<std::uint64_t>(multiplier));
    key.push_back(static_cast<std::uint64_t>(*p.clamp));
    key.push_back(static_cast<std::uint64_t>(count));
    for (std::int32_t i = 0; i < count; ++i) key.push_back(load<std::uint64_t>(data + static_cast<std::size_t>(i) * 8));
    key.push_back(static_cast<std::uint64_t>(entries));
    for (std::int32_t i = 0; i < entries; i += 2) {
        const std::uint64_t low = load<std::uint32_t>(ids + static_cast<std::size_t>(i) * 4);
        const std::uint64_t high = i + 1 < entries ? load<std::uint32_t>(ids + static_cast<std::size_t>(i + 1) * 4) : 0;
        key.push_back(low | high << 32);
    }
    for (std::int32_t i = 0; i < entries; ++i)
        key.push_back(load<std::uint64_t>(values + static_cast<std::size_t>(i) * l.list_value_stride));
    std::uint64_t hash = 0x6a09e667f3bcc909ull;
    for (std::uint64_t w : key) hash = mix(hash, w);
    if (!hash) hash = 1;
    // Look it up: the full key is compared.
    std::size_t slot = hash & (slot_count - 1);
    for (;; slot = (slot + 1) & (slot_count - 1)) {
        if (!memo.slot_hash[slot]) break;
        if (memo.slot_hash[slot] != hash) continue;
        const std::uint64_t* entry = memo.arena.data() + memo.slot_entry[slot];
        if (entry[0] != key.size() || std::memcmp(entry + 1, key.data(), key.size() * 8)) continue;
        const std::uint64_t* tail = entry + 1 + key.size();
        if (tail[0]) {  // this input runs a rule's script: the engine's step
            scripted.fetch_add(1, std::memory_order_relaxed);
            original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
        } else {
            hits.fetch_add(1, std::memory_order_relaxed);
            for (std::int32_t i = 0; i < count; ++i) {
                std::uint64_t v = tail[2 + i];
                std::memcpy(reinterpret_cast<void*>(data + static_cast<std::size_t>(i) * 8), &v, 8);
            }
        }
        count_window();
        return;
    }
    // A miss: would the step run a script for this input?
    misses.fetch_add(1, std::memory_order_relaxed);
    bool runs_script = false;
    {
        std::vector<std::int32_t> resources;
        const std::uintptr_t db = reinterpret_cast<std::uintptr_t>(*p.resource_db);
        const std::uintptr_t table = db ? load<std::uintptr_t>(db + l.resource_db_list) : 0;
        if (!table) {
            runs_script = true;
        } else {
            for (std::int32_t i = 0; i < count; ++i)
                resources.push_back(load<std::int32_t>(load<std::uintptr_t>(table + static_cast<std::size_t>(i) * 8) +
                                                       l.resource_index));
            bool ok = true;
            const std::vector<std::int32_t>* consulted =
                valid(reinterpret_cast<std::uintptr_t>(category))
                    ? rule_ids(reinterpret_cast<std::uintptr_t>(category), which,
                               which == 0 ? l.upkeep_kind : l.second_kind, resources, ok)
                    : nullptr;
            if (!ok) runs_script = true;
            else if (consulted)
                for (std::int32_t i = 0; i < entries && !runs_script; ++i)
                    runs_script = std::binary_search(consulted->begin(), consulted->end(),
                                                     load<std::int32_t>(ids + static_cast<std::size_t>(i) * 4));
        }
    }
    original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
    if (runs_script) scripted.fetch_add(1, std::memory_order_relaxed);
    // Remember it (the outputs only when no script ran).
    const std::size_t need = 1 + key.size() + 2 + (runs_script ? 0 : static_cast<std::size_t>(count));
    if (memo.used + 1 > slot_limit || memo.arena.size() + need > arena_limit) {
        const std::uint64_t epoch = memo.epoch;
        memo.clear();
        memo.epoch = epoch;
        slot = hash & (slot_count - 1);
        while (memo.slot_hash[slot]) slot = (slot + 1) & (slot_count - 1);
    }
    const std::size_t at = memo.arena.size();
    memo.arena.push_back(key.size());
    memo.arena.insert(memo.arena.end(), key.begin(), key.end());
    memo.arena.push_back(runs_script ? 1 : 0);
    memo.arena.push_back(runs_script ? 0 : static_cast<std::uint64_t>(count));
    if (!runs_script)
        for (std::int32_t i = 0; i < count; ++i) memo.arena.push_back(load<std::uint64_t>(data + static_cast<std::size_t>(i) * 8));
    memo.slot_hash[slot] = hash;
    memo.slot_entry[slot] = static_cast<std::uint32_t>(at);
    ++memo.used;
    count_window();
}
}  // namespace

ResourceMemoPlaces resource_memo_places(unsigned char* base, const ResourceTableMemoLayout& l) noexcept {
    ResourceMemoPlaces p;
    p.profiler_flag = base + l.profiler_flag;
    p.clamp = reinterpret_cast<const volatile std::int64_t*>(base + l.clamp);
    p.resource_db = reinterpret_cast<void* const volatile*>(base + l.resource_db);
    p.upkeep_return = base + l.upkeep_return;
    p.second_return = base + l.second_return;
    return p;
}

void configure_resource_table_memo(const ResourceTableMemoLayout& layout, const ResourceMemoPlaces& places,
                                   const ResourceMemoWorld& world) noexcept {
    config.layout = layout;
    config.places = places;
    config.world = world;
}

bool resource_table_memo_routines_match(const unsigned char* base, const ResourceTableMemoLayout& l) noexcept {
    const Routine* routines[] = {&l.upkeep_pass, &l.second_pass, &l.upkeep_step, &l.second_step, &l.upkeep_rule_pass,
                                 &l.upkeep_parent_pass, &l.upkeep_add_pass, &l.second_rule_pass, &l.second_parent_pass,
                                 &l.second_add_pass, &l.apply, &l.category_lookup, &l.rule_lookup, &l.rule_id_lookup,
                                 &l.modifier_lookup, &l.record_value, &l.record_add, &l.record_parent};
    for (const Routine* r : routines)
        if (!r->rva || !r->size || !r->sha256 || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return l.upkeep_return && l.second_return && l.resource_db && l.modifier_definitions && l.clamp && l.profiler_flag &&
           l.category_parent && l.rule_lists && l.rule_list_stride && l.rule_list_count && l.rule_stride && l.rule_ids &&
           l.rule_id && l.list_ids && l.list_count && l.list_values && l.list_value_stride && l.vector_count &&
           l.resource_db_list && l.resource_index && l.valid_slot && l.no_modifier && l.upkeep_kind && l.second_kind;
}

void upkeep_step_entry(void* unused, void* category, void* scope, void* modifiers, std::int64_t multiplier, void* vector,
                       void* scratch, void* breakdown) {
    step(0, original_upkeep_step, config.places.upkeep_return, __builtin_return_address(0), unused, category, scope,
         modifiers, multiplier, vector, scratch, breakdown);
}

void second_step_entry(void* unused, void* category, void* scope, void* modifiers, std::int64_t multiplier, void* vector,
                       void* scratch, void* breakdown) {
    step(1, original_second_step, config.places.second_return, __builtin_return_address(0), unused, category, scope,
         modifiers, multiplier, vector, scratch, breakdown);
}

ResourceMemoTotals resource_table_memo_totals() noexcept {
    return {calls.load(), hits.load(), misses.load(), scripted.load(), passed.load()};
}

void forget_resource_table_memo() noexcept {
    memo.clear();
    memo.epoch = ~0ull;
}
}
