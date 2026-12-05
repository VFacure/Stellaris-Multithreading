#include "resource_table_memo.hpp"
#include "engine_caller.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include "feature_activity.hpp"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace smt {
ModifierStep original_upkeep_step = nullptr;
ModifierStep original_second_step = nullptr;

namespace {
constexpr std::size_t arena_limit = 8u << 20;                             // bytes per thread
constexpr std::size_t slot_count = 1u << 14;                              // open addressing, power of two
constexpr std::size_t slot_limit = slot_count / 2;
constexpr std::size_t category_limit = 4096;
constexpr int parent_limit = 64;
constexpr std::int32_t window_days = 30;
// A category whose calls on a thread are answered from memory less than 40% of the time after 4,096 of them stops being
// remembered on that thread until the next game: a miss costs more than the engine's step alone, so a low hit rate
// would cost time.
constexpr std::uint32_t cold_calls = 4096, cold_percent = 40;

struct Config {
    ResourceTableMemoLayout layout{};
    ResourceMemoPlaces places{};
    ResourceMemoWorld world{};
} config;

std::atomic<std::uint64_t> calls{0}, hits{0}, misses{0}, refused{0}, cold{0}, passed{0}, live{0};
SRWLOCK window_lock = SRWLOCK_INIT;
std::int32_t window_start = -1;
std::uint64_t window_epoch = 0;
std::uint64_t window_base[5]{};

// The 30-day activity summary (feature_activity.hpp) reads the memo's own totals.
void read_activity(std::uint64_t (&totals)[activity_slots]) noexcept {
    totals[0] = hits.load(std::memory_order_relaxed);
    totals[1] = misses.load(std::memory_order_relaxed);
    totals[2] = live.load(std::memory_order_relaxed);
    totals[3] = refused.load(std::memory_order_relaxed);
    totals[4] = cold.load(std::memory_order_relaxed);
    totals[5] = passed.load(std::memory_order_relaxed);
}
ActivityCounter activity{"resource_table_memo", Feature2::resource_table_memo,
                         {{activity_work, "answered from memory"}, {activity_work, "run and remembered"},
                          {activity_declined, "a triggered rule's modifier in the list"},
                          {activity_declined, "refused category"}, {activity_declined, "cold category"},
                          {activity_declined, "another call site, a tooltip, the profiler"}},
                         &read_activity};

void emit(const char* line) noexcept {
    if (config.world.sink) config.world.sink(line); else append_dll_log(line);
}

template<class T> T load(std::uintptr_t at) noexcept { T v; std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v); return v; }

std::uint64_t mix(std::uint64_t h, std::uint64_t v) noexcept {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

// One thread's memory, a byte arena of entries:
//   header (5 words: step, category, multiplier, clamp, count << 32 | entries), the vector (count words), the ids
//   (entries int32, padded to a word), the values (entries words), the outputs (count words).
struct RuleIds;
struct Local { std::uintptr_t key; bool memo, cold; std::uint32_t calls, hits; const RuleIds* guard; };
struct Memo {
    std::vector<unsigned char> arena;
    std::vector<std::uint64_t> slot_hash;   // 0: empty
    std::vector<std::uint32_t> slot_entry;  // arena offset
    std::size_t used = 0;
    std::uint64_t epoch = ~0ull;
    // This thread's copy of the per-category decisions, and its own hit counts.
    std::vector<Local> categories;
    std::vector<unsigned char> input;  // the input vector of a miss, kept before the engine's step writes it
    void clear_entries() {
        if (arena.capacity() < arena_limit) arena.reserve(arena_limit);
        arena.clear();
        slot_hash.assign(slot_count, 0);
        slot_entry.assign(slot_count, 0);
        used = 0;
    }
    void clear() {
        clear_entries();
        categories.clear();
    }
};
thread_local Memo memo;

// The inputs of one call, read where the engine keeps them.
struct Inputs {
    std::uint64_t header[5];
    const unsigned char* data;     // count words
    std::int32_t count;
    const unsigned char* ids;      // entries int32
    const unsigned char* values;   // entries slots of `stride` bytes, the first word read
    std::int32_t entries;
    std::size_t stride;
    std::size_t ids_bytes() const { return (static_cast<std::size_t>(entries) * 4 + 7) & ~std::size_t{7}; }
    std::size_t key_bytes() const { return 40 + static_cast<std::size_t>(count) * 8 + ids_bytes() + static_cast<std::size_t>(entries) * 8; }
};

// Four independent lanes, so the multiplies overlap.
struct Hasher {
    std::uint64_t lane[4] = {0x6a09e667f3bcc909ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull};
    unsigned next = 0;
    void add(std::uint64_t v) noexcept { lane[next & 3] = mix(lane[next & 3], v); ++next; }
    void add_bytes(const unsigned char* p, std::size_t n) noexcept {
        std::size_t i = 0;
        for (; i + 32 <= n; i += 32) {
            std::uint64_t w[4];
            std::memcpy(w, p + i, 32);
            lane[0] = mix(lane[0], w[0]); lane[1] = mix(lane[1], w[1]);
            lane[2] = mix(lane[2], w[2]); lane[3] = mix(lane[3], w[3]);
        }
        for (; i + 8 <= n; i += 8) { std::uint64_t w; std::memcpy(&w, p + i, 8); add(w); }
        if (i < n) { std::uint64_t w = 0; std::memcpy(&w, p + i, n - i); add(w); }
    }
    std::uint64_t done() const noexcept {
        const std::uint64_t h = mix(mix(mix(lane[0], lane[1]), lane[2]), lane[3]);
        return h ? h : 1;
    }
};

std::uint64_t hash_of(const Inputs& in) noexcept {
    Hasher h;
    h.add_bytes(reinterpret_cast<const unsigned char*>(in.header), sizeof in.header);
    h.add_bytes(in.data, static_cast<std::size_t>(in.count) * 8);
    h.add_bytes(in.ids, static_cast<std::size_t>(in.entries) * 4);
    for (std::int32_t i = 0; i < in.entries; ++i) h.add(load<std::uint64_t>(reinterpret_cast<std::uintptr_t>(in.values) + i * in.stride));
    return h.done();
}

// The entry holds exactly these inputs: every byte compared.
bool same(const unsigned char* entry, const Inputs& in) noexcept {
    if (std::memcmp(entry, in.header, sizeof in.header)) return false;
    const unsigned char* at = entry + sizeof in.header;
    const std::size_t vector_bytes = static_cast<std::size_t>(in.count) * 8;
    if (std::memcmp(at, in.data, vector_bytes)) return false;
    at += vector_bytes;
    if (std::memcmp(at, in.ids, static_cast<std::size_t>(in.entries) * 4)) return false;
    at += in.ids_bytes();
    for (std::int32_t i = 0; i < in.entries; ++i, at += 8)
        if (std::memcmp(at, in.values + i * in.stride, 8)) return false;
    return true;
}

void store(unsigned char* entry, const Inputs& in, const unsigned char* outputs) noexcept {
    std::memcpy(entry, in.header, sizeof in.header);
    unsigned char* at = entry + sizeof in.header;
    std::memcpy(at, in.data, static_cast<std::size_t>(in.count) * 8);
    at += static_cast<std::size_t>(in.count) * 8;
    std::memset(at, 0, in.ids_bytes());
    std::memcpy(at, in.ids, static_cast<std::size_t>(in.entries) * 4);
    at += in.ids_bytes();
    for (std::int32_t i = 0; i < in.entries; ++i, at += 8) std::memcpy(at, in.values + i * in.stride, 8);
    std::memcpy(at, outputs, static_cast<std::size_t>(in.count) * 8);
}

bool valid(std::uintptr_t category) noexcept {
    using Valid = bool (*)(std::uintptr_t);
    const std::uintptr_t table = load<std::uintptr_t>(category);
    return reinterpret_cast<Valid>(load<std::uintptr_t>(table + config.layout.valid_slot))(category);
}

// The per-category decision, made once per (category, step) the first time the game's economy uses it (its database
// is loaded by then and fixed after): answered from memory only when neither the category nor any parent the step
// visits has a rule of the kind the step consults. Such a rule is a triggered modifier (`triggered_upkeep_modifier` and
// the like) whose trigger reads the ship's scope; the step runs it when the rule's modifier is in the ship's list, so a
// category with one is refused and always runs the engine. Every decision is logged once.
struct Decision { std::uintptr_t key; bool memo, cold_logged; const RuleIds* guard; };
std::vector<Decision> decisions;           // shared, under decisions_lock
SRWLOCK decisions_lock = SRWLOCK_INIT;
constexpr std::size_t decisions_logged_limit = 256;
std::size_t decisions_logged = 0;

void category_name(std::uintptr_t category, char* out, std::size_t size) noexcept {
    const ResourceTableMemoLayout& l = config.layout;
    const std::uintptr_t text = category + l.category_name;  // the engine's std::string: chars or pointer, size, capacity
    const std::size_t length = load<std::size_t>(text + 0x10);
    const std::size_t capacity = load<std::size_t>(text + 0x18);
    const std::uintptr_t chars = capacity >= 16 ? load<std::uintptr_t>(text) : text;
    std::size_t n = 0;
    if (chars && length < 4096)
        for (; n < length && n + 1 < size; ++n) {
            const char c = load<char>(chars + n);
            out[n] = c >= 32 && c < 127 ? c : '?';
        }
    out[n] = 0;
}

// Rules of the step's kind in the category and every parent the step visits; -1 when the chain cannot be read.
int consulted_rules(std::uintptr_t category, std::size_t kind) noexcept {
    const ResourceTableMemoLayout& l = config.layout;
    int rules = 0;
    std::uintptr_t c = category;
    for (int depth = 0;; ++depth) {
        if (depth == parent_limit) return -1;
        const std::int32_t count = load<std::int32_t>(c + l.rule_lists + kind * l.rule_list_stride + l.rule_list_count);
        if (count < 0) return -1;
        rules += count;
        c = load<std::uintptr_t>(c + l.category_parent);
        if (!c || !valid(c)) break;
    }
    return rules;
}

// The modifier ids the triggered rules of a category wait for: every rule of the step's kind in the category and in each
// parent the step visits, its own id (+0x134) and its per-resource id pair (+0x48) for each resource the vector holds. A
// rule's trigger, the step's only read of the scope, runs only after one of these ids is found in the ship's modifier
// list with a value other than 0 (4.6.1: the rule routines 0x464440 and 0x464180, which the category's own rules go
// through, and their inline copies for the parents in the parent pass, 0x462acf, and the add pass, 0x4631f7; 4.6.0 the
// same shapes). So a call whose list holds none of them runs no trigger, and its step reads nothing outside the memo's
// key; a call whose list holds one runs the engine. Since the key holds the list's ids, a remembered entry, stored only
// for a list that held none, can only be found again by such a list: the check runs on a miss alone.
//
// Read once per (category, step), through ReadProcessMemory so that an unreadable field refuses the category instead of
// faulting. The pairs are read at the indices the engine reads them at (the database's first `count` resources, the
// vector's own count); the engine itself reads each of them for a category whose flags turn its rules on.
struct RuleIds {
    std::int32_t count = 0;  // the vector count the pairs were read for
    int rules = 0;
    std::size_t distinct = 0;
    std::uint32_t limit = 0;  // ids below it have a bit
    std::vector<std::uint64_t> bits;
    bool holds(std::int32_t id) const noexcept {
        const auto u = static_cast<std::uint32_t>(id);
        return u < limit && ((bits[u >> 6] >> (u & 63)) & 1);
    }
};
// Kept for the process, like the decisions: the categories are fixed once the game's database has loaded.
std::vector<std::unique_ptr<RuleIds>> rule_id_sets;  // under decisions_lock
constexpr std::uint32_t rule_id_limit = 1u << 24;    // a modifier id past this is not one (about 125,000 with 63 mods)
constexpr int rule_limit = 4096;

template<class T> bool read_safe(std::uintptr_t at, T& out) noexcept {
    SIZE_T done = 0;
    return at && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(at), &out, sizeof out, &done) &&
           done == sizeof out;
}

// nullptr when a field cannot be read or holds what cannot be a modifier id.
std::unique_ptr<RuleIds> collect_rule_ids(std::uintptr_t category, std::size_t kind, std::int32_t count) noexcept {
    const ResourceTableMemoLayout& l = config.layout;
    if (!config.places.resource_db || count <= 0 || count > 4096) return nullptr;
    const std::uintptr_t db = reinterpret_cast<std::uintptr_t>(*config.places.resource_db);
    std::uintptr_t list = 0;
    if (!read_safe(db + l.resource_db_list, list)) return nullptr;
    std::vector<std::int32_t> indices(static_cast<std::size_t>(count));
    for (std::int32_t i = 0; i < count; ++i) {
        std::uintptr_t resource = 0;
        std::int32_t& index = indices[static_cast<std::size_t>(i)];
        if (!read_safe(list + static_cast<std::uintptr_t>(i) * 8, resource) || !read_safe(resource + l.resource_index, index) ||
            index < 0 || index >= 65536)
            return nullptr;
    }
    std::vector<std::int32_t> ids;
    auto out = std::make_unique<RuleIds>();
    out->count = count;
    std::uintptr_t c = category;
    for (int depth = 0;; ++depth) {
        if (depth == parent_limit) return nullptr;
        const std::uintptr_t rule_list = c + l.rule_lists + kind * l.rule_list_stride;
        std::uintptr_t rules = 0;
        std::int32_t rule_count = 0;
        if (!read_safe(rule_list, rules) || !read_safe(rule_list + l.rule_list_count, rule_count) || rule_count < 0 ||
            out->rules + rule_count > rule_limit)
            return nullptr;
        for (std::int32_t r = 0; r < rule_count; ++r) {
            const std::uintptr_t rule = rules + static_cast<std::uintptr_t>(r) * l.rule_stride;
            std::int32_t id = 0;
            std::uintptr_t pairs = 0;
            if (!read_safe(rule + l.rule_id, id) || !read_safe(rule + l.rule_ids, pairs)) return nullptr;
            ids.push_back(id);
            for (const std::int32_t index : indices) {
                std::int32_t pair[2];
                if (!read_safe(pairs + static_cast<std::uintptr_t>(index) * 8, pair)) return nullptr;
                ids.push_back(pair[0]);
                ids.push_back(pair[1]);
            }
        }
        out->rules += rule_count;
        c = load<std::uintptr_t>(c + l.category_parent);
        if (!c || !valid(c)) break;
    }
    std::uint32_t top = 0;
    for (const std::int32_t id : ids) {
        if (id < 0 || static_cast<std::uint32_t>(id) >= rule_id_limit) return nullptr;
        top = std::max(top, static_cast<std::uint32_t>(id));
    }
    out->limit = ids.empty() ? 0 : (top / 64 + 1) * 64;
    out->bits.assign(out->limit / 64, 0);
    for (const std::int32_t id : ids) {
        const auto u = static_cast<std::uint32_t>(id);
        if (!((out->bits[u >> 6] >> (u & 63)) & 1)) ++out->distinct;
        out->bits[u >> 6] |= 1ull << (u & 63);
    }
    return out;
}

Local& category_local(std::uintptr_t category, int step, std::int32_t count) noexcept {
    const std::uintptr_t key = category << 1 | static_cast<std::uintptr_t>(step);
    for (auto& c : memo.categories)
        if (c.key == key) return c;
    if (memo.categories.size() >= category_limit) memo.categories.clear();
    bool decided = false, answer = false;
    const RuleIds* guard = nullptr;
    AcquireSRWLockShared(&decisions_lock);
    for (const Decision& d : decisions)
        if (d.key == key) { decided = true; answer = d.memo; guard = d.guard; break; }
    ReleaseSRWLockShared(&decisions_lock);
    if (!decided) {
        const ResourceTableMemoLayout& l = config.layout;
        const std::size_t kind = step == 0 ? l.upkeep_kind : l.second_kind;
        const int rules = valid(category) ? consulted_rules(category, kind) : 0;
        // A category with triggered rules is answered from memory for the lists that hold none of their modifier ids.
        std::unique_ptr<RuleIds> ids = rules > 0 ? collect_rule_ids(category, kind, count) : nullptr;
        answer = rules == 0 || ids != nullptr;
        const char* table = step == 0 ? "upkeep table" : "second table";
        AcquireSRWLockExclusive(&decisions_lock);
        bool known = false;
        for (const Decision& d : decisions)
            if (d.key == key) { answer = d.memo; guard = d.guard; known = true; break; }
        if (!known) {
            if (ids) {
                rule_id_sets.push_back(std::move(ids));
                guard = rule_id_sets.back().get();
            }
            decisions.push_back({key, answer, false, guard});
            if (decisions_logged < decisions_logged_limit) {
                ++decisions_logged;
                char name[96], line[320];
                category_name(category, name, sizeof name);
                if (guard)
                    std::snprintf(line, sizeof line,
                                  "resource_table_memo: %s, category %s: answered from memory when the ship's list holds none "
                                  "of the %zu modifier ids its %d triggered rule(s) wait for (they can read the ship)",
                                  table, name, guard->distinct, guard->rules);
                else if (answer)
                    std::snprintf(line, sizeof line, "resource_table_memo: %s, category %s: answered from memory (no triggered rule)",
                                  table, name);
                else if (rules < 0)
                    std::snprintf(line, sizeof line, "resource_table_memo: %s, category %s: refused (its parents cannot be read)",
                                  table, name);
                else
                    std::snprintf(line, sizeof line,
                                  "resource_table_memo: %s, category %s: refused, %d triggered rule(s) in it or its parents "
                                  "can read the ship and their modifier ids cannot be read", table, name, rules);
                emit(line);
            }
        }
        ReleaseSRWLockExclusive(&decisions_lock);
    }
    memo.categories.push_back({key, answer, false, 0, 0, guard});
    return memo.categories.back();
}

// Logs, once per category and step, that a thread stopped remembering it for a low hit rate.
void log_cold(std::uintptr_t category, int step, const Local& local) noexcept {
    const std::uintptr_t key = category << 1 | static_cast<std::uintptr_t>(step);
    bool first = false;
    AcquireSRWLockExclusive(&decisions_lock);
    for (Decision& d : decisions)
        if (d.key == key && !d.cold_logged) { d.cold_logged = true; first = true; break; }
    ReleaseSRWLockExclusive(&decisions_lock);
    if (!first) return;
    char name[96], line[256];
    category_name(category, name, sizeof name);
    std::snprintf(line, sizeof line,
                  "resource_table_memo: %s, category %s: %u of %u answered from memory, under %u%%; the engine runs it "
                  "until the next game", step == 0 ? "upkeep table" : "second table", name, local.hits, local.calls,
                  cold_percent);
    emit(line);
}

void count_window() noexcept {
    if (!config.world.day_key) return;
    const std::int64_t key = config.world.day_key(config.world.context);
    if (!key) return;
    const std::uint64_t epoch = static_cast<std::uint64_t>(key) >> 32;
    const std::int32_t day = static_cast<std::int32_t>(key & 0xffffffff) - 1;
    if (!TryAcquireSRWLockExclusive(&window_lock)) return;
    const std::uint64_t now[5] = {calls.load(std::memory_order_relaxed), hits.load(std::memory_order_relaxed),
                                  refused.load(std::memory_order_relaxed), passed.load(std::memory_order_relaxed),
                                  live.load(std::memory_order_relaxed)};
    if (window_start < 0 || epoch != window_epoch || day < window_start) {
        window_start = day;
        window_epoch = epoch;
        std::memcpy(window_base, now, sizeof now);
    } else if (day - window_start >= window_days) {
        char line[320];
        const std::uint64_t c = now[0] - window_base[0], h = now[1] - window_base[1];
        std::snprintf(line, sizeof line,
                      "resource_table_memo: %d days, %llu table steps, %llu answered from memory (%.1f%%), %llu with a "
                      "triggered rule's modifier in the list, %llu in refused categories, %llu outside the reviewed call "
                      "sites",
                      day - window_start, static_cast<unsigned long long>(c), static_cast<unsigned long long>(h),
                      c ? 100.0 * static_cast<double>(h) / static_cast<double>(c) : 0.0,
                      static_cast<unsigned long long>(now[4] - window_base[4]),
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
    // The inputs, where the engine keeps them.
    const std::uintptr_t descriptor = load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(vector));
    const std::uintptr_t list = reinterpret_cast<std::uintptr_t>(modifiers);
    Inputs in;
    in.data = reinterpret_cast<const unsigned char*>(load<std::uintptr_t>(descriptor));
    in.count = load<std::int32_t>(descriptor + l.vector_count);
    in.ids = reinterpret_cast<const unsigned char*>(load<std::uintptr_t>(list + l.list_ids));
    in.entries = load<std::int32_t>(list + l.list_count);
    in.values = reinterpret_cast<const unsigned char*>(load<std::uintptr_t>(list + l.list_values));
    in.stride = l.list_value_stride;
    if (in.count < 0 || in.entries < 0 || in.count > 4096 || in.entries > 65536 || (in.count && !in.data) ||
        (in.entries && (!in.ids || !in.values)) ||
        in.key_bytes() + static_cast<std::size_t>(in.count) * 8 > arena_limit / 4) {
        passed.fetch_add(1, std::memory_order_relaxed);
        original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
        return;
    }
    Local& local = category_local(reinterpret_cast<std::uintptr_t>(category), which, in.count);
    if (!local.memo || local.cold) {
        (local.memo ? cold : refused).fetch_add(1, std::memory_order_relaxed);
        original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
        count_window();
        return;
    }
    in.header[0] = static_cast<std::uint64_t>(which);
    in.header[1] = reinterpret_cast<std::uintptr_t>(category);
    in.header[2] = static_cast<std::uint64_t>(multiplier);
    in.header[3] = static_cast<std::uint64_t>(*p.clamp);
    in.header[4] = static_cast<std::uint64_t>(in.count) << 32 | static_cast<std::uint32_t>(in.entries);
    const std::uint64_t hash = hash_of(in);
    // Look it up: a hash only finds the candidate; every input is compared.
    std::size_t slot = hash & (slot_count - 1);
    for (;; slot = (slot + 1) & (slot_count - 1)) {
        if (!memo.slot_hash[slot]) break;
        if (memo.slot_hash[slot] != hash) continue;
        const unsigned char* entry = memo.arena.data() + memo.slot_entry[slot];
        if (!same(entry, in)) continue;
        hits.fetch_add(1, std::memory_order_relaxed);
        ++local.calls;
        ++local.hits;
        std::memcpy(const_cast<unsigned char*>(in.data), entry + in.key_bytes(), static_cast<std::size_t>(in.count) * 8);
        count_window();
        return;
    }
    // A category with triggered rules: a list that holds one of their modifier ids may run a trigger, which reads the
    // ship; the engine runs it and nothing is remembered. (A hit needs no such check: its list's ids equal a remembered
    // list's, which held none.)
    if (local.guard) {
        // The add pass visits the resources by the scratch vector's count, the rule pass by the vector's: the ids were
        // read for that count, so both must be it.
        bool rule_modifier = in.count != local.guard->count || !scratch ||
                             load<std::int32_t>(load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(scratch)) +
                                                l.vector_count) != in.count;
        for (std::int32_t i = 0; i < in.entries && !rule_modifier; ++i)
            rule_modifier = local.guard->holds(load<std::int32_t>(reinterpret_cast<std::uintptr_t>(in.ids) + i * 4u));
        if (rule_modifier) {
            live.fetch_add(1, std::memory_order_relaxed);
            original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
            count_window();
            return;
        }
    }
    // A miss: the engine's step, then its result remembered under the inputs as they were before it ran (the step writes
    // the vector in place).
    ++local.calls;
    misses.fetch_add(1, std::memory_order_relaxed);
    memo.input.assign(in.data, in.data + static_cast<std::size_t>(in.count) * 8);
    original(unused, category, scope, modifiers, multiplier, vector, scratch, breakdown);
    if (local.calls >= cold_calls && static_cast<std::uint64_t>(local.hits) * 100 < static_cast<std::uint64_t>(local.calls) * cold_percent) {
        local.cold = true;
        log_cold(reinterpret_cast<std::uintptr_t>(category), which, local);
        count_window();
        return;
    }
    const std::size_t need = in.key_bytes() + static_cast<std::size_t>(in.count) * 8;
    if (memo.used + 1 > slot_limit || memo.arena.size() + need > arena_limit) {
        memo.clear_entries();
        slot = hash & (slot_count - 1);
    }
    const std::size_t at = memo.arena.size();
    memo.arena.resize(at + need);
    Inputs before = in;
    before.data = memo.input.data();
    store(memo.arena.data() + at, before, in.data);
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
           l.resource_db_list && l.resource_index && l.valid_slot && l.no_modifier && l.upkeep_kind && l.second_kind &&
           l.category_name;
}

void upkeep_step_entry(void* unused, void* category, void* scope, void* modifiers, std::int64_t multiplier, void* vector,
                       void* scratch, void* breakdown) {
    step(0, original_upkeep_step, config.places.upkeep_return, smt::engine_caller(__builtin_return_address(0)), unused, category, scope,
         modifiers, multiplier, vector, scratch, breakdown);
}

void second_step_entry(void* unused, void* category, void* scope, void* modifiers, std::int64_t multiplier, void* vector,
                       void* scratch, void* breakdown) {
    step(1, original_second_step, config.places.second_return, smt::engine_caller(__builtin_return_address(0)), unused, category, scope,
         modifiers, multiplier, vector, scratch, breakdown);
}

ResourceMemoTotals resource_table_memo_totals() noexcept {
    return {calls.load(), hits.load(), misses.load(), refused.load(), cold.load(), passed.load(), live.load()};
}

void forget_resource_table_memo() noexcept {
    memo.clear();
    memo.epoch = ~0ull;
    memo.categories.clear();
}
}
