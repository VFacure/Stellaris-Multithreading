#include "path_cache.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "gui_cache.hpp"
#include "weekly_ai.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>

extern "C" {
void* smt_path_original_builder = nullptr;
void* smt_path_original_owner_changed = nullptr;
void* smt_path_original_rebuild[3] = {};
void* smt_path_original_storm[3] = {};
void* smt_path_original_live[smt::PathCacheLayout::max_live] = {};
// Starts at 1; moved only by the naked entries below: the path epoch by the table builder, the owner-change handler,
// the storm writers and the load fixup; the table sequence by the three rebuilders.
volatile std::uint64_t smt_path_epoch = 1;
volatile std::uint64_t smt_path_tables = 1;
// The gs-relative offset of the calling thread's marker pointer (its TLS slot), or 0 before configure_path_cache sets
// it. A live entry with a non-null marker pointer writes 1 through it.
volatile std::uint64_t smt_path_marker_slot = 0;
}

// The table builder's and the owner-change handler's entries: one locked increment, then the engine's routine with
// nothing else touched (rsp, every argument register and the stack arguments are as the caller left them).
extern "C" __attribute__((naked)) void smt_path_builder_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "lock inc qword ptr [rip + smt_path_epoch]\n"
        "jmp qword ptr [rip + smt_path_original_builder]\n"
        ".att_syntax prefix\n");
}
extern "C" __attribute__((naked)) void smt_path_owner_changed_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "lock inc qword ptr [rip + smt_path_epoch]\n"
        "jmp qword ptr [rip + smt_path_original_owner_changed]\n"
        ".att_syntax prefix\n");
}

// path_keep_days. A rebuilder's entry moves the table sequence, a storm writer's (and the load fixup's) the epoch; the
// same one increment and jump as above.
#define SMT_PATH_COUNTING_ENTRY(name, counter, original, index)                                                       \
    extern "C" __attribute__((naked)) void name() {                                                                    \
        asm volatile(".intel_syntax noprefix\n"                                                                        \
                     "lock inc qword ptr [rip + " #counter "]\n"                                                       \
                     "jmp qword ptr [rip + " #original " + " #index " * 8]\n"                                          \
                     ".att_syntax prefix\n");                                                                          \
    }
SMT_PATH_COUNTING_ENTRY(smt_path_rebuild_entry_0, smt_path_tables, smt_path_original_rebuild, 0)
SMT_PATH_COUNTING_ENTRY(smt_path_rebuild_entry_1, smt_path_tables, smt_path_original_rebuild, 1)
SMT_PATH_COUNTING_ENTRY(smt_path_rebuild_entry_2, smt_path_tables, smt_path_original_rebuild, 2)
SMT_PATH_COUNTING_ENTRY(smt_path_storm_entry_0, smt_path_epoch, smt_path_original_storm, 0)
SMT_PATH_COUNTING_ENTRY(smt_path_storm_entry_1, smt_path_epoch, smt_path_original_storm, 1)
SMT_PATH_COUNTING_ENTRY(smt_path_storm_entry_2, smt_path_epoch, smt_path_original_storm, 2)

// A live routine's entry: when the calling thread has a marker, mark it; then the engine's routine. rax is saved and
// restored (the engine's whole-program build may keep a value in a volatile register across a call it knows), the
// flags are dead at a call, and the stack is as the caller left it when the jump is taken.
#define SMT_PATH_LIVE_ENTRY(index)                                                                                     \
    extern "C" __attribute__((naked)) void smt_path_live_entry_##index() {                                             \
        asm volatile(".intel_syntax noprefix\n"                                                                        \
                     "push rax\n"                                                                                      \
                     "mov rax, qword ptr [rip + smt_path_marker_slot]\n"                                               \
                     "test rax, rax\n"                                                                                 \
                     "jz .Lsmt_path_live_done_" #index "\n"                                                            \
                     "mov rax, qword ptr gs:[rax]\n"                                                                   \
                     "test rax, rax\n"                                                                                 \
                     "jz .Lsmt_path_live_done_" #index "\n"                                                            \
                     "mov byte ptr [rax], 1\n"                                                                         \
                     ".Lsmt_path_live_done_" #index ":\n"                                                              \
                     "pop rax\n"                                                                                       \
                     "jmp qword ptr [rip + smt_path_original_live + " #index " * 8]\n"                                 \
                     ".att_syntax prefix\n");                                                                          \
    }
SMT_PATH_LIVE_ENTRY(0) SMT_PATH_LIVE_ENTRY(1) SMT_PATH_LIVE_ENTRY(2) SMT_PATH_LIVE_ENTRY(3)
SMT_PATH_LIVE_ENTRY(4) SMT_PATH_LIVE_ENTRY(5) SMT_PATH_LIVE_ENTRY(6) SMT_PATH_LIVE_ENTRY(7)
SMT_PATH_LIVE_ENTRY(8) SMT_PATH_LIVE_ENTRY(9) SMT_PATH_LIVE_ENTRY(10) SMT_PATH_LIVE_ENTRY(11)
SMT_PATH_LIVE_ENTRY(12) SMT_PATH_LIVE_ENTRY(13) SMT_PATH_LIVE_ENTRY(14) SMT_PATH_LIVE_ENTRY(15)
static_assert(smt::PathCacheLayout::max_live == 16, "one live entry per slot");

extern "C" {
void (*const smt_path_rebuild_entries[3])() = {&smt_path_rebuild_entry_0, &smt_path_rebuild_entry_1, &smt_path_rebuild_entry_2};
void (*const smt_path_storm_entries[3])() = {&smt_path_storm_entry_0, &smt_path_storm_entry_1, &smt_path_storm_entry_2};
void (*const smt_path_live_entries[smt::PathCacheLayout::max_live])() = {
    &smt_path_live_entry_0, &smt_path_live_entry_1, &smt_path_live_entry_2, &smt_path_live_entry_3,
    &smt_path_live_entry_4, &smt_path_live_entry_5, &smt_path_live_entry_6, &smt_path_live_entry_7,
    &smt_path_live_entry_8, &smt_path_live_entry_9, &smt_path_live_entry_10, &smt_path_live_entry_11,
    &smt_path_live_entry_12, &smt_path_live_entry_13, &smt_path_live_entry_14, &smt_path_live_entry_15};
}

namespace smt {
PathRequest original_path_request = nullptr;

namespace {
// The fixed buffers the key copies into; path_cache_routines_match refuses a layout that does not fit them.
constexpr std::size_t max_position = 0x20, max_context = 0x40, max_waypoint = 0x40, max_params = 0x40;
constexpr std::size_t slot_bits = 7, slot_count = std::size_t{1} << slot_bits;
constexpr std::size_t eta_slots = 8, route_slots = 16;
// path_keep_days: the countries whose tables a thread remembers, by index; a larger index keeps the day.
constexpr std::size_t memo_countries = 2048;
// A table longer than this is refused for the lasting key (it is not a path table).
constexpr std::uint32_t max_table = 1u << 22;
// What a lasting entry stores as its day.
constexpr std::int32_t lasting_day = -1;

std::uint64_t tick_ms() { return GetTickCount64(); }

// Written by configure_path_cache before the hooks are enabled; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
PathCacheLayout bound{};
GuiSites fleet_sites, eta_sites, route_sites;
bool day_on = false, eta_on = false, keep_on = false, route_on = false;
PathClock clock_ms = &tick_ms;
DWORD marker_index = TLS_OUT_OF_INDEXES;

template <class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }
template <class T> void store(unsigned char* at, T value) noexcept { *reinterpret_cast<volatile T*>(at) = value; }
template <class F> F routine(std::uintptr_t rva) noexcept { return reinterpret_cast<F>(reinterpret_cast<std::uintptr_t>(image) + rva); }

using Context = void* (*)(void* out, void* fleet);
using Params = void* (*)(void* out, void* fleet);
using Insert = void* (*)(void* vector, std::int32_t index, const void* waypoint);
using Valid = std::uint64_t (*)(const void* self);

// Zero-filled before use, so the bytes a field leaves alone compare equal. No padding: arrays first, then 8-byte and
// 4-byte fields in pairs. `params` and `world` stay zero without path_keep_days; `day` is zero with it (the entry
// keeps the day it lasts for).
struct Key {
    unsigned char from[max_position]; unsigned char to[max_position]; unsigned char context[max_context];
    unsigned char params[max_params];
    const void* via; std::uint64_t epoch; std::uint64_t world;
    std::uint32_t fleet_id; std::int32_t mode; std::int32_t day; std::uint32_t valid;
};
static_assert(sizeof(Key) == 2 * max_position + max_context + max_params + 40, "Key has no padding");

// A kept path: its waypoints as the engine's append wrote them, on the process heap, reused while it fits.
struct Path { std::uint32_t count = 0, capacity = 0; unsigned char* waypoints = nullptr; };
struct Entry { Key key; Path path; std::int32_t day; bool valid; };
// path_keep_days: the owner's three path tables as last hashed on this thread, at a table sequence, for this very country
// object (a load or a new game that reuses an id or an address is another object or another sequence, never a stale hit).
struct Memo { std::uint32_t id; std::uint32_t used; std::uint64_t sequence; std::uint64_t hash; const unsigned char* object; };
struct Table {
    Entry slots[slot_count];
    Memo owners[memo_countries];
    std::uint64_t relations_sequence, relations_hash;   // every country's relation table, at a sequence (0: never)
    const unsigned char* relations_entries; std::uint32_t relations_count;   // the registry that hash was made over
};
thread_local Table* table = nullptr;
thread_local PathCounts counts{};
// The thread's marker: a live entry writes 1 here while the TLS slot points to it.
thread_local unsigned char marker = 0;
thread_local bool marker_bound = false;   // the TLS slot points to `marker` on this thread

struct EtaKey { const void* fleet; const void* via; std::uint32_t fleet_id; std::uint32_t target; std::int32_t mode; std::uint32_t zero; };
struct EtaEntry { EtaKey key; Path path; std::uint64_t built; bool valid; };
EtaEntry eta_table[eta_slots];   // only the GUI thread touches it
std::uint64_t eta_kept = 0, eta_computed = 0;

// route_line_throttle: a human's fleet's route at a route site, on the GUI thread. Zero-filled before use; no padding.
struct RouteKey { unsigned char to[max_position]; const void* fleet; const void* via; std::uint32_t fleet_id; std::int32_t mode; std::uint32_t valid, zero; };
static_assert(sizeof(RouteKey) == max_position + 32, "RouteKey has no padding");
struct RouteEntry { RouteKey key; Path path; std::uint64_t built; bool valid; };
RouteEntry route_table[route_slots];   // only the GUI thread touches it
std::uint64_t route_kept = 0, route_computed = 0;

std::uint64_t hash(const void* data, std::size_t size) noexcept {
    std::uint64_t h = 1469598103934665603ull;
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 1099511628211ull;
    // FNV leaves the last bytes (mode, day, epoch) weakly mixed into the top bits the slot is taken from; a 64-bit
    // finalizer spreads every byte over all of them.
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33;
    return h;
}

// A table's bytes, eight at a time (the engine's tables are kilobytes; this runs at every request for the intel).
std::uint64_t mix(std::uint64_t h, std::uint64_t v) noexcept {
    h = (h ^ v) * 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 29);
}
std::uint64_t mix_bytes(std::uint64_t h, const unsigned char* p, std::size_t n) noexcept {
    h = mix(h, n);
    for (; n >= 8; p += 8, n -= 8) { std::uint64_t w; std::memcpy(&w, p, 8); h = mix(h, w); }
    std::uint64_t w = 0;
    std::memcpy(&w, p, n);
    return mix(h, w);
}
// One engine vector of a country: its data pointer and count, `element` bytes each. False when it cannot be one.
bool mix_table(std::uint64_t& h, const unsigned char* object, std::size_t data, std::size_t count, std::size_t element) noexcept {
    const std::int32_t n = load<std::int32_t>(object + count);
    const auto* p = load<const unsigned char*>(object + data);
    if (n < 0 || static_cast<std::uint32_t>(n) > max_table || (n && !p)) return false;
    h = mix_bytes(h, p, static_cast<std::size_t>(n) * element);
    return true;
}

bool keep(Path& path, const unsigned char* waypoints, std::uint32_t count) noexcept {
    const std::size_t bytes = static_cast<std::size_t>(count) * bound.waypoint_size;
    if (count > path.capacity) {
        void* grown = path.waypoints ? HeapReAlloc(GetProcessHeap(), 0, path.waypoints, bytes)
                                     : HeapAlloc(GetProcessHeap(), 0, bytes);
        if (!grown) return false;
        path.waypoints = static_cast<unsigned char*>(grown);
        path.capacity = count;
    }
    if (bytes) std::memcpy(path.waypoints, waypoints, bytes);
    path.count = count;
    return true;
}

// The out path after the engine's request: its waypoint count and the vector's buffer.
std::int32_t out_count(const unsigned char* out) noexcept { return load<std::int32_t>(out + bound.out_count_offset); }
const unsigned char* out_waypoints(const unsigned char* out) noexcept {
    return load<const unsigned char*>(out + bound.vector_offset + bound.vector_data_offset);
}

// Writes a kept path into the caller's fresh path object exactly as the request does: the count reset, then one
// engine append per waypoint at the end of the vector.
void write_back(unsigned char* out, const Path& path) noexcept {
    store<std::int32_t>(out + bound.out_count_offset, 0);
    unsigned char* vector = out + bound.vector_offset;
    const auto append = routine<Insert>(bound.insert.rva);
    for (std::uint32_t i = 0; i < path.count; ++i)
        append(vector, load<std::int32_t>(vector + bound.vector_count_offset), path.waypoints + i * bound.waypoint_size);
}

Table* thread_table() noexcept {
    if (!table) {
        table = static_cast<Table*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Table)));
    }
    return table;
}

// path_keep_days: the owner's three path tables on this thread, hashed again only when a rebuilder has run since.
bool owner_tables(Table& t, const unsigned char* owner, std::uint64_t sequence, std::uint64_t& out) noexcept {
    const std::uint32_t id = load<std::uint32_t>(owner + weekly.country_id_offset);
    const std::uint32_t index = id & 0xffffffu;
    if (index >= memo_countries) return false;
    Memo& m = t.owners[index];
    if (m.used && m.id == id && m.sequence == sequence && m.object == owner) { out = m.hash; return true; }
    std::uint64_t h = id;
    if (!mix_table(h, owner, bound.nodes_data, bound.nodes_count, 1) || !mix_table(h, owner, bound.systems_data, bound.systems_count, 2) ||
        !mix_table(h, owner, bound.relations_data, bound.relations_count, 1))
        return false;
    m.id = id; m.used = 1; m.sequence = sequence; m.hash = h; m.object = owner;
    out = h;
    return true;
}
// Every country's relation table (a system's owner's table is read for the fleet's owner), at the same rule.
bool every_relation(Table& t, std::uint64_t sequence, std::uint64_t& out) noexcept {
    const auto* registry = load<const unsigned char*>(image + weekly.country_registry_global_rva);
    if (!registry) return false;   // the main menu: no countries, so nothing lasts
    const std::uint32_t count = load<std::uint32_t>(registry + weekly.registry_count_offset);
    const auto* entries = load<const unsigned char*>(registry + weekly.registry_entries_offset);
    if (count > max_table || (count && !entries)) return false;
    if (t.relations_sequence == sequence && t.relations_entries == entries && t.relations_count == count) { out = t.relations_hash; return true; }
    std::uint64_t h = count;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* c = load<const unsigned char*>(entries + i * weekly.registry_entry_stride + weekly.registry_entry_object_offset);
        if (!c) { h = mix(h, 0); continue; }
        h = mix(h, load<std::uint32_t>(c + weekly.country_id_offset));
        if (!mix_table(h, c, bound.relations_data, bound.relations_count, 1)) return false;
    }
    t.relations_sequence = sequence; t.relations_hash = h; t.relations_entries = entries; t.relations_count = count;
    out = h;
    return true;
}

// path_keep_days: the key fields that let a path last (the search parameters and the world it reads). False when this
// request can only keep the day (the owner's flags switch the intel rules, a table is not one, or a rebuilder ran
// while the tables were hashed).
bool lasting_fields(Table& t, const unsigned char* owner, void* fleet, Key& key) noexcept {
    const auto* flags_object = load<const unsigned char*>(owner + bound.flags_object);
    if (!flags_object) return false;
    const std::uint64_t flags = load<std::uint64_t>(flags_object + bound.flags_offset);
    if ((flags >> bound.intel_override_bit) & 1u) return false;
    // The parameters, exactly as the search builds them for a valid fleet.
    const auto* fleet_bytes = static_cast<const unsigned char*>(fleet);
    const auto* valid_object = fleet_bytes + bound.fleet_valid_object;
    if (static_cast<std::uint8_t>(load<Valid>(load<const unsigned char*>(valid_object) + bound.fleet_valid_slot)(valid_object))) {
        alignas(16) unsigned char params[max_params] = {};
        routine<Params>(bound.params.rva)(params, fleet);
        std::memcpy(key.params, params, bound.params_size);
    }
    const std::uint64_t before = __atomic_load_n(&smt_path_tables, __ATOMIC_ACQUIRE);
    std::uint64_t tables = 0, relations = 0;
    if (!owner_tables(t, owner, before, tables) || !every_relation(t, before, relations)) return false;
    // No writer the static map could pin: the intel table and the remembered systems, and the storm table.
    std::uint64_t world = mix(mix(tables, relations), flags);
    if (!mix_table(world, owner, bound.intel_data, bound.intel_count, 1) ||
        !mix_table(world, owner, bound.memory_data, bound.memory_count, bound.memory_entry_size))
        return false;
    const auto* storms = load<const unsigned char*>(image + bound.storm_table_rva);
    if (storms && !mix_table(world, storms, weekly.registry_entries_offset, weekly.registry_count_offset, weekly.registry_entry_stride))
        return false;
    world = mix(world, load<std::int32_t>(owner + weekly.at_war_offset) != 0);
    world = mix(world, load<std::uint8_t>(image + bound.intel_global_rva));
    world = mix(world, load<std::uint32_t>(image + bound.system_rule_rva));
    if (__atomic_load_n(&smt_path_tables, __ATOMIC_ACQUIRE) != before) return false;
    key.world = world | 1;   // never zero, so a lasting key never equals one made without these fields
    return true;
}

// The key of a request the day cache may keep; false for a fleet a human plays (or no fleet, or no game day).
// `lasting` says whether the computed path may outlive the day (path_keep_days).
enum class Verdict { keep, human, pass };
Verdict make_key(const unsigned char* from, const unsigned char* to, const void* via, void* fleet, std::int32_t mode, Key& key,
                 std::int32_t& day, bool& lasting) noexcept {
    lasting = false;
    if (!fleet || !from || !to || !via) return Verdict::pass;
    day = engine_day(image, weekly);
    if (day < 0) return Verdict::pass;
    std::memset(&key, 0, sizeof key);
    // The engine's own context for this fleet: what the search sees of it. Its owner decides who the fleet belongs to.
    alignas(16) unsigned char context[max_context] = {};
    routine<Context>(bound.context.rva)(context, fleet);
    const auto* owner = load<const unsigned char*>(context + bound.context_owner_offset);
    if (!owner || !country_is_ai(owner, weekly)) return Verdict::human;
    std::memcpy(key.context, context, bound.context_size);
    std::memcpy(key.from, from + bound.position_offset, bound.position_size);
    std::memcpy(key.to, to + bound.position_offset, bound.position_size);
    key.via = via;
    key.valid = static_cast<std::uint8_t>(load<Valid>(load<const unsigned char*>(static_cast<const unsigned char*>(via)) + bound.valid_slot)(via));
    key.fleet_id = load<std::uint32_t>(static_cast<const unsigned char*>(fleet) + bound.fleet_id_offset);
    key.mode = mode;
    // Read before the engine computes: a change while it runs leaves the entry under the old epoch, never asked again.
    key.epoch = __atomic_load_n(&smt_path_epoch, __ATOMIC_ACQUIRE);
    if (!keep_on) {
        key.day = day;
        return Verdict::keep;
    }
    Table* t = thread_table();
    if (t) lasting = lasting_fields(*t, owner, fleet, key);
    if (!lasting) std::memset(key.params, 0, sizeof key.params), key.world = 0;
    return Verdict::keep;
}

std::size_t slot_of(const Key& key) noexcept { return static_cast<std::size_t>(hash(&key, sizeof key) >> (64 - slot_bits)); }

// The activity summary (feature_activity.hpp), for all four features of this file, from every thread.
ActivityCounter day_activity{"path_day_cache", path_day_cache,
                             {{activity_work, "paths served from the cache"},
                              {activity_other, "computed and kept"},
                              {activity_other, "computed, too long to keep"},
                              {activity_declined, "a human's fleet"},
                              {activity_declined, "not cacheable"}}};
ActivityCounter keep_activity{"path_keep_days", Feature2::path_keep_days,
                              {{activity_work, "paths served from an earlier day"},
                               {activity_other, "lasting searches that read live fleets (kept for the day)"}}};
ActivityCounter eta_activity{"cursor_eta_throttle", cursor_eta_throttle,
                             {{activity_work, "ETA paths drawn again"},
                              {activity_other, "computed and kept"},
                              {activity_declined, "not the GUI thread, or no fleet"}}};
ActivityCounter route_activity{"route_line_throttle", Feature2::route_line_throttle,
                               {{activity_work, "route lines drawn again"}, {activity_other, "computed and kept"}}};

void day_cached(unsigned char* out, const unsigned char* from, const unsigned char* to, const void* via, void* fleet, std::int32_t mode) {
    Key key;
    std::int32_t day = 0;
    bool lasting = false;
    const Verdict verdict = make_key(from, to, via, fleet, mode, key, day, lasting);
    if (verdict != Verdict::keep) {
        ++(verdict == Verdict::human ? counts.human : counts.passed);
        day_activity.add(verdict == Verdict::human ? 3 : 4);
        original_path_request(out, from, to, via, fleet, mode);
        return;
    }
    Table* t = thread_table();
    if (!t) {
        ++counts.passed;
        day_activity.add(4);
        original_path_request(out, from, to, via, fleet, mode);
        return;
    }
    Entry& entry = t->slots[slot_of(key)];
    if (entry.valid && !std::memcmp(&entry.key, &key, sizeof key) && (entry.day == lasting_day || entry.day == day)) {
        ++counts.hits;
        day_activity.add(0);
        if (entry.day == lasting_day) {
            ++counts.carried;
            keep_activity.add(0);
        }
        write_back(out, entry.path);
        return;
    }
    // A lasting computation must not reach live state: the marker says whether it did.
    if (keep_on && !marker_bound) marker_bound = TlsSetValue(marker_index, &marker) != 0;
    if (keep_on && !marker_bound) lasting = false;
    marker = 0;
    original_path_request(out, from, to, via, fleet, mode);
    const bool reached_live = marker != 0;
    const std::int32_t count = out_count(out);
    if (count < 0 || static_cast<std::uint32_t>(count) > bound.max_waypoints) {
        ++counts.oversize;
        day_activity.add(2);
        return;
    }
    ++counts.misses;
    day_activity.add(1);
    if (lasting && reached_live) {
        ++counts.tainted;
        keep_activity.add(1);
    }
    entry.valid = false;
    if (keep(entry.path, out_waypoints(out), static_cast<std::uint32_t>(count))) {
        entry.key = key;
        entry.day = lasting && !reached_live ? lasting_day : day;
        entry.valid = true;
    }
}

void eta_throttled(unsigned char* out, const unsigned char* from, const unsigned char* to, const void* via, void* fleet, std::int32_t mode) {
    if (!fleet || !to || !on_gui_thread()) {
        ++counts.passed;
        eta_activity.add(2);
        original_path_request(out, from, to, via, fleet, mode);
        return;
    }
    const EtaKey key{fleet, via, load<std::uint32_t>(static_cast<const unsigned char*>(fleet) + bound.fleet_id_offset),
                     load<std::uint32_t>(to + bound.system_id_offset), mode, 0};
    const std::uint64_t now = clock_ms();
    EtaEntry& entry = eta_table[hash(&key, sizeof key) % eta_slots];
    if (entry.valid && !std::memcmp(&entry.key, &key, sizeof key) && now >= entry.built && now - entry.built < bound.eta_max_age_ms) {
        ++eta_kept;
        eta_activity.add(0);
        write_back(out, entry.path);
        return;
    }
    original_path_request(out, from, to, via, fleet, mode);
    ++eta_computed;
    eta_activity.add(1);
    const std::int32_t count = out_count(out);
    entry.valid = false;
    if (count >= 0 && static_cast<std::uint32_t>(count) <= bound.max_waypoints &&
        keep(entry.path, out_waypoints(out), static_cast<std::uint32_t>(count))) {
        entry.key = key;
        entry.built = now;
        entry.valid = true;
    }
}

// route_line_throttle: true when a route site's call is for a human's fleet on the GUI thread (the context builder's
// owner, as the day cache decides it).
bool human_on_gui(const void* via, void* fleet) noexcept {
    if (!fleet || !via) return false;
    alignas(16) unsigned char context[max_context] = {};
    routine<Context>(bound.context.rva)(context, fleet);
    const auto* owner = load<const unsigned char*>(context + bound.context_owner_offset);
    // The owner first: the GUI thread is the first thread that asks, and an AI fleet's call must never be it.
    return owner && !country_is_ai(owner, weekly) && on_gui_thread();
}
RouteKey route_key(const unsigned char* to, const void* via, void* fleet, std::int32_t mode) noexcept {
    RouteKey key;
    std::memset(&key, 0, sizeof key);
    std::memcpy(key.to, to + bound.position_offset, bound.position_size);
    key.fleet = fleet;
    key.via = via;
    key.fleet_id = load<std::uint32_t>(static_cast<const unsigned char*>(fleet) + bound.fleet_id_offset);
    key.mode = mode;
    key.valid = static_cast<std::uint8_t>(load<Valid>(load<const unsigned char*>(static_cast<const unsigned char*>(via)) + bound.valid_slot)(via));
    return key;
}
// A human's fleet's route on the GUI thread: drawn again while the kept one is younger than the age, else computed by
// the engine and kept.
void route_throttled(unsigned char* out, const unsigned char* from, const unsigned char* to, const void* via, void* fleet, std::int32_t mode) {
    const RouteKey key = route_key(to, via, fleet, mode);
    const std::uint64_t now = clock_ms();
    RouteEntry& entry = route_table[hash(&key, sizeof key) % route_slots];
    if (entry.valid && !std::memcmp(&entry.key, &key, sizeof key) && now >= entry.built && now - entry.built < bound.eta_max_age_ms) {
        ++route_kept;
        route_activity.add(0);
        write_back(out, entry.path);
        return;
    }
    ++counts.human;
    original_path_request(out, from, to, via, fleet, mode);
    ++route_computed;
    route_activity.add(1);
    const std::int32_t count = out_count(out);
    entry.valid = false;
    if (count >= 0 && static_cast<std::uint32_t>(count) <= bound.max_waypoints &&
        keep(entry.path, out_waypoints(out), static_cast<std::uint32_t>(count))) {
        entry.key = key;
        entry.built = now;
        entry.valid = true;
    }
}

__attribute__((noinline)) void serve(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode,
                                     std::uintptr_t site) {
    auto* path = static_cast<unsigned char*>(out);
    const auto* start = static_cast<const unsigned char*>(from);
    const auto* goal = static_cast<const unsigned char*>(to);
    if (eta_on && eta_sites.contains(site)) return eta_throttled(path, start, goal, via, fleet, mode);
    if (route_on && route_sites.contains(site) && goal && human_on_gui(via, fleet))
        return route_throttled(path, start, goal, via, fleet, mode);
    if (day_on && fleet_sites.contains(site)) return day_cached(path, start, goal, via, fleet, mode);
    ++counts.passed;
    original_path_request(out, from, to, via, fleet, mode);
}

bool routine_ok(const unsigned char* base, const Routine& r) noexcept { return r.size && expected_code(base + r.rva, r.size, r.sha256); }
}

bool path_cache_routines_match(const unsigned char* base, const PathCacheLayout& layout) noexcept {
    const Routine* routines[] = {&layout.request, &layout.context, &layout.insert, &layout.builder, &layout.owner_changed};
    for (const Routine* r : routines)
        if (!routine_ok(base, *r)) return false;
    if (!layout.position_size || layout.position_size > max_position || !layout.context_size || layout.context_size > max_context ||
        layout.context_owner_offset + 8 > layout.context_size || !layout.waypoint_size || layout.waypoint_size > max_waypoint ||
        layout.vector_offset + layout.vector_count_offset != layout.out_count_offset || !layout.max_waypoints ||
        !layout.eta_max_age_ms || layout.eta_site_count != 1)
        return false;
    return gui_sites_match(base, layout.sites, layout.site_count, layout.request.rva) &&
           gui_sites_match(base, layout.eta_sites, layout.eta_site_count, layout.request.rva);
}

bool path_keep_routines_match(const unsigned char* base, const PathCacheLayout& layout) noexcept {
    const Routine* routines[] = {&layout.params, &layout.rebuild_nodes, &layout.rebuild_systems, &layout.rebuild_relations,
                                 &layout.storm_add, &layout.storm_remove, &layout.load_fixup};
    for (const Routine* r : routines)
        if (!routine_ok(base, *r)) return false;
    if (!layout.live || !layout.live_count || layout.live_count > PathCacheLayout::max_live) return false;
    for (std::size_t i = 0; i < layout.live_count; ++i)
        if (!routine_ok(base, layout.live[i])) return false;
    if (!layout.params_size || layout.params_size > max_params || layout.fleet_valid_slot % 8 || !layout.memory_entry_size ||
        layout.intel_override_bit > 63 || !layout.intel_global_rva || !layout.storm_table_rva || !layout.flags_object ||
        !layout.system_rule_rva || !layout.nodes_count || !layout.systems_count || !layout.relations_count || !layout.intel_count ||
        !layout.memory_count)
        return false;
    return true;
}

bool path_route_sites_match(const unsigned char* base, const PathCacheLayout& layout) noexcept {
    if (!layout.route_sites || layout.route_site_count != 2) return false;
    for (std::size_t i = 0; i < layout.route_site_count; ++i) {
        bool fleet_site = false;
        for (std::size_t k = 0; k < layout.site_count; ++k) fleet_site |= layout.sites[k].site == layout.route_sites[i].site;
        if (!fleet_site) return false;
    }
    return gui_sites_match(base, layout.route_sites, layout.route_site_count, layout.request.rva);
}

bool configure_path_cache(const unsigned char* base, const WeeklyAiLayout& weekly_layout, const PathCacheLayout& layout,
                          bool day_cache, bool eta_throttle, PathClock clock, bool keep_days, bool route_throttle) noexcept {
    image = base;
    weekly = weekly_layout;
    bound = layout;
    fleet_sites.bind(base, layout.sites, layout.site_count);
    eta_sites.bind(base, layout.eta_sites, layout.eta_site_count);
    route_sites.bind(base, layout.route_sites, layout.route_site_count);
    day_on = day_cache;
    eta_on = eta_throttle;
    route_on = route_throttle && layout.route_site_count;
    clock_ms = clock ? clock : &tick_ms;
    keep_on = false;
    if (day_cache && keep_days) {
        // The marker lives in one of the 64 TLS slots the TEB holds inline (gs:[0x1480 + 8 * index]).
        if (marker_index == TLS_OUT_OF_INDEXES) marker_index = TlsAlloc();
        if (marker_index == TLS_OUT_OF_INDEXES || marker_index >= 64) return false;
        smt_path_marker_slot = 0x1480 + 8ull * marker_index;
        keep_on = true;
    }
    for (auto& e : eta_table) e.valid = false;
    eta_kept = 0; eta_computed = 0;
    for (auto& e : route_table) e.valid = false;
    route_kept = 0; route_computed = 0;
    if (table) {
        for (auto& e : table->slots) e.valid = false;
        for (auto& m : table->owners) m.used = 0;
        table->relations_sequence = 0;
    }
    counts = {};
    return true;
}

void path_request_entry(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode) {
    serve(out, from, to, via, fleet, mode, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

PathCounts path_cache_thread_counts() noexcept {
    const PathCounts now = counts;
    counts = {};
    return now;
}

std::uint64_t eta_paths_kept() noexcept { return eta_kept; }
std::uint64_t eta_paths_computed() noexcept { return eta_computed; }
std::uint64_t route_paths_kept() noexcept { return route_kept; }
std::uint64_t route_paths_computed() noexcept { return route_computed; }
std::uint64_t path_epoch() noexcept { return __atomic_load_n(&smt_path_epoch, __ATOMIC_ACQUIRE); }
std::uint64_t path_table_sequence() noexcept { return __atomic_load_n(&smt_path_tables, __ATOMIC_ACQUIRE); }

bool path_cache_slot(const void* from, const void* to, const void* via, void* fleet, std::int32_t mode, std::size_t* slot) noexcept {
    Key key;
    std::int32_t day = 0;
    bool lasting = false;
    if (make_key(static_cast<const unsigned char*>(from), static_cast<const unsigned char*>(to), via, fleet, mode, key, day, lasting) != Verdict::keep)
        return false;
    *slot = slot_of(key);
    return true;
}
}
