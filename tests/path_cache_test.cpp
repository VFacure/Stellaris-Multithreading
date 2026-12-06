// Features path_day_cache (bit 2^44) and cursor_eta_throttle (bit 2^45): the engine's general path request and its
// waypoint append (with the same-system routine the request calls), extracted from the installed executable and run
// for real at their own RVAs in a fake image. The request's other callees are stubs at their RVAs: the context
// builder, the galaxy search (a deterministic path drawn from everything it reads, the world included), the gateway
// step, the two waypoint position routines and the allocator; the append's own callees (allocate, move, adopt the
// buffer, free) are stubs too. The registries, null objects and the game date are the fake image's.
// A call is placed at every reviewed site (the eleven fleet sites and the ETA site), each with a frame that passes the
// two stack arguments, so a call through it returns to the reviewed site as in the game; one more call at an unreviewed
// place gives the engine's own answer, which no cache ever serves. The table builder and the owner-change handler are
// stand-ins at their RVAs behind the production naked entries. The production hooks are installed with MinHook.
// Every path is compared, waypoint by waypoint, with the engine's path for the same world.
// path_keep_days: the search stand-in also reads what the lasting key covers, as the engine's search does: the
// parameters (through the engine's builder at its RVA, a stub), the owner's lane, systems and relations tables, every
// country's relations table, the owner's intel table and remembered systems, the storm table, the war count, the
// flags, the intel debug byte and the rule global. One computation in three also calls one of the live routines at its
// RVA (behind the production marker entries), and its answer comes from live state. The rebuilders, the storm writers
// and the load fixup are stand-ins at their RVAs behind the production naked entries; a rebuilder rewrites its table.
// Usage: path_cache_test.exe <build-id> <path_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "gui_cache.hpp"
#include "path_cache.hpp"
#include "smt_api.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <tuple>
#include <thread>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

// The request's callees and globals (its externals; checked against the fixture in main), and the append's.
const std::uint64_t rva_search = P(0xb6af10), rva_gateway = P(0x96ac30), rva_step_a = P(0xf479e0), rva_step_b = P(0xf47e80),
                        rva_same_system = P(0xf48540), rva_free = P(0x21da1ac);
const std::uint64_t rva_systems = P(0x3341100), rva_null_system = P(0x33408f0), rva_null_country = P(0x333ee98),
                        rva_fallback = P(0x333fdc8);
const std::uint64_t rva_list_vtable = P(0x251add0), rva_builder_vtable = P(0x25bc800), rva_position_vtable = P(0x251f230);
const std::uint64_t rva_alloc = P(0x21da1b4), rva_move = P(0x288bf0), rva_adopt = P(0x265df0), rva_rotate = P(0xf58ef0),
                        rva_growth = P(0x278c3e0);
constexpr std::uint64_t other_call = 0x2000;  // an unreviewed place for the reference call

static const smt::PathCacheLayout* L = nullptr;
static const smt::WeeklyAiLayout* W = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;

// ---- the world ----------------------------------------------------------------------------------------------------
constexpr int system_count = 48, country_count = 6, fleet_count = 64, workers = 4;
constexpr std::size_t system_size = 0x40, country_size = 0x3600, fleet_size = 0x1300, position_size = 0x30, out_size = 0x30;
// Fleet fields the context stub reads (the real builder reads these and more); the owner id is the logistics layout's.
constexpr std::size_t fleet_kind = 0x100, fleet_flags = 0x104, fleet_type = 0x108, fleet_home = 0x10c, fleet_owner = 0x448;
static std::vector<unsigned char> systems(system_count * system_size), countries((country_count + 1) * country_size),
    fleets(fleet_count * fleet_size), entries(system_count * 16);
static unsigned char registry[0x40], null_system[system_size], fallback[system_size], game_state[0x100];
static unsigned char* system_at(int s) { return systems.data() + s * system_size; }
static unsigned char* country(int c) { return countries.data() + c * country_size; }  // c == country_count: null
static unsigned char* fleet(int f) { return fleets.data() + f * fleet_size; }
static std::atomic<std::uint64_t> world{0x5eed};       // what borders, wars and storms are today; the search reads it
static std::atomic<std::uint64_t> searches{0};
static std::atomic<int> oversize_from{-1};              // a start system whose paths are longer than max_waypoints

static std::uint64_t valid_of(const unsigned char* self) { return 0x4200ull | self[0x10]; }
static void* object_vtable[2] = {nullptr, reinterpret_cast<void*>(&valid_of)};

static const unsigned char* system_by_id(std::uint32_t id) {
    const std::uint32_t index = id & 0xffffff;
    if (index < system_count && get<std::uint32_t>(system_at(index) + 8) == id) return system_at(index);
    return null_system;
}
static std::uint64_t mix(std::uint64_t h, std::uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static std::uint64_t mix_bytes(std::uint64_t h, const unsigned char* p, std::size_t n) { for (std::size_t i = 0; i < n; ++i) h = mix(h, p[i]); return h; }

// The context builder: (context out, fleet) -> out. Writes only its fields, as the engine's does; the rest of the
// caller's stack buffer keeps what it held.
static std::atomic<std::uint64_t> contexts{0};
static void* stub_context(unsigned char* out, unsigned char* f) {
    contexts.fetch_add(1, std::memory_order_relaxed);
    const std::uint32_t owner_id = get<std::uint32_t>(f + fleet_owner);
    const std::uint32_t index = owner_id & 0xffffff;
    unsigned char* owner = index < country_count && get<std::uint32_t>(country(index) + W->country_id_offset) == owner_id
                               ? country(index) : country(country_count);
    put<void*>(out, f);
    put<std::uint32_t>(out + 8, get<std::uint32_t>(f + fleet_kind));
    put<void*>(out + L->context_owner_offset, owner);
    put<const void*>(out + 0x18, system_by_id(get<std::uint32_t>(f + fleet_home)));
    put<std::uint32_t>(out + 0x20, get<std::uint32_t>(f + fleet_flags));
    out[0x24] = f[fleet_type]; out[0x25] = f[fleet_type + 1]; out[0x26] = f[fleet_type + 2];
    put<std::uint32_t>(out + 0x28, get<std::uint32_t>(f + fleet_flags) >> 8);
    return out;
}
// The context fields the search reads (never the bytes the builder leaves alone).
static std::uint64_t context_hash(std::uint64_t h, const unsigned char* c) {
    h = mix(h, get<std::uint64_t>(c)); h = mix(h, get<std::uint32_t>(c + 8)); h = mix(h, get<std::uint64_t>(c + 0x10));
    h = mix(h, get<std::uint64_t>(c + 0x18)); h = mix(h, get<std::uint32_t>(c + 0x20)); h = mix_bytes(h, c + 0x24, 3);
    return mix(h, get<std::uint32_t>(c + 0x28));
}
// ---- path_keep_days: what else the search reads ------------------------------------------------------------------
// Each country's tables: lanes (bytes), systems (two bytes each), relations (bytes), intel (bytes), remembered systems
// (entries of the layout's size). The flags object holds the flags word. A storm table with a few entries.
constexpr int lane_count = 96, storm_slots = 6;
constexpr std::size_t fleet_valid_flag = 0x28, fleet_order = 0x110;   // the validity object's answer; the order state
struct Tables { std::vector<unsigned char> lanes, relations, intel, memory; std::vector<std::uint16_t> systems; };
static Tables tables[country_count];
static unsigned char flags_objects[country_count][0x100];
static unsigned char country_registry[0x40], storm_registry[0x40];
static std::vector<unsigned char> country_entries(country_count * 16), storm_entries(storm_slots * 16);
static unsigned char storm_objects[storm_slots][0x40];
static std::atomic<std::uint64_t> live_world{0x11fe};          // the fleets the live scans see
static std::atomic<std::uint64_t> live_calls{0}, params_calls{0};
static std::uint64_t fleet_valid_of(const unsigned char* self) { return 0x7700ull | self[fleet_valid_flag - 0x18]; }
static void* fleet_valid_vtable[8] = {};
static std::uint64_t table_hash(std::uint64_t h, const unsigned char* p, std::size_t n) { return mix_bytes(mix(h, n), p, n); }
static void bind_tables(int c) {
    unsigned char* o = country(c);
    Tables& t = tables[c];
    put<void*>(o + L->nodes_data, t.lanes.data()); put<std::int32_t>(o + L->nodes_count, static_cast<std::int32_t>(t.lanes.size()));
    put<void*>(o + L->systems_data, t.systems.data()); put<std::int32_t>(o + L->systems_count, static_cast<std::int32_t>(t.systems.size()));
    put<void*>(o + L->relations_data, t.relations.data()); put<std::int32_t>(o + L->relations_count, static_cast<std::int32_t>(t.relations.size()));
    put<void*>(o + L->intel_data, t.intel.data()); put<std::int32_t>(o + L->intel_count, static_cast<std::int32_t>(t.intel.size()));
    put<void*>(o + L->memory_data, t.memory.data());
    put<std::int32_t>(o + L->memory_count, static_cast<std::int32_t>(t.memory.size() / L->memory_entry_size));
}
// The parameters: (out, fleet) -> out, as the engine's builder: the fleet, its owner, its home system, a cloak value,
// and flags that hold the owner's war bit and the fleet's order state.
static void* stub_params(unsigned char* out, unsigned char* f) {
    params_calls.fetch_add(1, std::memory_order_relaxed);
    const std::uint32_t owner_id = get<std::uint32_t>(f + fleet_owner);
    const std::uint32_t index = owner_id & 0xffffff;
    unsigned char* owner = index < country_count ? country(index) : country(country_count);
    put<void*>(out, f); put<void*>(out + 8, owner);
    put<const void*>(out + 0x10, system_by_id(get<std::uint32_t>(f + fleet_home)));
    put<std::uint32_t>(out + 0x18, 0);
    const std::uint32_t war = get<std::int32_t>(owner + W->at_war_offset) != 0;
    put<std::uint32_t>(out + 0x1c, (war << 2) | (static_cast<std::uint32_t>(f[fleet_order]) << 8));
    return out;
}
// A live routine's stand-in: its answer is the live state, mixed with its arguments. Every live RVA jumps to one naked
// thunk that records rax (the marker entry must hand it on untouched) and then runs this.
extern "C" { std::atomic<std::uint64_t> live_rax_seen{0}; }   // named by the thunk below
extern "C" std::uint64_t stand_in_live(std::uint64_t a, std::uint64_t b) {
    live_calls.fetch_add(1, std::memory_order_relaxed);
    return mix(mix(live_world.load(std::memory_order_relaxed), a), b) & 0xffff;
}
extern "C" __attribute__((naked)) void stand_in_live_thunk() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "mov qword ptr [rip + live_rax_seen], rax\n"
        "jmp stand_in_live\n"
        ".att_syntax prefix\n");
}
// Calls `target(a, b)` with rax set to a known value.
extern "C" __attribute__((naked)) std::uint64_t call_with_rax(void* target, std::uint64_t a, std::uint64_t b) {
    asm volatile(
        ".intel_syntax noprefix\n"
        "push rbx\n sub rsp, 0x20\n"
        "mov rbx, rcx\n mov rcx, rdx\n mov rdx, r8\n"
        "movabs rax, 0x5a5aa5a5c3c33c3c\n"
        "call rbx\n"
        "add rsp, 0x20\n pop rbx\n ret\n"
        ".att_syntax prefix\n");
}
using Live = std::uint64_t (*)(const void*, const void*);
// Everything the lasting key covers, read the way the engine's search reads it, then (one search in three) live state.
static std::uint64_t keep_inputs(std::uint64_t h, const unsigned char* ctx, const unsigned char* start) {
    const auto* owner = get<const unsigned char*>(ctx + L->context_owner_offset);
    if (owner == country(country_count)) return h;
    auto* fleet_object = get<unsigned char*>(ctx);
    if (fleet_valid_of(fleet_object + 0x18) & 0xff) {
        alignas(16) unsigned char p[0x40] = {};
        reinterpret_cast<void* (*)(void*, void*)>(image + L->params.rva)(p, fleet_object);
        h = mix_bytes(h, p, L->params_size);
    }
    const int c = static_cast<int>((owner - country(0)) / country_size);
    const Tables& t = tables[c];
    h = table_hash(h, t.lanes.data(), t.lanes.size());
    h = table_hash(h, reinterpret_cast<const unsigned char*>(t.systems.data()), t.systems.size() * 2);
    h = table_hash(h, t.intel.data(), t.intel.size());
    h = table_hash(h, t.memory.data(), t.memory.size());
    for (int k = 0; k < country_count; ++k) h = table_hash(h, tables[k].relations.data(), tables[k].relations.size());
    for (int s = 0; s < storm_slots; ++s) h = mix(h, get<std::uint64_t>(storm_entries.data() + s * 16 + 8));
    h = mix(h, get<std::int32_t>(owner + W->at_war_offset) != 0);
    h = mix(h, get<std::uint64_t>(get<const unsigned char*>(owner + L->flags_object) + L->flags_offset));
    h = mix(h, image[L->intel_global_rva]);
    h = mix(h, get<std::uint32_t>(image + L->system_rule_rva));
    if (h % 3 == 0) {
        const std::size_t which = (h >> 8) % L->live_count;
        h = mix(h, reinterpret_cast<Live>(image + L->live[which].rva)(start, owner));
    }
    return h;
}

// The search: (context, query {start system, goal system, country id, mode}, list) -> found. A node is 0x20 bytes:
// system id, type, next at +0x10; the request frees them with the engine's sized free.
static std::uint64_t stub_search(const unsigned char* ctx, const unsigned char* query, unsigned char* list) {
    searches.fetch_add(1, std::memory_order_relaxed);
    const auto* start = get<const unsigned char*>(query);
    const auto* goal = get<const unsigned char*>(query + 8);
    std::uint64_t h = keep_inputs(context_hash(world.load(std::memory_order_relaxed), ctx), ctx, start);
    h = mix(h, get<std::uint32_t>(start + 8)); h = mix(h, get<std::uint32_t>(goal + 8));
    h = mix(h, get<std::uint32_t>(query + 0x10)); h = mix(h, get<std::uint32_t>(query + 0x14));
    int length = static_cast<int>(h % 9);   // 0: no path
    if (static_cast<int>(get<std::uint32_t>(start + 8) & 0xffffff) == oversize_from.load()) length = static_cast<int>(L->max_waypoints) + 20;
    unsigned char* head = nullptr;
    for (int k = length - 1; k >= 0; --k) {
        auto* node = static_cast<unsigned char*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 0x20));
        const std::uint64_t g = mix(h, static_cast<std::uint64_t>(k));
        const std::uint32_t id = k == length - 1 ? get<std::uint32_t>(goal + 8) : 0x5000000u + static_cast<std::uint32_t>(g % system_count);
        put<std::uint32_t>(node, (g >> 20) % 23 == 0 ? 0x5000000u + system_count + 3 : id);  // now and then a stale id
        put<std::uint32_t>(node + 4, length > static_cast<int>(L->max_waypoints) ? 0u : static_cast<std::uint32_t>((g >> 8) % 3));
        put<unsigned char*>(node + 0x10, head);
        head = node;
    }
    put<unsigned char*>(list + 8, head);
    put<std::uint32_t>(list + 0x18, static_cast<std::uint32_t>(length));
    return 0x1100ull | (length > 0);
}
// The gateway step for a type-1 node: (current system, node system, out first, out second).
static void stub_gateway(const unsigned char* current, const unsigned char* node, const unsigned char** first, const unsigned char** second) {
    const std::uint64_t h = mix(mix(world.load(std::memory_order_relaxed), get<std::uint32_t>(current + 8)), get<std::uint32_t>(node + 8));
    *first = h % 5 == 0 ? fallback : node;   // fallback is not valid: the request stops there
    *second = current;
}
// The two position routines: (waypoint builder, out position[, flag]) -> out. A position's fields are +8 to +0x26.
static std::uint64_t builder_hash(const unsigned char* b, std::uint64_t salt) {
    std::uint64_t h = mix_bytes(salt, b + 0x10, 0x18);
    h = mix(h, get<std::uint32_t>(b + 0x28)); h = mix_bytes(h, b + 0x2c, 2);
    for (std::size_t o = 0x30; o < 0x44; o += 4) h = mix(h, get<std::uint32_t>(b + o));
    return h;
}
static void write_position(unsigned char* out, std::uint64_t h) {
    put<std::int64_t>(out + 8, static_cast<std::int64_t>(h % 100000)); put<std::int64_t>(out + 0x10, static_cast<std::int64_t>((h >> 17) % 100000));
    put<std::uint64_t>(out + 0x18, h >> 3); put<std::uint32_t>(out + 0x20, 0x5000000u + static_cast<std::uint32_t>(h % system_count));
    out[0x24] = static_cast<unsigned char>(h >> 40); out[0x25] = static_cast<unsigned char>(h >> 48);
}
static unsigned char* stub_step_a(const unsigned char* b, unsigned char* out, std::uint64_t flag) { write_position(out, builder_hash(b, 0xa + (flag & 0xff))); return out; }
static unsigned char* stub_step_b(const unsigned char* b, unsigned char* out) { write_position(out, builder_hash(b, 0xb)); return out; }
static void stub_free(void* p, std::uint64_t) { if (p) HeapFree(GetProcessHeap(), 0, p); }
static void* stub_alloc(std::uint64_t bytes) { return HeapAlloc(GetProcessHeap(), 0, bytes ? bytes : 1); }
// The element move (first rdx, last r8, destination r9) -> the destination's end. The append keeps r11 (its new buffer)
// across this call: the engine's own routine is built with a whole-program convention that leaves it alone. So the
// stand-in is naked and changes nothing but rax and the flags. The two ranges never overlap (old buffer to new).
extern "C" __attribute__((naked)) void stub_move() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "push rsi\n push rdi\n push rcx\n"
        "mov rsi, rdx\n mov rdi, r9\n mov rcx, r8\n sub rcx, rdx\n"
        "cld\n rep movsb\n"
        "mov rax, rdi\n"
        "pop rcx\n pop rdi\n pop rsi\n ret\n"
        ".att_syntax prefix\n");
}
static void stub_adopt(unsigned char* vector, unsigned char* data, std::uint32_t capacity) {
    stub_free(get<unsigned char*>(vector + L->vector_data_offset), 0);
    put<unsigned char*>(vector + L->vector_data_offset, data);
    put<std::uint32_t>(vector + L->vector_capacity_offset, capacity);
}
[[noreturn]] static void stub_trap() { std::fprintf(stderr, "FAIL: a routine called an engine function the test does not provide\n"); std::exit(1); }

// The epoch writers' stand-ins: they check that the naked entries passed every argument through.
static std::uint64_t writer_arguments[5];
static std::atomic<int> builder_runs{0}, owner_runs{0};
template <int Which> static std::uint64_t stand_in_writer(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e) {
    check(a == writer_arguments[0] && b == writer_arguments[1] && c == writer_arguments[2] && d == writer_arguments[3] &&
          e == writer_arguments[4], "the naked entry passes the registers and the stack argument through");
    (Which ? owner_runs : builder_runs).fetch_add(1);
    return a ^ e ^ Which;
}
using Writer = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
// path_keep_days: the rebuilders (0 lanes, 1 systems, 2 relations) rewrite their table of the country in the first
// argument with `rebuild_change` (0: the same bytes again); the storm writers and the load fixup only check and count.
static std::atomic<int> rebuild_runs[3]{}, storm_runs[3]{};
static int rebuild_change = 0;
template <int Which> static std::uint64_t stand_in_rebuild(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e) {
    check(a == writer_arguments[0] && b == writer_arguments[1] && c == writer_arguments[2] && d == writer_arguments[3] &&
          e == writer_arguments[4], "the rebuilder's naked entry passes the registers and the stack argument through");
    const int k = static_cast<int>((reinterpret_cast<unsigned char*>(a) - countries.data()) / country_size);
    check(k >= 0 && k < country_count, "a rebuilder rebuilds a country");
    Tables& t = tables[k];
    if (rebuild_change) {
        if (Which == 0) t.lanes[static_cast<std::size_t>(rebuild_change) % t.lanes.size()] ^= 1;
        if (Which == 1) t.systems[static_cast<std::size_t>(rebuild_change) % t.systems.size()] ^= 0x100;
        if (Which == 2) t.relations[static_cast<std::size_t>(rebuild_change) % t.relations.size()] ^= 2;
    }
    rebuild_runs[Which].fetch_add(1);
    return a ^ e ^ (0x10 + Which);
}
template <int Which> static std::uint64_t stand_in_storm(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e) {
    check(a == writer_arguments[0] && b == writer_arguments[1] && c == writer_arguments[2] && d == writer_arguments[3] &&
          e == writer_arguments[4], "the storm writer's naked entry passes the registers and the stack argument through");
    storm_runs[Which].fetch_add(1);
    return a ^ e ^ (0x20 + Which);
}

// A stub is a 5-byte jump at the routine's RVA to `jmp qword ptr [rip + 0]` and the function's address in a spare page
// of the fake image: the free and allocate entries sit only eight bytes apart, too close for a long form in place. The
// jump changes no register (the live entries' test checks that rax reaches the engine's routine).
constexpr std::uint64_t spare_stubs = 0x1000;
static int stubs_placed = 0;
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= other_call, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0xff; s[1] = 0x25; std::memset(s + 2, 0, 4); std::memcpy(s + 6, &function, 8);
    unsigned char* p = image + rva;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    p[0] = 0xe9; std::memcpy(p + 1, &rel, 4);
}
// A call to the request at `site` with a frame that passes the caller's fifth and sixth arguments on: sub rsp,0x38;
// copy [rsp+0x60] and [rsp+0x68] to [rsp+0x20] and [rsp+0x28]; call; add rsp,0x38; ret. Returns the entry.
using Request = void (*)(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode);
static Request place_call(std::uint64_t site) {
    unsigned char* p = image + site;
    const unsigned char pre[24] = {0x48, 0x83, 0xec, 0x38, 0x48, 0x8b, 0x44, 0x24, 0x60, 0x48, 0x89, 0x44, 0x24, 0x20,
                                   0x48, 0x8b, 0x44, 0x24, 0x68, 0x48, 0x89, 0x44, 0x24, 0x28};
    const unsigned char post[5] = {0x48, 0x83, 0xc4, 0x38, 0xc3};
    std::memcpy(p - 24, pre, 24);
    p[0] = 0xe8;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(L->request.rva) - static_cast<std::int64_t>(site + 5));
    std::memcpy(p + 1, &rel, 4);
    std::memcpy(p + 5, post, 5);
    return reinterpret_cast<Request>(p - 24);
}

static std::mt19937_64 rng(0xb29);
static int rnd(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

static void set_day(std::int32_t day) { put<std::int32_t>(game_state + W->date_offset, W->date_epoch + day * W->hours_per_day); }
static void build_world() {
    put<void*>(registry + W->registry_entries_offset, entries.data());
    put<std::uint32_t>(registry + W->registry_count_offset, system_count);
    for (int s = 0; s < system_count; ++s) {
        put<void*>(system_at(s), object_vtable);
        put<std::uint32_t>(system_at(s) + 8, 0x5000000u + s);
        system_at(s)[0x10] = 1;
        put<void*>(entries.data() + s * 16 + 8, system_at(s));
    }
    put<void*>(null_system, object_vtable); put<std::uint32_t>(null_system + 8, 0xffffffffu);
    put<void*>(fallback, object_vtable); put<std::uint32_t>(fallback + 8, 0x7777777u);
    for (int c = 0; c <= country_count; ++c) {
        put<std::uint32_t>(country(c) + W->country_id_offset, c < country_count ? 0x3000000u + c : 0xffffffffu);
        put<std::int32_t>(country(c) + W->human_players_offset, c == 0);  // country 0 is the player's
    }
    // path_keep_days: the tables, the flags, the country registry, the storm table and the two globals. Country 5's
    // flags switch the intel rules (its paths keep the day).
    fleet_valid_vtable[L->fleet_valid_slot / 8] = reinterpret_cast<void*>(&fleet_valid_of);
    put<void*>(country_registry + W->registry_entries_offset, country_entries.data());
    put<std::uint32_t>(country_registry + W->registry_count_offset, country_count);
    for (int c = 0; c < country_count; ++c) {
        Tables& t = tables[c];
        t.lanes.assign(lane_count, 0); t.systems.assign(system_count, 0); t.relations.assign(country_count, 0);
        t.intel.assign(system_count, 0); t.memory.assign(3 * L->memory_entry_size, 0);
        for (int k = 0; k < lane_count; ++k) t.lanes[k] = static_cast<unsigned char>((k * 7 + c) % 3 == 0);
        for (int k = 0; k < system_count; ++k) { t.systems[k] = static_cast<std::uint16_t>((k + c) % 5); t.intel[k] = static_cast<unsigned char>((k * c) % 4); }
        for (int k = 0; k < country_count; ++k) t.relations[k] = static_cast<unsigned char>((k + 2 * c) % 3);
        for (std::size_t k = 0; k < t.memory.size(); ++k) t.memory[k] = static_cast<unsigned char>(k * 13 + c);
        bind_tables(c);
        put<void*>(country(c) + L->flags_object, flags_objects[c]);
        put<std::uint64_t>(flags_objects[c] + L->flags_offset, c == 5 ? (1ull << L->intel_override_bit) | 0x40 : 0x40ull << c);
        put<void*>(country_entries.data() + c * 16 + W->registry_entry_object_offset, country(c));
    }
    put<void*>(storm_registry + W->registry_entries_offset, storm_entries.data());
    put<std::uint32_t>(storm_registry + W->registry_count_offset, storm_slots);
    for (int s = 0; s < storm_slots; ++s) put<void*>(storm_entries.data() + s * 16 + 8, s % 2 ? storm_objects[s] : nullptr);
    put<void*>(image + W->country_registry_global_rva, country_registry);
    put<void*>(image + L->storm_table_rva, storm_registry);
    image[L->intel_global_rva] = 0;
    put<std::uint32_t>(image + L->system_rule_rva, 1);
    for (int f = 0; f < fleet_count; ++f) {
        unsigned char* p = fleet(f);
        put<void*>(p + 0x18, fleet_valid_vtable);
        p[fleet_valid_flag] = static_cast<unsigned char>(f % 9 != 0);
        p[fleet_order] = static_cast<unsigned char>(f % 4);
        put<std::uint32_t>(p + L->fleet_id_offset, 0x9000000u + f);
        put<std::uint32_t>(p + fleet_owner, 0x3000000u + (f % country_count));
        put<std::uint32_t>(p + fleet_kind, 3 + f % 3);
        put<std::uint32_t>(p + fleet_flags, static_cast<std::uint32_t>(f * 0x10101));
        put<std::uint32_t>(p + fleet_type, static_cast<std::uint32_t>(f % 7));
        put<std::uint32_t>(p + fleet_home, 0x5000000u + (f % system_count));
    }
    put<void*>(image + rva_systems, registry);
    put<void*>(image + rva_null_system, null_system);
    put<void*>(image + rva_null_country, country(country_count));
    put<void*>(image + rva_fallback, fallback);
    put<float>(image + rva_growth, 1.5f);
    put<void*>(image + W->game_state_global_rva, game_state);
    set_day(1000);
}

// ---- queries and paths --------------------------------------------------------------------------------------------
struct Position { alignas(16) unsigned char bytes[position_size]; };
struct Query { Position from, to; const unsigned char* via; int fleet; std::int32_t mode; };
static Position position(int system, std::uint64_t salt) {
    Position p{};
    put<const void*>(p.bytes, image + rva_position_vtable);
    put<std::int64_t>(p.bytes + 8, static_cast<std::int64_t>(salt % 5000)); put<std::int64_t>(p.bytes + 0x10, static_cast<std::int64_t>(salt / 5000 % 5000));
    put<std::uint64_t>(p.bytes + 0x18, salt * 7);
    put<std::uint32_t>(p.bytes + 0x20, system < 0 ? 0x5000000u + system_count + 9 : 0x5000000u + system);  // < 0: a stale id
    p.bytes[0x24] = static_cast<unsigned char>(salt); p.bytes[0x25] = static_cast<unsigned char>(salt >> 8);
    return p;
}
static Query random_query(int fleet_index = -1) {
    Query q;
    const int a = rnd(0, 15) == 0 ? -1 : rnd(0, system_count - 1), b = rnd(0, 9) == 0 ? a : rnd(0, system_count - 1);
    q.from = position(a, static_cast<std::uint64_t>(rnd(0, 1 << 20)));
    q.to = position(b, static_cast<std::uint64_t>(rnd(0, 3)));
    q.via = rnd(0, 3) == 0 ? system_at(rnd(0, system_count - 1)) : null_system;
    q.fleet = fleet_index >= 0 ? fleet_index : rnd(0, fleet_count - 1);
    q.mode = 2 + rnd(0, 1);
    return q;
}
// A caller's path object: vtable, the waypoint vector {vtable, buffer, capacity, count}, the allocator tag.
struct Out {
    alignas(16) unsigned char bytes[out_size];
    Out() { std::memset(bytes, 0, sizeof bytes); put<const void*>(bytes, image + P(0x25bc838)); put<const void*>(bytes + 8, image + P(0x251ebb0)); put<std::uint32_t>(bytes + 0x20, 0x29c55c0); }
    ~Out() { stub_free(get<void*>(bytes + L->vector_offset + L->vector_data_offset), 0); }
    Out(const Out&) = delete;
    std::int32_t count() const { return get<std::int32_t>(bytes + L->out_count_offset); }
    const unsigned char* waypoint(int i) const { return get<const unsigned char*>(bytes + L->vector_offset + L->vector_data_offset) + i * L->waypoint_size; }
};
// Two paths are equal when their counts are and every waypoint's fields are (the append does not copy bytes +0x26 and
// +0x27, which keep whatever the buffer held).
static bool same(const Out& a, const Out& b) {
    if (a.count() != b.count()) return false;
    for (int i = 0; i < a.count(); ++i)
        if (std::memcmp(a.waypoint(i), b.waypoint(i), 0x26) || std::memcmp(a.waypoint(i) + 0x28, b.waypoint(i) + 0x28, L->waypoint_size - 0x28))
            return false;
    return get<std::uint32_t>(a.bytes + 0x20) == get<std::uint32_t>(b.bytes + 0x20);
}

static Request fleet_calls[64], eta_call = nullptr, reference = nullptr;
static std::size_t fleet_call_count = 0;
static void ask(Request at, Out& out, const Query& q) { at(out.bytes, q.from.bytes, q.to.bytes, q.via, fleet(q.fleet), q.mode); }
static bool engine_agrees(Request at, const Query& q, bool reuse_out = false) {
    Out mine, truth;
    if (reuse_out) { Query other = random_query(); ask(reference, mine, other); }  // a used path object: the count is reset
    ask(at, mine, q);
    ask(reference, truth, q);
    return same(mine, truth);
}

static std::uint64_t test_now = 1000;
static std::uint64_t test_clock() { return test_now; }

static void move_world() { world.fetch_add(0x1234567, std::memory_order_relaxed); }
static Writer builder = nullptr, owner_changed = nullptr;
static void call_writer(Writer w, int which) {
    for (auto& v : writer_arguments) v = (static_cast<std::uint64_t>(rnd(1, 1 << 30)) << 20) | rnd(0, 1 << 20);
    const std::uint64_t before = smt::path_epoch();
    check(w(writer_arguments[0], writer_arguments[1], writer_arguments[2], writer_arguments[3], writer_arguments[4]) ==
              (writer_arguments[0] ^ writer_arguments[4] ^ static_cast<std::uint64_t>(which)), "the writer's result comes back");
    check(smt::path_epoch() == before + 1, "each entry of an epoch writer moves the epoch once");
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: path_cache_test.exe <build-id> <path_cache.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::path_day_cache) && (build->features & smt::cursor_eta_throttle), "the build offers both path features");
    L = &build->path_cache;
    W = &build->weekly_ai;
    image_size = build->image_size;
    check(L->site_count == 11 && L->eta_site_count == 1 && L->site_count <= 64, "eleven fleet sites and one ETA site");

    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private path cache fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTPTH01", 8) && std::fread(&routine_count, 4, 1, input) == 1, "fixture header");
    struct Code { std::uint64_t rva; std::vector<unsigned char> bytes; std::set<std::uint64_t> calls, globals; };
    std::vector<Code> code(routine_count);
    for (auto& c : code) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && size, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size && std::fread(&count, 4, 1, input) == 1, "routine bytes");
        for (std::uint32_t e = 0; e < count; ++e) {
            std::uint32_t kind, offset, disp; std::uint64_t target;
            check(std::fread(&kind, 4, 1, input) == 1 && std::fread(&offset, 4, 1, input) == 1 &&
                  std::fread(&disp, 4, 1, input) == 1 && std::fread(&target, 8, 1, input) == 1, "external");
            (kind <= 1 ? c.calls : c.globals).insert(target);
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[5] = {&L->request, &L->context, &L->insert, &L->builder, &L->owner_changed};
    for (int i = 0; i < 5; ++i) check(code[i].rva == named[i]->rva && code[i].bytes.size() == named[i]->size, "fixture routines are the build's routines");
    check(routine_count > 6 && code[5].rva == rva_same_system && code[5].calls == std::set<std::uint64_t>{L->insert.rva},
          "the sixth routine is the request's same-system path, which calls the append");
    check(code[0].calls == std::set<std::uint64_t>{L->context.rva, rva_search, rva_gateway, rva_step_a, rva_step_b, L->insert.rva, rva_same_system, rva_free},
          "the request's callees: context, search, gateway step, the two position routines, the append, the same-system path, free");
    check(code[0].globals == std::set<std::uint64_t>{rva_systems, rva_null_system, rva_null_country, rva_fallback, rva_list_vtable,
                                                     rva_builder_vtable, rva_position_vtable},
          "the request's globals: the system registry, the null objects and three vtables");
    check(code[2].calls == std::set<std::uint64_t>{rva_alloc, rva_move, rva_adopt, rva_rotate} &&
          code[2].globals == std::set<std::uint64_t>{rva_position_vtable, rva_growth}, "the append's callees and globals");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    for (auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(!smt::path_cache_routines_match(image, *L), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::path_cache_routines_match(image, *L), "every routine and site matches");
    check(smt::path_keep_routines_match(image, *L), "every path_keep_days routine matches");
    check(L->live_count >= 6 && L->live_count <= smt::PathCacheLayout::max_live, "the build names its live routines");
    const auto both_match = [&] { return smt::path_cache_routines_match(image, *L) && smt::path_keep_routines_match(image, *L); };
    int refusals = 0;
    // Every routine the layout names and every site's routine (the same-system routine is the request's own callee and
    // is not named: the hook never calls it), path_keep_days' routines included.
    for (std::size_t i = 0; i < code.size(); ++i) {
        if (i == 5) continue;
        unsigned char* at = image + code[i].rva + code[i].bytes.size() / 2;
        *at ^= 1;
        check(!both_match(), "a modified routine or site routine is refused");
        *at ^= 1; ++refusals;
    }
    {
        const auto refused = [&](smt::PathCacheLayout bad, const char* what) { check(!smt::path_keep_routines_match(image, bad), what); ++refusals; };
        smt::PathCacheLayout bad = *L; bad.params_size = 0x48; refused(bad, "parameters larger than the key's buffer are refused");
        bad = *L; bad.live_count = 0; refused(bad, "no live routine is refused");
        bad = *L; bad.live_count = smt::PathCacheLayout::max_live + 1; refused(bad, "more live routines than entries are refused");
        bad = *L; bad.intel_override_bit = 64; refused(bad, "an override bit outside the flags word is refused");
        bad = *L; bad.storm_table_rva = 0; refused(bad, "no storm table is refused");
        bad = *L; bad.fleet_valid_slot = 0x21; refused(bad, "an unaligned validity slot is refused");
        bad = *L; bad.memory_entry_size = 0; refused(bad, "remembered systems without an entry size are refused");
    }
    // route_line_throttle: the two route sites, each a fleet site and a call to the request.
    check(L->route_site_count == 2 && smt::path_route_sites_match(image, *L), "the build names its two route sites");
    {
        smt::PathCacheLayout bad = *L; bad.route_site_count = 1;
        check(!smt::path_route_sites_match(image, bad), "one route site is refused"); ++refusals;
        smt::GuiCallSite moved[2] = {L->route_sites[0], L->route_sites[1]};
        moved[1] = L->eta_sites[0]; bad = *L; bad.route_sites = moved;
        check(!smt::path_route_sites_match(image, bad), "a route site that is no fleet site is refused"); ++refusals;
    }
    {
        const auto refused = [&](smt::PathCacheLayout bad, const char* what) { check(!smt::path_cache_routines_match(image, bad), what); ++refusals; };
        smt::PathCacheLayout bad = *L; bad.position_size = 0x21; refused(bad, "a position larger than the key's buffer is refused");
        bad = *L; bad.context_size = 0x41; refused(bad, "a context larger than the key's buffer is refused");
        bad = *L; bad.context_owner_offset = bad.context_size; refused(bad, "an owner outside the context is refused");
        bad = *L; bad.vector_count_offset += 4; refused(bad, "a vector count that is not the out count is refused");
        bad = *L; bad.eta_site_count = 0; refused(bad, "no ETA site is refused");
        bad = *L; bad.max_waypoints = 0; refused(bad, "no waypoint room is refused");
        bad = *L; bad.waypoint_size = 0x48; refused(bad, "a waypoint larger than the buffer is refused");
        smt::GuiCallSite moved[64];
        std::memcpy(moved, L->sites, L->site_count * sizeof *moved);
        moved[3].site += 1; bad = *L; bad.sites = moved; refused(bad, "a fleet site that is no call to the request is refused");
    }

    // Stubs, the calls at every site, the reference call and the writers' stand-ins.
    place_stub(L->context.rva, reinterpret_cast<const void*>(&stub_context));
    place_stub(rva_search, reinterpret_cast<const void*>(&stub_search));
    place_stub(rva_gateway, reinterpret_cast<const void*>(&stub_gateway));
    place_stub(rva_step_a, reinterpret_cast<const void*>(&stub_step_a));
    place_stub(rva_step_b, reinterpret_cast<const void*>(&stub_step_b));
    place_stub(rva_free, reinterpret_cast<const void*>(&stub_free));
    place_stub(rva_alloc, reinterpret_cast<const void*>(&stub_alloc));
    place_stub(rva_move, reinterpret_cast<const void*>(&stub_move));
    place_stub(rva_adopt, reinterpret_cast<const void*>(&stub_adopt));
    place_stub(rva_rotate, reinterpret_cast<const void*>(&stub_trap));
    for (std::size_t i = 0; i < L->site_count; ++i) fleet_calls[fleet_call_count++] = place_call(L->sites[i].site);
    eta_call = place_call(L->eta_sites[0].site);
    reference = place_call(other_call + 24);
    place_stub(L->builder.rva, reinterpret_cast<const void*>(&stand_in_writer<0>));
    place_stub(L->owner_changed.rva, reinterpret_cast<const void*>(&stand_in_writer<1>));
    builder = reinterpret_cast<Writer>(image + L->builder.rva);
    owner_changed = reinterpret_cast<Writer>(image + L->owner_changed.rva);
    place_stub(L->params.rva, reinterpret_cast<const void*>(&stub_params));
    place_stub(L->rebuild_nodes.rva, reinterpret_cast<const void*>(&stand_in_rebuild<0>));
    place_stub(L->rebuild_systems.rva, reinterpret_cast<const void*>(&stand_in_rebuild<1>));
    place_stub(L->rebuild_relations.rva, reinterpret_cast<const void*>(&stand_in_rebuild<2>));
    place_stub(L->storm_add.rva, reinterpret_cast<const void*>(&stand_in_storm<0>));
    place_stub(L->storm_remove.rva, reinterpret_cast<const void*>(&stand_in_storm<1>));
    place_stub(L->load_fixup.rva, reinterpret_cast<const void*>(&stand_in_storm<2>));
    for (std::size_t i = 0; i < L->live_count; ++i) place_stub(L->live[i].rva, reinterpret_cast<const void*>(&stand_in_live_thunk));
    const smt::Routine* rebuilder_routines[3] = {&L->rebuild_nodes, &L->rebuild_systems, &L->rebuild_relations};
    const smt::Routine* storm_routines[3] = {&L->storm_add, &L->storm_remove, &L->load_fixup};
    Writer rebuilders[3], storm_writers[3];
    for (int i = 0; i < 3; ++i) {
        rebuilders[i] = reinterpret_cast<Writer>(image + rebuilder_routines[i]->rva);
        storm_writers[i] = reinterpret_cast<Writer>(image + storm_routines[i]->rva);
    }
    FlushInstructionCache(GetCurrentProcess(), image, image_size);
    build_world();

    // Unhooked: every site gives the engine's answer, and the paths vary (empty, short, long, cut at a gateway).
    std::set<int> lengths;
    for (int k = 0; k < 2000; ++k) {
        Query q = random_query();
        Out a, b;
        ask(fleet_calls[k % fleet_call_count], a, q);
        ask(reference, b, q);
        check(same(a, b), "unhooked, every site and the reference agree");
        lengths.insert(a.count());
    }
    check(lengths.count(0) && lengths.count(1) && lengths.size() >= 6, "the world gives empty, one-waypoint, short and long paths");

    smt::reset_gui_thread();
    smt::configure_path_cache(image, *W, *L, true, true, &test_clock);
    check(MH_Initialize() == MH_OK, "MinHook");
    check(MH_CreateHook(image + L->request.rva, reinterpret_cast<void*>(&smt::path_request_entry),
                        reinterpret_cast<void**>(&smt::original_path_request)) == MH_OK &&
          MH_CreateHook(image + L->builder.rva, reinterpret_cast<void*>(&smt_path_builder_entry), &smt_path_original_builder) == MH_OK &&
          MH_CreateHook(image + L->owner_changed.rva, reinterpret_cast<void*>(&smt_path_owner_changed_entry), &smt_path_original_owner_changed) == MH_OK,
          "install the production hooks");
    for (int i = 0; i < 3; ++i)
        check(MH_CreateHook(image + rebuilder_routines[i]->rva, reinterpret_cast<void*>(smt_path_rebuild_entries[i]), &smt_path_original_rebuild[i]) == MH_OK &&
              MH_CreateHook(image + storm_routines[i]->rva, reinterpret_cast<void*>(smt_path_storm_entries[i]), &smt_path_original_storm[i]) == MH_OK,
              "install the rebuilders' and storm writers' entries");
    for (std::size_t i = 0; i < L->live_count; ++i)
        check(MH_CreateHook(image + L->live[i].rva, reinterpret_cast<void*>(smt_path_live_entries[i]), &smt_path_original_live[i]) == MH_OK,
              "install the live routines' entries");
    check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "enable the hooks");
    // The main thread is the GUI thread: it asks first from the ETA site.
    { Out o; Query q = random_query(1); ask(eta_call, o, q); }

    // ---- day cache, differential, on worker threads -----------------------------------------------------------------
    // A pool of queries that repeat (as the AI asks the same routes many times a day), asked from every fleet site.
    std::vector<Query> pool;
    for (int k = 0; k < 48; ++k) pool.push_back(random_query());
    std::atomic<std::uint64_t> totals[5]{};
    std::atomic<int> failures{0};
    for (int round = 0; round < 24; ++round) {
        // Between rounds the world changes, and one of the three things that make it visible moves.
        if (round) {
            move_world();
            switch (round % 3) {
            case 0: call_writer(builder, 0); break;
            case 1: call_writer(owner_changed, 1); break;
            default: set_day(1000 + round); break;
            }
        }
        std::vector<std::thread> pool_threads;
        for (int t = 0; t < workers; ++t)
            pool_threads.emplace_back([&, t, round] {
                std::mt19937_64 local(static_cast<std::uint64_t>(round * 31 + t));
                for (int k = 0; k < 600; ++k) {
                    const Query& q = pool[local() % pool.size()];
                    Out mine, truth;
                    ask(fleet_calls[local() % fleet_call_count], mine, q);
                    ask(reference, truth, q);
                    if (!same(mine, truth)) failures.fetch_add(1);
                }
                const smt::PathCounts c = smt::path_cache_thread_counts();
                totals[0] += c.hits; totals[1] += c.misses; totals[2] += c.human; totals[3] += c.oversize; totals[4] += c.passed;
            });
        for (auto& th : pool_threads) th.join();
        if (failures.load()) { std::fprintf(stderr, "FAIL: round %d: %d paths differ from the engine\n", round, failures.load()); std::fflush(stderr); std::_Exit(1); }
    }
    const std::uint64_t hits = totals[0], misses = totals[1], human = totals[2];
    // The reference calls pass too: half of all calls.
    check(hits + misses + human + totals[3] + totals[4] == 24ull * workers * 600 * 2, "every request is counted once");
    check(human > 0 && totals[3] == 0, "a human's fleets reach the engine; no route here is too long to keep");
    check(hits > 2 * misses, "repeated routes are served from the cache");
    check(totals[4] == 24ull * workers * 600, "only the reference calls pass the day cache");

    // ---- witnesses: the cache is used, and each epoch source is what keeps it right --------------------------------
    smt::path_cache_thread_counts();
    std::vector<Query> warm;
    for (int k = 0; k < 120; ++k) { Query q = (random_query()); if (k % country_count == 0) q.fleet = 1 + k % (fleet_count - 1); warm.push_back(q); }
    const auto stale_count = [&](Request at) {
        int stale = 0;
        for (const Query& q : warm) { Out mine, truth; ask(at, mine, q); ask(reference, truth, q); stale += !same(mine, truth); }
        return stale;
    };
    const auto human_query = [&](const Query& q) { return q.fleet % country_count == 0; };
    const char* sources[3] = {"the table builder", "the owner-change handler", "the next day"};
    for (int source = 0; source < 3; ++source) {
        for (const Query& q : warm) { Out o; ask(fleet_calls[0], o, q); }
        move_world();
        const int stale = stale_count(fleet_calls[0]);
        check(stale > 0, "inside one day and epoch a changed world is not seen (the cache is used)");
        for (const Query& q : warm) if (human_query(q)) check(engine_agrees(fleet_calls[0], q), "a human's fleet is exact at once");
        if (source == 0) call_writer(builder, 0);
        else if (source == 1) call_writer(owner_changed, 1);
        else set_day(2000 + source);
        check(stale_count(fleet_calls[0]) == 0, source == 0 ? "after a hyperlane rebuild every path is the engine's"
                                               : source == 1 ? "after an owner change every path is the engine's" : "the next day every path is the engine's");
        std::printf("epoch witness (%s): %d of %zu paths stale before it, none after\n", sources[source], stale, warm.size());
    }
    check(builder_runs.load() > 0 && owner_runs.load() > 0, "the writers' own routines ran behind the entries");

    // ---- every key field: two requests that differ only there and share a slot keep their own paths -----------------
    {
        int cases = 0;
        const auto variant = [&](Query q, int field, int k) {
            switch (field) {
            case 0: put<std::int64_t>(q.from.bytes + 8, get<std::int64_t>(q.from.bytes + 8) + 1 + k); break;          // start position
            case 1: q.from.bytes[0x25] ^= static_cast<unsigned char>(1 + k); break;                                    // start, last byte
            case 2: put<std::uint64_t>(q.to.bytes + 0x18, get<std::uint64_t>(q.to.bytes + 0x18) + 1 + k); break;       // goal position
            case 3: q.via = system_at((k + 1) % system_count); break;                                                  // fourth argument
            case 4: q.mode = q.mode == 2 ? 3 : 2; break;                                                              // mode
            default: break;
            }
            return q;
        };
        for (int field = 0; field < 5; ++field) {
            bool found = false;
            for (int attempt = 0; attempt < 4000 && !found; ++attempt) {
                Query a = (random_query()); a.fleet = 1 + rnd(0, 4);
                if (a.fleet % country_count == 0) a.fleet = 1;
                Query b = variant(a, field, attempt);
                std::size_t sa = 0, sb = 0;
                check(smt::path_cache_slot(a.from.bytes, a.to.bytes, a.via, fleet(a.fleet), a.mode, &sa) &&
                      smt::path_cache_slot(b.from.bytes, b.to.bytes, b.via, fleet(b.fleet), b.mode, &sb), "an AI fleet's request has a slot");
                if (sa != sb) continue;
                Out ta, tb; ask(reference, ta, a); ask(reference, tb, b);
                if (same(ta, tb)) continue;
                found = true;
                Out ma, mb; ask(fleet_calls[1], ma, a); ask(fleet_calls[2], mb, b);
                check(same(ma, ta) && same(mb, tb), "two requests in one slot keep their own paths");
                Out again; ask(fleet_calls[3], again, a);
                check(same(again, ta), "the first request after the second is the engine's again");
                ++cases;
            }
            if (!found) std::fprintf(stderr, "key field %d: ", field);
            check(found, "two requests that differ in one key field and share a slot exist");
        }
        // The fleet's id alone, and the context alone (the fleet's flags), and the fourth argument's validity alone.
        for (int f = 1; f < fleet_count && cases < 6; ++f) {
            if (f % country_count == 0) continue;
            Query q = (random_query(f));
            Out t1; ask(reference, t1, q);
            Out m1; ask(fleet_calls[4], m1, q);
            const std::uint32_t id = get<std::uint32_t>(fleet(f) + L->fleet_id_offset);
            put<std::uint32_t>(fleet(f) + L->fleet_id_offset, id + 0x100);
            Out t2, m2; ask(reference, t2, q); ask(fleet_calls[4], m2, q);
            put<std::uint32_t>(fleet(f) + L->fleet_id_offset, id);
            if (same(t1, t2)) continue;
            check(same(m2, t2), "another fleet id at the same address is its own key");
            ++cases;
        }
        for (int f = 1; f < fleet_count && cases < 7; ++f) {
            if (f % country_count == 0) continue;
            Query q = (random_query(f));
            Out t1, m1; ask(reference, t1, q); ask(fleet_calls[5], m1, q);
            const std::uint32_t flags = get<std::uint32_t>(fleet(f) + fleet_flags);
            put<std::uint32_t>(fleet(f) + fleet_flags, flags ^ 0x2000);
            Out t2, m2; ask(reference, t2, q); ask(fleet_calls[5], m2, q);
            put<std::uint32_t>(fleet(f) + fleet_flags, flags);
            if (same(t1, t2)) continue;
            check(same(m2, t2), "a fleet whose context changed is its own key");
            ++cases;
        }
        for (int s = 0; s < system_count && cases < 8; ++s) {
            Query q = (random_query(1)); q.via = system_at(s);
            Out t1, m1; ask(reference, t1, q); ask(fleet_calls[6], m1, q);
            system_at(s)[0x10] = 0;
            Out t2, m2; ask(reference, t2, q); ask(fleet_calls[6], m2, q);
            system_at(s)[0x10] = 1;
            if (same(t1, t2)) continue;
            check(same(m2, t2), "the fourth argument's validity is part of the key");
            ++cases;
        }
        check(cases == 8, "all eight key cases were reached");
        std::printf("key fields: %d cases, each kept apart from its neighbour\n", cases);
    }

    // ---- a used path object, a path too long to keep -----------------------------------------------------------------
    for (int k = 0; k < 400; ++k) check(engine_agrees(fleet_calls[k % fleet_call_count], pool[k % pool.size()], true), "a used path object gets the engine's path");
    {
        smt::path_cache_thread_counts();
        Query q = random_query(1);
        q.from = position(3, 77);
        q.to = position(9, 1);
        oversize_from = 3;
        check(engine_agrees(fleet_calls[7], q) && engine_agrees(fleet_calls[7], q), "a long path is the engine's");
        const smt::PathCounts c = smt::path_cache_thread_counts();
        check(c.oversize == 2 && c.hits == 0, "a path longer than max_waypoints is computed every time, never kept");
        { Out o; ask(reference, o, q); check(o.count() > static_cast<int>(L->max_waypoints), "the long path is longer than max_waypoints"); }
        oversize_from = -1;
    }

    // ---- the ETA throttle -------------------------------------------------------------------------------------------
    {
        const std::uint64_t kept0 = smt::eta_paths_kept(), computed0 = smt::eta_paths_computed();
        // The player's fleet (the ETA is for the selection), on a route whose path changes with the world.
        Query q;
        for (int tries = 0;; ++tries) {
            check(tries < 1000, "a route whose path depends on the world");
            q = random_query(0);
            const std::uint64_t w = world.load();
            Out a, b; ask(reference, a, q);
            world = w + 0x1234567; ask(reference, b, q); world = w;
            if (!same(a, b)) break;
        }
        test_now = 50000;
        Out first; ask(eta_call, first, q);
        Out truth; ask(reference, truth, q);
        check(same(first, truth) && smt::eta_paths_computed() == computed0 + 1, "the first ETA path is computed");
        move_world(); call_writer(builder, 0);
        Out stale_truth; ask(reference, stale_truth, q);
        test_now += L->eta_max_age_ms - 1;
        Out kept; ask(eta_call, kept, q);
        check(same(kept, first) && smt::eta_paths_kept() == kept0 + 1, "within the age the ETA path is drawn again");
        check(!same(stale_truth, first), "the world really changed (witness)");
        Query moved = q; put<std::int64_t>(moved.from.bytes + 8, 4242);   // the fleet moved: still the kept path
        Out kept2; ask(eta_call, kept2, moved);
        check(same(kept2, first), "the fleet's own movement does not recompute inside the age");
        // The fleet sites never use the ETA's path: an AI fleet on the same route from a fleet site gets today's path.
        { Query ai = q; ai.fleet = 1; check(engine_agrees(fleet_calls[0], ai), "a fleet site right after the ETA gets the engine's path"); }
        test_now += 1;
        Out fresh; ask(eta_call, fresh, q);
        check(same(fresh, stale_truth), "at the age the ETA path is computed again");
        // Another thread at the ETA site is not the GUI: with q's path kept on the GUI thread and the world moved on,
        // it gets today's path while the GUI thread still draws the kept one.
        {
            Out today;
            for (int tries = 0;; ++tries) {
                check(tries < 100, "a world in which q's path differs from the kept one");
                move_world();
                Out t; ask(reference, t, q);
                if (!same(t, fresh)) { ask(reference, today, q); break; }
            }
            bool agrees = false;
            std::thread([&] { Out o; ask(eta_call, o, q); agrees = same(o, today); }).join();
            check(agrees, "the ETA site off the GUI thread gets the engine's path");
            Out gui; ask(eta_call, gui, q);
            check(same(gui, fresh), "the GUI thread still draws its kept path (witness)");
        }
        Query other_target = q; other_target.to = position(static_cast<int>((get<std::uint32_t>(q.to.bytes + 0x20) + 1) & 0xffffff) % system_count, 0);
        move_world(); call_writer(owner_changed, 1);
        check(engine_agrees(eta_call, other_target), "another target computes at once");
        Query other_fleet = q; other_fleet.fleet = 6;
        check(engine_agrees(eta_call, other_fleet), "another fleet computes at once");
        Query other_mode = q; other_mode.mode = q.mode == 2 ? 3 : 2;
        check(engine_agrees(eta_call, other_mode), "another mode computes at once");
        std::printf("ETA throttle: %llu paths drawn again, %llu computed\n",
                    static_cast<unsigned long long>(smt::eta_paths_kept() - kept0), static_cast<unsigned long long>(smt::eta_paths_computed() - computed0));
    }

    // ---- the route lines (route_line_throttle) --------------------------------------------------------------
    int route_cases = 0;
    {
        Request routes[2] = {nullptr, nullptr};
        for (int r = 0; r < 2; ++r)
            for (std::size_t i = 0; i < L->site_count; ++i)
                if (L->sites[i].site == L->route_sites[r].site) routes[r] = fleet_calls[i];
        check(routes[0] && routes[1], "each route site is one of the fleet sites");
        Request other_site = nullptr;
        for (std::size_t i = 0; i < L->site_count; ++i)
            if (L->sites[i].site != L->route_sites[0].site && L->sites[i].site != L->route_sites[1].site) { other_site = fleet_calls[i]; break; }
        check(smt::configure_path_cache(image, *W, *L, true, true, &test_clock, false, true), "the route throttle configures");
        // The player's fleet on a route whose path changes with the world. Each round picks its own, in the world as it
        // stands: the round before moved the world, and a route chosen before that could have no path at all now (both
        // paths empty, so equal), which made the witness below fail about 1 run in 20.
        Query q;
        const auto pick_route = [&] {
            for (int tries = 0;; ++tries) {
                check(tries < 1000, "a route whose path depends on the world");
                q = random_query(0);
                const std::uint64_t w = world.load();
                Out a, b; ask(reference, a, q);
                world = w + 0x1234567; ask(reference, b, q); world = w;
                if (!same(a, b)) return;
            }
        };
        for (int r = 0; r < 2; ++r) {
            pick_route();
            test_now = 90000 + 10000 * r;
            const std::uint64_t kept0 = smt::route_paths_kept(), computed0 = smt::route_paths_computed();
            Out first; ask(routes[r], first, q);
            check(engine_agrees(reference, q) && smt::route_paths_computed() == computed0 + 1, "the first route is computed");
            move_world(); call_writer(builder, 0);
            Out stale_truth; ask(reference, stale_truth, q);
            check(!same(stale_truth, first), "the world really changed (witness)");
            test_now += L->eta_max_age_ms - 1;
            Out kept; ask(routes[r], kept, q);
            check(same(kept, first) && smt::route_paths_kept() == kept0 + 1, "within the age the route is drawn again");
            Query moved_from = q; put<std::int64_t>(moved_from.from.bytes + 8, 777 + r);
            Out kept2; ask(routes[r], kept2, moved_from);
            check(same(kept2, first), "the fleet's own movement does not recompute inside the age");
            // Off the GUI thread a route site computes, while the GUI thread still draws its kept route.
            bool agrees = false;
            std::thread([&] { Out o; ask(routes[r], o, q); agrees = same(o, stale_truth); }).join();
            check(agrees, "a route site off the GUI thread gets the engine's path");
            // Another goal, fleet of the player's, mode or fourth argument computes at once.
            Query other_goal = q; put<std::uint64_t>(other_goal.to.bytes + 0x18, get<std::uint64_t>(q.to.bytes + 0x18) + 1);
            check(engine_agrees(routes[r], other_goal), "another goal computes at once");
            Query other_fleet = q; other_fleet.fleet = 6;
            check(engine_agrees(routes[r], other_fleet), "another of the player's fleets computes at once");
            Query other_mode = q; other_mode.mode = q.mode == 2 ? 3 : 2;
            check(engine_agrees(routes[r], other_mode), "another mode computes at once");
            Query other_via = q; other_via.via = q.via == null_system ? system_at(3) : null_system;
            check(engine_agrees(routes[r], other_via), "another fourth argument computes at once");
            test_now += 1;
            Out fresh; ask(routes[r], fresh, q);
            check(same(fresh, stale_truth), "at the age the route is computed again");
            // An AI fleet at the route site is the day cache's, not the route throttle's; another fleet site does not
            // throttle the player's fleet.
            const std::uint64_t kept1 = smt::route_paths_kept();
            Query ai = q; ai.fleet = 1;
            smt::path_cache_thread_counts();
            check(engine_agrees(routes[r], ai) && engine_agrees(routes[r], ai), "an AI fleet at a route site gets the engine's path");
            check(smt::path_cache_thread_counts().hits > 0 && smt::route_paths_kept() == kept1, "an AI fleet at a route site is served by the day cache");
            for (int k = 0; k < 3; ++k) { move_world(); check(engine_agrees(other_site, q), "the player's fleet at another fleet site is the engine's"); }
            check(smt::route_paths_kept() == kept1, "no other fleet site throttles the player's fleet");
            route_cases += 12;
        }
        // Without the bit nothing is drawn again.
        check(smt::configure_path_cache(image, *W, *L, true, true, &test_clock, false, false), "the day cache alone configures");
        for (int k = 0; k < 5; ++k) { move_world(); check(engine_agrees(routes[0], q), "route throttle off: the engine's path"); }
        check(smt::route_paths_kept() == 0, "route throttle off: nothing drawn again");
        std::printf("route lines: %d cases on both route sites; within 250 ms the kept route is drawn again, at the age and for "
                    "another goal, fleet, mode or fourth argument it is computed, and off the GUI thread or for an AI fleet the "
                    "throttle does nothing\n", route_cases);
    }

    // ---- each feature alone -----------------------------------------------------------------------------------------
    {
        smt::configure_path_cache(image, *W, *L, false, true, &test_clock);
        move_world(); call_writer(builder, 0);
        smt::path_cache_thread_counts();
        for (int k = 0; k < 200; ++k) check(engine_agrees(fleet_calls[k % fleet_call_count], pool[k % pool.size()]), "day cache off: the engine's path");
        check(smt::path_cache_thread_counts().hits == 0, "day cache off: nothing served");
        smt::configure_path_cache(image, *W, *L, true, false, &test_clock);
        const std::uint64_t kept = smt::eta_paths_kept();
        Query q = (random_query(0));
        for (int k = 0; k < 5; ++k) { move_world(); check(engine_agrees(eta_call, q), "ETA throttle off: the engine's path"); }
        check(smt::eta_paths_kept() == kept && kept == 0, "ETA throttle off: nothing drawn again");
    }

    // ==== path_keep_days ==============================================================================================
    std::uint64_t keep_hits = 0, keep_misses = 0, keep_carried = 0, keep_tainted = 0;
    int witnesses = 0;
    {
        check(smt::configure_path_cache(image, *W, *L, true, true, &test_clock, true), "path_keep_days configures");
        const auto randomize_arguments = [&] {
            for (auto& v : writer_arguments) v = (static_cast<std::uint64_t>(rnd(1, 1 << 30)) << 20) | rnd(0, 1 << 20);
        };
        const auto call_rebuild = [&](int which, int change, int country_index) {
            randomize_arguments();
            writer_arguments[0] = reinterpret_cast<std::uint64_t>(country(country_index));
            rebuild_change = change;
            const std::uint64_t epoch = smt::path_epoch(), sequence = smt::path_table_sequence();
            check(rebuilders[which](writer_arguments[0], writer_arguments[1], writer_arguments[2], writer_arguments[3], writer_arguments[4]) ==
                      (writer_arguments[0] ^ writer_arguments[4] ^ static_cast<std::uint64_t>(0x10 + which)), "the rebuilder's result comes back");
            check(smt::path_table_sequence() == sequence + 1 && smt::path_epoch() == epoch,
                  "each rebuilder entry moves the table sequence once, and not the epoch");
            rebuild_change = 0;
        };
        const auto call_storm = [&](int which) {
            randomize_arguments();
            const std::uint64_t epoch = smt::path_epoch(), sequence = smt::path_table_sequence();
            check(storm_writers[which](writer_arguments[0], writer_arguments[1], writer_arguments[2], writer_arguments[3], writer_arguments[4]) ==
                      (writer_arguments[0] ^ writer_arguments[4] ^ static_cast<std::uint64_t>(0x20 + which)), "the storm writer's result comes back");
            check(smt::path_epoch() == epoch + 1 && smt::path_table_sequence() == sequence,
                  "each storm writer and load fixup entry moves the epoch once, and not the table sequence");
        };
        const auto owner_of = [&](const Query& q) { return q.fleet % country_count; };
        std::int32_t day = 5000;

        // ---- rounds on worker threads: a new day before each, and one source changes, through its writer if it has one
        std::vector<Query> keep_pool;
        for (int k = 0; k < 48; ++k) keep_pool.push_back(random_query());
        std::atomic<std::uint64_t> totals2[7]{};
        std::atomic<int> failures2{0};
        for (int round = 0; round < 36; ++round) {
            set_day(++day);
            live_world.fetch_add(0x9e3779b9, std::memory_order_relaxed);   // the fleets moved overnight
            const int c = rnd(1, 4);
            switch (round % 13) {
            case 0: call_rebuild(rnd(0, 2), rnd(1, 1000), c); break;                          // a rebuild that changes its table
            case 1: call_rebuild(rnd(0, 2), 0, rnd(0, country_count - 1)); break;             // a rebuild that changes nothing
            case 2: move_world(); call_storm(0); break;                                       // a storm added to a system
            case 3: move_world(); call_storm(1); break;                                       // a storm removed
            case 4: move_world(); call_storm(2); break;                                       // a game loaded
            case 5: tables[c].intel[static_cast<std::size_t>(rnd(0, system_count - 1))] ^= 1; break;
            case 6: tables[c].memory[static_cast<std::size_t>(rnd(0, static_cast<int>(tables[c].memory.size()) - 1))] ^= 4; break;
            case 7: put<void*>(storm_entries.data() + rnd(0, storm_slots - 1) * 16 + 8, storm_objects[rnd(0, storm_slots - 1)]); break;
            case 8: put<std::int32_t>(country(c) + W->at_war_offset, !get<std::int32_t>(country(c) + W->at_war_offset)); break;
            case 9: put<std::uint64_t>(flags_objects[c] + L->flags_offset, get<std::uint64_t>(flags_objects[c] + L->flags_offset) ^ 0x1000); break;
            case 10: if (round & 1) image[L->intel_global_rva] ^= 1; else put<std::uint32_t>(image + L->system_rule_rva, get<std::uint32_t>(image + L->system_rule_rva) ^ 3); break;
            case 11: fleet(rnd(1, fleet_count - 1))[fleet_order] ^= 1; break;
            default: break;                                                                   // only the day
            }
            std::vector<std::thread> pool_threads;
            for (int t = 0; t < workers; ++t)
                pool_threads.emplace_back([&, t, round] {
                    std::mt19937_64 local(static_cast<std::uint64_t>(round * 37 + t + 1000));
                    for (int k = 0; k < 600; ++k) {
                        const Query& q = keep_pool[local() % keep_pool.size()];
                        Out mine, truth;
                        ask(fleet_calls[local() % fleet_call_count], mine, q);
                        ask(reference, truth, q);
                        if (!same(mine, truth)) failures2.fetch_add(1);
                    }
                    const smt::PathCounts n = smt::path_cache_thread_counts();
                    totals2[0] += n.hits; totals2[1] += n.misses; totals2[2] += n.human; totals2[3] += n.oversize;
                    totals2[4] += n.passed; totals2[5] += n.carried; totals2[6] += n.tainted;
                });
            for (auto& th : pool_threads) th.join();
            if (failures2.load()) { std::fprintf(stderr, "FAIL: keep round %d: %d paths differ from the engine\n", round, failures2.load()); std::fflush(stderr); std::_Exit(1); }
        }
        keep_hits = totals2[0]; keep_misses = totals2[1]; keep_carried = totals2[5]; keep_tainted = totals2[6];
        check(keep_hits + keep_misses + totals2[2] + totals2[3] + totals2[4] == 36ull * workers * 600 * 2, "every request is counted once");
        check(keep_carried > 0, "paths kept on an earlier day are served on a later one");
        check(keep_tainted > 0 && keep_tainted < keep_misses, "some computations read live state and keep the day, not all");
        check(keep_hits > keep_misses, "repeated routes are served across the days");

        // ---- witnesses ------------------------------------------------------------------------------------------------
        std::vector<Query> warm2;
        while (warm2.size() < 120) {
            Query q = random_query();
            if (owner_of(q) != 0 && owner_of(q) != 5) warm2.push_back(q);   // AI owners whose paths may last
        }
        const auto warm_up = [&] { for (const Query& q : warm2) { Out o; ask(fleet_calls[0], o, q); } };
        const auto stale_now = [&] {
            int stale = 0;
            for (const Query& q : warm2) { Out mine, truth; ask(fleet_calls[0], mine, q); ask(reference, truth, q); stale += !same(mine, truth); }
            return stale;
        };
        const auto truths = [&] {
            std::vector<std::uint64_t> out;
            for (const Query& q : warm2) {
                Out t; ask(reference, t, q);
                std::uint64_t h = static_cast<std::uint64_t>(t.count());
                for (int i = 0; i < t.count(); ++i) h = mix_bytes(h, t.waypoint(i), 0x26);
                out.push_back(h);
            }
            return out;
        };
        const auto changed = [&](const std::vector<std::uint64_t>& a, const std::vector<std::uint64_t>& b) {
            int n = 0;
            for (std::size_t i = 0; i < a.size(); ++i) n += a[i] != b[i];
            return n;
        };

        // Only the day moves: the kept paths are served the next day, and none is stale. The paths counted are those of
        // the warm queries that have a slot of their own: a key holds addresses (the image's, a position's table), so
        // which of the 120 share a slot, where one path is kept, changes from run to run.
        std::vector<Query> alone;
        {
            std::map<std::size_t, int> users;
            std::vector<std::size_t> slot_of(warm2.size(), ~std::size_t{0});
            for (std::size_t i = 0; i < warm2.size(); ++i) {
                const Query& q = warm2[i];
                if (smt::path_cache_slot(q.from.bytes, q.to.bytes, q.via, fleet(q.fleet), q.mode, &slot_of[i])) ++users[slot_of[i]];
            }
            for (std::size_t i = 0; i < warm2.size(); ++i)
                if (slot_of[i] != ~std::size_t{0} && users[slot_of[i]] == 1) alone.push_back(warm2[i]);
        }
        check(alone.size() >= 8, "the witness has warm queries with a slot of their own (about 35 of 120 in practice)");
        warm_up(); smt::path_cache_thread_counts();
        for (const Query& q : alone) { Out o; ask(fleet_calls[0], o, q); }
        check(smt::path_cache_thread_counts().hits == alone.size(), "inside the day every warm path with a slot of its own is served");
        set_day(++day);
        int stale_alone = 0;
        for (const Query& q : alone) { Out mine, truth; ask(fleet_calls[0], mine, q); ask(reference, truth, q); stale_alone += !same(mine, truth); }
        {
            const smt::PathCounts n = smt::path_cache_thread_counts();
            check(stale_alone == 0 && stale_now() == 0, "the next day, with nothing else changed, every path is the engine's");
            check(n.carried > alone.size() / 8, "the next day the kept paths are served again (about 60% in practice)");
            std::printf("keep witness (the day alone): %llu of %zu paths with a slot of their own served from an earlier day "
                        "(%zu warm), none stale\n", static_cast<unsigned long long>(n.carried), alone.size(), warm2.size());
        }
        ++witnesses;

        // A hooked source: its table changed without its rebuilder is not seen (the remembered hash is used); the rebuilder's
        // entry makes every path the engine's again.
        const char* table_names[3] = {"lanes", "systems", "relations"};
        for (int which = 0; which < 3; ++which) {
            warm_up();
            for (int c = 1; c <= 4; ++c) {
                if (which == 0) tables[c].lanes[static_cast<std::size_t>(rnd(0, lane_count - 1))] ^= 1;
                if (which == 1) tables[c].systems[static_cast<std::size_t>(rnd(0, system_count - 1))] ^= 0x200;
            }
            // Relations: only countries that own no warm query (the human and the override owner), so only the
            // every-country hash can see it: the search reads a system owner's table too.
            if (which == 2)
                for (int c : {0, 5}) tables[c].relations[static_cast<std::size_t>(rnd(0, country_count - 1))] ^= 1;
            const int stale = stale_now();
            check(stale > 0, "a table changed without its rebuilder is not seen (the cache is used)");
            call_rebuild(which, 0, rnd(0, country_count - 1));
            check(stale_now() == 0, "after the rebuilder's entry every path is the engine's");
            std::printf("keep witness (the %s rebuilder): %d of %zu paths stale before it, none after\n", table_names[which], stale, warm2.size());
            ++witnesses;
        }
        // The epoch writers: the world they change is not seen until their entry runs.
        {
            const char* names[5] = {"the storm add", "the storm remove", "the load fixup", "the table builder", "the owner-change handler"};
            for (int which = 0; which < 5; ++which) {
                warm_up();
                move_world();
                const int stale = stale_now();
                check(stale > 0, "a storm, a load or a hyperlane or border change is not seen before its writer's entry");
                const std::uint64_t sequence = smt::path_table_sequence();
                if (which < 3) call_storm(which);
                else call_writer(which == 3 ? builder : owner_changed, which - 3);
                check(smt::path_table_sequence() == sequence, "the epoch writers do not move the table sequence");
                check(stale_now() == 0, "after the writer's entry every path is the engine's");
                std::printf("keep witness (%s): %d of %zu paths stale before it, none after\n", names[which], stale, warm2.size());
                ++witnesses;
            }
        }
        // What has no writer is read at every request: a change is seen at once.
        {
            const char* names[8] = {"the intel table", "the remembered systems", "the storm table", "the war count", "the country flags",
                                    "the intel debug byte", "the rule global", "the fleet's order state"};
            for (int which = 0; which < 8; ++which) {
                warm_up();
                const std::vector<std::uint64_t> before = truths();
                for (int c = 1; c <= 4; ++c) {
                    switch (which) {
                    case 0: tables[c].intel[static_cast<std::size_t>(rnd(0, system_count - 1))] ^= 2; break;
                    case 1: tables[c].memory[static_cast<std::size_t>(rnd(0, static_cast<int>(tables[c].memory.size()) - 1))] ^= 8; break;
                    case 3: put<std::int32_t>(country(c) + W->at_war_offset, !get<std::int32_t>(country(c) + W->at_war_offset)); break;
                    case 4: put<std::uint64_t>(flags_objects[c] + L->flags_offset, get<std::uint64_t>(flags_objects[c] + L->flags_offset) ^ 0x2000); break;
                    default: break;
                    }
                }
                if (which == 2) { const int s = rnd(0, storm_slots - 1); put<void*>(storm_entries.data() + s * 16 + 8, get<void*>(storm_entries.data() + s * 16 + 8) ? nullptr : storm_objects[s]); }
                if (which == 5) image[L->intel_global_rva] ^= 1;
                if (which == 6) put<std::uint32_t>(image + L->system_rule_rva, get<std::uint32_t>(image + L->system_rule_rva) ^ 5);
                if (which == 7) for (int f = 0; f < fleet_count; ++f) fleet(f)[fleet_order] ^= 2;
                const int moved = changed(before, truths());
                check(moved > 0, "the change reaches the engine's paths (witness)");
                check(stale_now() == 0, "a change with no writer is seen at the next request");
                std::printf("keep witness (%s): %d of %zu paths changed, none stale\n", names[which], moved, warm2.size());
                ++witnesses;
            }
        }
        // Live state: a computation that read it keeps the day, exactly as without path_keep_days.
        {
            warm_up();
            live_world.fetch_add(0x1234567, std::memory_order_relaxed);
            const int stale = stale_now();
            check(stale > 0, "inside the day a path that read live state is not recomputed (the day rule, as without path_keep_days)");
            set_day(++day);
            check(stale_now() == 0, "the next day every path that read live state is the engine's");
            std::printf("keep witness (live state): %d of %zu paths stale inside the day, none the next day\n", stale, warm2.size());
            ++witnesses;
        }
        // The owner whose flags switch the intel rules keeps the day.
        {
            std::vector<Query> fives;
            while (fives.size() < 30) { Query q = random_query(); if (owner_of(q) == 5) fives.push_back(q); }
            for (const Query& q : fives) { Out o; ask(fleet_calls[0], o, q); }
            smt::path_cache_thread_counts();
            for (const Query& q : fives) { Out o; ask(fleet_calls[0], o, q); }
            check(smt::path_cache_thread_counts().hits > 0, "inside the day the override owner's paths are kept");
            set_day(++day);
            for (const Query& q : fives) check(engine_agrees(fleet_calls[0], q), "the override owner's paths are the engine's");
            smt::path_cache_thread_counts();
            set_day(++day);
            for (const Query& q : fives) { Out o; ask(fleet_calls[0], o, q); }
            check(smt::path_cache_thread_counts().carried == 0, "the override owner's paths never outlast the day");
            ++witnesses;
        }
        // A human's fleets stay exact.
        for (int k = 0; k < 40; ++k) { Query q = random_query(); q.fleet = 6 * rnd(0, fleet_count / 6 - 1); check(engine_agrees(fleet_calls[k % fleet_call_count], q), "a human's fleet is the engine's"); }

        // Nothing else moves the epoch or the table sequence: requests, the parameter builder, the live routines, the day.
        {
            const std::uint64_t epoch = smt::path_epoch(), sequence = smt::path_table_sequence();
            const std::uint64_t lives = live_calls.load(), params = params_calls.load();
            warm_up(); set_day(++day); warm_up();
            for (std::size_t i = 0; i < L->live_count; ++i) {
                const std::uint64_t a = static_cast<std::uint64_t>(rnd(1, 1 << 30)), b = static_cast<std::uint64_t>(rnd(1, 1 << 30));
                live_rax_seen = 0;
                check(call_with_rax(image + L->live[i].rva, a, b) == stand_in_live(a, b), "a live entry passes its arguments and the answer through");
                check(live_rax_seen.load() == 0x5a5aa5a5c3c33c3cull, "a live entry hands rax to the engine's routine untouched");
            }
            check(live_calls.load() > lives && params_calls.load() > params, "the searches called the live routines and the parameter builder");
            check(smt::path_epoch() == epoch && smt::path_table_sequence() == sequence, "requests, live calls and the day move neither counter");
        }
        // The rebuilders' and storm writers' stand-ins ran behind their entries.
        for (int i = 0; i < 3; ++i) check(rebuild_runs[i].load() > 0 && storm_runs[i].load() > 0, "every rebuilder and storm writer ran");

        // path_keep_days without the day cache does nothing; the day cache without it keeps the day.
        check(smt::configure_path_cache(image, *W, *L, false, true, &test_clock, true), "keep without the day cache configures");
        for (int k = 0; k < 100; ++k) check(engine_agrees(fleet_calls[k % fleet_call_count], keep_pool[k % keep_pool.size()]), "keep without the day cache: the engine's path");
        check(smt::path_cache_thread_counts().hits == 0, "keep without the day cache: nothing served");
        check(smt::configure_path_cache(image, *W, *L, true, true, &test_clock, false), "the day cache alone configures");
        warm_up(); smt::path_cache_thread_counts(); set_day(++day); warm_up();
        check(smt::path_cache_thread_counts().carried == 0, "without path_keep_days no path outlasts its day");
    }

    // ==== lifecycle: the main menu, a new game, and the hooks switched off =====================================
    int lifecycle_cases = 0;
    {
        check(smt::configure_path_cache(image, *W, *L, true, true, &test_clock, true, true), "all path features configure for the lifecycle");
        std::int32_t day_for_lifecycle = 7000;
        const auto call_rebuild_all = [&](int which) {
            for (auto& v : writer_arguments) v = (static_cast<std::uint64_t>(rnd(1, 1 << 30)) << 20) | rnd(0, 1 << 20);
            writer_arguments[0] = reinterpret_cast<std::uint64_t>(country(rnd(0, country_count - 1)));
            rebuild_change = 0;
            rebuilders[which](writer_arguments[0], writer_arguments[1], writer_arguments[2], writer_arguments[3], writer_arguments[4]);
        };
        // Forty requests, no two with the same ETA key (the fleet, its goal system, the fourth argument and the mode). The
        // ETA throttle keys on those alone, by design, so a fleet that moves keeps its drawn ETA inside the age; two random
        // requests sharing a key but not a start would rightly get one kept path, and failed "every request is the
        // engine's" about 1 run in 100.
        std::vector<Query> some;
        std::set<std::tuple<int, const unsigned char*, std::uint32_t, std::int32_t>> eta_keys;
        while (some.size() < 40) {
            Query q = random_query();
            if (eta_keys.insert({q.fleet, q.via, get<std::uint32_t>(q.to.bytes + 0x20), q.mode}).second) some.push_back(q);
        }
        const auto all_exact = [&](const char* what) {
            // The ETA and route throttles keep a path for eta_max_age_ms by design; the clock moves past it for each phase.
            test_now += L->eta_max_age_ms + 1;
            for (std::size_t k = 0; k < some.size(); ++k) {
                check(engine_agrees(fleet_calls[k % fleet_call_count], some[k]), what);
                check(engine_agrees(eta_call, some[k]), what);
                ++lifecycle_cases;
            }
        };
        const auto warm_all = [&] { for (std::size_t k = 0; k < some.size(); ++k) { Out o; ask(fleet_calls[k % fleet_call_count], o, some[k]); } };
        // The main menu: the engine has no game state yet. Every request is the engine's, and nothing is kept or counted as a hit.
        warm_all();
        void* const state = get<void*>(image + W->game_state_global_rva);
        put<void*>(image + W->game_state_global_rva, nullptr);
        smt::path_cache_thread_counts();
        all_exact("at the menu (no game state) every request is the engine's");
        check(smt::path_cache_thread_counts().hits == 0, "at the menu nothing is served from the cache");
        put<void*>(image + W->game_state_global_rva, state);
        // Game state present, but no countries and no storms yet (a new game being made): lasting keys are refused, never a crash.
        void* const countries_global = get<void*>(image + W->country_registry_global_rva);
        void* const storms_global = get<void*>(image + L->storm_table_rva);
        put<void*>(image + W->country_registry_global_rva, nullptr);
        smt::path_cache_thread_counts();
        warm_all(); set_day(++day_for_lifecycle);
        all_exact("with no country registry every request is the engine's");
        check(smt::path_cache_thread_counts().carried == 0, "with no country registry no path outlasts its day");
        put<void*>(image + W->country_registry_global_rva, countries_global);
        put<void*>(image + L->storm_table_rva, nullptr);
        warm_all(); set_day(++day_for_lifecycle);
        all_exact("with no storm table every request is the engine's");
        put<void*>(image + L->storm_table_rva, storms_global);
        // A new game: a new world and a new day count that may repeat an old one. The galaxy builder runs (the epoch
        // moves) and every table is rebuilt (the sequence moves), as the engine does; no path of the old game is served.
        warm_all();
        move_world();
        for (int c = 0; c < country_count; ++c) { for (auto& b : tables[c].lanes) b ^= 1; bind_tables(c); }
        set_day(1000);
        call_writer(builder, 0);
        for (int which = 0; which < 3; ++which) call_rebuild_all(which);
        all_exact("a new game starts with none of the old game's paths");
        lifecycle_cases += 0;
        // The hooks off (the latch's shutdown): every entry goes back to the engine's routine; a call afterwards is the engine's.
        smt::path_cache_thread_counts();
        check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK, "disable every hook");
        all_exact("with every hook off the engine answers");
        check(smt::path_cache_thread_counts().hits == 0, "with every hook off nothing is served from the cache");
        check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "enable the hooks again");
        std::printf("lifecycle: %d cases (menu, no registry, no storms, a new game, hooks off) equal to the engine's\n", lifecycle_cases);
    }

    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "remove the hooks");
    std::printf("path cache: 24 rounds x %d threads x 600 requests equal to the engine's request; %llu kept, %llu computed, "
                "%llu for a human's fleets; searches %llu; %d refusals checked\n",
                workers, static_cast<unsigned long long>(hits), static_cast<unsigned long long>(misses),
                static_cast<unsigned long long>(human), static_cast<unsigned long long>(searches.load()), refusals);
    std::printf("path_keep_days: 36 days x %d threads x 600 requests equal to the engine's request; %llu served (%llu from an "
                "earlier day), %llu computed (%llu read live state and kept the day); %d witnesses\n",
                workers, static_cast<unsigned long long>(keep_hits), static_cast<unsigned long long>(keep_carried),
                static_cast<unsigned long long>(keep_misses), static_cast<unsigned long long>(keep_tainted), witnesses);
    return 0;
}
