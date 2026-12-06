// Feature strike_target_lists (second word, bit 11): the engine's strike craft target search, its two list builders, the
// builders' append, the vector's deallocate and destructor, the rotate and the distance, extracted from the installed
// executable and run for real at their own RVAs in a fake image, over a model world: fleets with their combat lists
// (stale, missing and repeated fleet ids among them) and both id arrays (stale and missing candidates among them), the
// fleet, ship, craft and type-1 tables with their default objects, crafts whose owners are busy, missing or in a
// missing fleet, and the manager's craft list. The pass is a test routine at the pass's RVA: for every craft it does
// what the target check does before its search (the owner, its busy flag, its fleet) and calls
// the search from the check's own call site, so the search returns where it returns in the game. The candidates'
// validity getter logs every candidate the search visits, in order. The engine's operator new, free and copy are
// tracked stand-ins.
//
// The same world runs the same passes with the engine's own calls and through the feature (the three call sites
// redirected by the real preparation and writer, the pass entered as the manager's redirected call enters it). It fails
// unless:
//   - every search returns the same target and visits the same candidates in the same order: list a and list b hold
//     the same ids, in the engine's order, whether served or built by the engine;
//   - the first passes are checked (every list compared equal, none served), the later ones served except every
//     check_period-th, and the counts add up; the walk builds each fleet a search can reach once;
//   - every buffer freed (by the search, by its destructor, by the append's growth) is one the engine's operator new
//     handed out and still live, and none is live after a pass;
//   - the pass may write its caller's fifth and sixth argument slots (the test's pass does, as the engine's writes the
//     fifth): the wrapper reserves them;
//   - a search the target check did not make, a search on a fleet the walk did not build and a search outside any pass
//     get the engine's builders, and are counted;
//   - a fleet array changed inside a checked pass is caught: the list compares different, the feature turns itself off
//     and serves nothing after; one changed between passes is rebuilt and served right;
//   - the routines and the three sites are checked (a changed byte is refused) and hold their reviewed bytes again once
//     the sites are put back.
// Usage: strike_target_lists_test.exe <build-id> <strike_target_lists.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "strike_target_lists.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::strike_target_lists_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { manager_code, pass_code, check_code, search_code, builder_a_code, builder_b_code, new_code, dtor_code, append_code,
       deallocate_code, distance_code, rotate_code, code_count };

static const smt::StrikeTargetListsLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];
static std::uint64_t factor_rva = 0;
static unsigned char factor_bytes[4];

// ---- stubs: a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------------------------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000;
static int stubs_placed = 0;
static void jump(std::uint64_t from, std::uint64_t to) {
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from + 5));
    image[from] = 0xe9;
    std::memcpy(image + from + 1, &rel, 4);
}
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    jump(rva, slot);
}
static std::uint64_t external_in(int routine, std::uint32_t begin, std::uint32_t end, std::uint32_t kind) {
    for (const auto& e : code[routine].externals)
        if (e.offset >= begin && e.offset < end && e.kind == kind) return e.target;
    check(false, "the routine has the external the test names");
    return 0;
}

// ---- the engine's allocator, free and copy, tracked ------------------------------------------------------------------------
static std::map<const void*, std::size_t> live;
static std::uint64_t allocations = 0, frees = 0;
static void* stub_new(std::size_t bytes) {
    void* p = std::malloc(bytes ? bytes : 1);
    check(p != nullptr, "the stand-in operator new has memory");
    live[p] = bytes;
    ++allocations;
    return p;
}
static void stub_free(void* p) {
    check(p != nullptr, "the engine never frees a null buffer here");
    check(live.erase(p) == 1, "every buffer freed is one operator new handed out and still live");
    ++frees;
    std::free(p);
}
static void* stub_copy(void* to, const void* from, std::size_t bytes) { return std::memmove(to, from, bytes); }
static void stub_trap() { check(false, "engine code called something the test did not provide"); }

// ---- the world ------------------------------------------------------------------------------------------------------------
// Candidates (type-1 objects and crafts): the id at +8, the subobject's vtable at +0x18, the type at +0x20, the position at
// +0x40 and +0x48 (the getter returns +0x38), the validity flag at +0x50.
constexpr std::size_t candidate_vtable = 0x18, candidate_type = 0x20, candidate_x = 0x40, candidate_y = 0x48,
                      candidate_valid = 0x50, craft_size = 0x200, type1_size = 0x80, fleet_size = 0x1000,
                      ship_size = 0x1100, array_a = 0x920, array_b = 0x940, combat_list = 0x7a8, combat_count = 0x7b4;
static void* candidate_vtable_slots[16];
static std::vector<const unsigned char*> visited;   // every candidate the search's validity call saw, in order
static bool stub_valid(const unsigned char* subobject) {
    visited.push_back(subobject - candidate_vtable);
    return subobject[candidate_valid - candidate_vtable] != 0;
}
static const unsigned char* stub_position(const unsigned char* subobject) { return subobject + (0x38 - candidate_vtable); }

static std::mt19937_64 rng;
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }
static std::vector<void*> owned;   // every model allocation, freed with the world
static unsigned char* zeroed(std::size_t bytes) {
    auto* p = static_cast<unsigned char*>(std::calloc(1, bytes));
    check(p != nullptr, "allocate a model object");
    owned.push_back(p);
    return p;
}

// An object table: slots at +0x18, 16 bytes each with the object at +8, the slot count at +0x20.
struct Table {
    unsigned char* object = nullptr;
    unsigned char* slots = nullptr;
    std::uint32_t capacity = 0;
};
static Table new_table(std::uint32_t capacity) {
    Table t;
    t.capacity = capacity;
    t.object = zeroed(0x40);
    t.slots = zeroed(static_cast<std::size_t>(capacity) * slot_size);
    put<unsigned char*>(t.object + table_slots, t.slots);
    put<std::uint32_t>(t.object + table_capacity, capacity);
    return t;
}
// Places `object` (whose id field is at `id_at`) at a fresh index and returns its id.
static std::uint32_t enter(Table& t, std::uint32_t& next, unsigned char* object, std::size_t id_at) {
    const std::uint32_t index = next++;
    check(index < t.capacity, "room in a model table");
    const std::uint32_t id = (static_cast<std::uint32_t>(pick(1, 9)) << 24) | index;
    put<std::uint32_t>(object + id_at, id);
    put<unsigned char*>(t.slots + static_cast<std::size_t>(index) * slot_size + slot_object, object);
    return id;
}
// An id the table answers with its default: a stale generation, past the table, or an empty slot.
static std::uint32_t missing_id(const Table& t, std::uint32_t used, std::uint32_t real) {
    switch (pick(0, 2)) {
    case 0: return (real & slot_mask) | (12u << 24);                                // the slot holds another generation
    case 1: return (3u << 24) | (t.capacity + static_cast<std::uint32_t>(pick(0, 50)));   // past the table
    default: return (3u << 24) | (used + static_cast<std::uint32_t>(pick(0, 3)));   // an empty slot
    }
}

struct World {
    Table fleets, ships, crafts, type1s;
    std::uint32_t next_fleet = 1, next_ship = 1, next_craft = 1, next_type1 = 1;
    std::vector<unsigned char*> fleet_list, ship_list, craft_list, type1_list;
    unsigned char *default_fleet = nullptr, *null_ship = nullptr, *null_craft = nullptr, *default_type1 = nullptr;
    unsigned char* manager = nullptr;
    unsigned char* manager_slot = nullptr;   // the pass's argument: points at the manager
    std::vector<unsigned char*> flags;       // per craft: the search's type flags (+8 data, +0x14 count)
    std::vector<unsigned char*> positions;   // per craft: the search's position (+8 x, +0x10 y)
    unsigned char* unbuilt = nullptr;        // a fleet no craft's owner is in
    unsigned char* changed = nullptr;        // a fleet in an owner's fleet's combat list, with a list a of 2 or more
};
static World world;

static unsigned char* new_candidate(std::size_t size, std::int32_t type) {
    unsigned char* c = zeroed(size);
    put<void*>(c + candidate_vtable, candidate_vtable_slots);
    put<std::int32_t>(c + candidate_type, type);
    put<std::int64_t>(c + candidate_x, pick(-200000, 200000));
    put<std::int64_t>(c + candidate_y, pick(-200000, 200000));
    c[candidate_valid] = pick(0, 4) != 0;
    return c;
}
static std::vector<std::int32_t>* new_array_ids(const Table& t, std::uint32_t used, const std::vector<unsigned char*>& objects,
                                                std::size_t id_at, std::int64_t most) {
    auto* ids = new std::vector<std::int32_t>();
    const std::int64_t n = pick(0, 4) == 0 ? 0 : pick(1, most);
    for (std::int64_t k = 0; k < n; ++k) {
        const unsigned char* o = objects[static_cast<std::size_t>(pick(0, static_cast<std::int64_t>(objects.size()) - 1))];
        const std::uint32_t id = get<std::uint32_t>(o + id_at);
        ids->push_back(static_cast<std::int32_t>(pick(0, 9) == 0 ? missing_id(t, used, id) : id));
    }
    return ids;
}
static std::vector<std::vector<std::int32_t>*> arrays;   // the fleets' id arrays (freed with the world)
static void set_array(unsigned char* fleet, std::size_t at, std::vector<std::int32_t>* ids) {
    arrays.push_back(ids);
    put<std::int32_t*>(fleet + at, ids->empty() ? nullptr : ids->data());
    put<std::int32_t>(fleet + at + 12, static_cast<std::int32_t>(ids->size()));
}
// A fleet's combat list: 16-byte entries with a fleet id at +8 (stale or missing ones answered by the default fleet).
static void set_combat_list(unsigned char* fleet, const World& w) {
    const std::int64_t n = pick(0, 6) == 0 ? 0 : pick(1, 9);
    auto* entries = zeroed(static_cast<std::size_t>(n ? n : 1) * 16);
    for (std::int64_t k = 0; k < n; ++k) {
        const unsigned char* f = w.fleet_list[static_cast<std::size_t>(pick(0, static_cast<std::int64_t>(w.fleet_list.size()) - 1))];
        const std::uint32_t id = get<std::uint32_t>(f + fleet_id);
        put<std::uint32_t>(entries + 16 * k + 8, pick(0, 12) == 0 ? missing_id(w.fleets, w.next_fleet, id) : id);
    }
    put<unsigned char*>(fleet + combat_list, entries);
    put<std::int32_t>(fleet + combat_count, static_cast<std::int32_t>(n));
}
static unsigned char* new_fleet(World& w, bool in_table) {
    unsigned char* f = zeroed(fleet_size);
    if (in_table) enter(w.fleets, w.next_fleet, f, fleet_id);
    set_array(f, array_a, new_array_ids(w.type1s, w.next_type1, w.type1_list, 8, 12));
    set_array(f, array_b, new_array_ids(w.crafts, w.next_craft, w.craft_list, craft_id, 16));
    return f;
}

static void free_world() {
    for (void* p : owned) std::free(p);
    owned.clear();
    for (auto* a : arrays) delete a;
    arrays.clear();
    world = World{};
}

static void build_world(std::uint64_t seed, std::size_t crafts, std::size_t owner_fleets) {
    free_world();
    rng.seed(seed);
    World& w = world;
    w.fleets = new_table(256); w.ships = new_table(256); w.crafts = new_table(1024); w.type1s = new_table(512);
    for (int k = 0; k < 120; ++k) {
        unsigned char* t = new_candidate(type1_size, 1);
        enter(w.type1s, w.next_type1, t, 8);
        w.type1_list.push_back(t);
    }
    w.default_type1 = new_candidate(type1_size, 1);
    // Ships first (the crafts' owners), then the crafts (the pass's crafts and list b's candidates).
    for (int k = 0; k < 40; ++k) {
        unsigned char* s = zeroed(ship_size);
        enter(w.ships, w.next_ship, s, ship_id);
        put<std::int32_t>(s + ship_busy, pick(0, 5) == 0 ? static_cast<std::int32_t>(pick(0, 3)) : ship_not_busy);
        w.ship_list.push_back(s);
    }
    w.null_ship = zeroed(ship_size);
    put<std::int32_t>(w.null_ship + ship_busy, ship_not_busy);
    for (std::size_t k = 0; k < crafts + 60; ++k) {
        unsigned char* c = new_candidate(craft_size, 2);
        enter(w.crafts, w.next_craft, c, craft_id);
        const unsigned char* owner = w.ship_list[static_cast<std::size_t>(pick(0, static_cast<std::int64_t>(w.ship_list.size()) - 1))];
        const std::uint32_t owner_id = get<std::uint32_t>(owner + ship_id);
        put<std::uint32_t>(c + craft_owner, pick(0, 15) == 0 ? missing_id(w.ships, w.next_ship, owner_id) : owner_id);
        w.craft_list.push_back(c);
    }
    w.null_craft = new_candidate(craft_size, 2);
    for (int k = 0; k < 50; ++k) w.fleet_list.push_back(new_fleet(w, true));
    w.default_fleet = new_fleet(w, false);
    w.unbuilt = new_fleet(w, false);
    for (unsigned char* f : w.fleet_list) set_combat_list(f, w);
    set_combat_list(w.default_fleet, w);
    set_combat_list(w.unbuilt, w);
    // The owners' fleets: the first `owner_fleets` fleets (a few owners in a missing fleet: the default answers).
    for (unsigned char* s : w.ship_list) {
        const unsigned char* f = w.fleet_list[static_cast<std::size_t>(pick(0, static_cast<std::int64_t>(owner_fleets) - 1))];
        const std::uint32_t id = get<std::uint32_t>(f + fleet_id);
        put<std::uint32_t>(s + ship_fleet, pick(0, 10) == 0 ? missing_id(w.fleets, w.next_fleet, id) : id);
    }
    put<std::uint32_t>(w.null_ship + ship_fleet, get<std::uint32_t>(w.fleet_list[0] + fleet_id));
    // The manager's craft list: the first `crafts` crafts, a few ids stale or missing (the null craft answers them).
    auto* ids = reinterpret_cast<std::uint32_t*>(zeroed(crafts * 4 + 4));
    for (std::size_t k = 0; k < crafts; ++k) {
        const std::uint32_t id = get<std::uint32_t>(w.craft_list[k] + craft_id);
        ids[k] = pick(0, 20) == 0 ? missing_id(w.crafts, w.next_craft, id) : id;
        unsigned char* flags = zeroed(0x18);
        const std::int64_t kinds = pick(0, 6);
        auto* data = reinterpret_cast<std::int32_t*>(zeroed(16));
        std::int32_t n = 0;
        if (kinds != 0) data[n++] = kinds == 1 ? 7 : 2;
        if (kinds >= 2) data[n++] = 1;
        if (kinds >= 4) data[n++] = 2;
        put<std::int32_t*>(flags + 8, data);
        put<std::int32_t>(flags + 0x14, n);
        w.flags.push_back(flags);
        unsigned char* position = zeroed(0x18);
        put<std::int64_t>(position + 8, pick(-200000, 200000));
        put<std::int64_t>(position + 0x10, pick(-200000, 200000));
        w.positions.push_back(position);
    }
    w.manager = zeroed(0x40);
    put<std::uint32_t*>(w.manager + manager_ids, ids);
    put<std::int32_t>(w.manager + manager_count, static_cast<std::int32_t>(crafts));
    w.manager_slot = zeroed(8);
    put<unsigned char*>(w.manager_slot, w.manager);
    // The globals the engine code and the wrapper read.
    put<unsigned char*>(image + L->craft_table_global_rva, w.crafts.object);
    put<unsigned char*>(image + L->null_craft_global_rva, w.null_craft);
    put<unsigned char*>(image + L->ship_table_global_rva, w.ships.object);
    put<unsigned char*>(image + L->null_ship_global_rva, w.null_ship);
    put<unsigned char*>(image + L->fleet_table_global_rva, w.fleets.object);
    put<unsigned char*>(image + L->default_fleet_global_rva, w.default_fleet);
    check(external_in(builder_a_code, 0x51, 0x58, 2) == L->fleet_table_global_rva &&
          external_in(builder_a_code, 0x84, 0x8b, 2) == L->default_fleet_global_rva, "the builders read the owner's fleet table");
    put<unsigned char*>(image + external_in(search_code, 0xc0, 0xc7, 2), w.type1s.object);
    put<unsigned char*>(image + external_in(search_code, 0xfa, 0x101, 2), w.default_type1);
    check(external_in(search_code, 0x1e0, 0x1e7, 2) == L->craft_table_global_rva &&
          external_in(search_code, 0x21a, 0x221, 2) == L->null_craft_global_rva, "list b's candidates are the crafts");
}

// The engine's lookups, as the target check and the pass's loops make them.
static const unsigned char* lookup(std::uintptr_t table_global, std::uintptr_t default_global, std::uint32_t id, std::size_t id_at) {
    if (const unsigned char* table = get<const unsigned char*>(image + table_global)) {
        const std::uint32_t slot = id & slot_mask;
        if (slot < get<std::uint32_t>(table + table_capacity)) {
            const unsigned char* o = get<const unsigned char*>(get<const unsigned char*>(table + table_slots) + slot * slot_size + slot_object);
            if (o && get<std::uint32_t>(o + id_at) == id) return o;
        }
    }
    return get<const unsigned char*>(image + default_global);
}

// ---- the pass ---------------------------------------------------------------------------------------------------------------
struct Result { std::int32_t type, id; std::vector<const unsigned char*> visited; };
static std::vector<Result> results;
using CheckSite = void* (*)(unsigned char* out, const unsigned char* fleet, const unsigned char* position, const unsigned char* flags);
using SearchRoutine = void* (*)(unsigned char* out, const unsigned char* fleet, const unsigned char* position, const unsigned char* flags);
static CheckSite from_check = nullptr;       // the target check's call site: the search returns into the check
static SearchRoutine from_elsewhere = nullptr;   // the search called from the test: another caller
static int pass_number = 0;
static int mutate_inside_pass = -1;          // the pass in which a fleet array changes before the searches
static std::uint64_t live_after_build = 0;   // buffers live when the pass starts (the wrapper's lists)

static void search(bool check_site, const unsigned char* fleet, std::size_t craft) {
    alignas(16) unsigned char out[0x20];
    std::memset(out, 0xcc, sizeof out);
    visited.clear();
    void* returned = (check_site ? from_check : from_elsewhere)(out, fleet, world.positions[craft], world.flags[craft]);
    check(returned == out, "the search returns its out argument");
    results.push_back(Result{get<std::int32_t>(out + 8), get<std::int32_t>(out + 0xc), visited});
}

extern "C" std::uint64_t stl_pass_body(void* argument) {
    check(argument == world.manager_slot, "the pass gets the manager's slot");
    live_after_build = live.size();
    if (pass_number == mutate_inside_pass) {
        auto* ids = get<std::int32_t*>(world.changed + array_a);
        ids[0] = get<std::int32_t>(world.type1_list[7] + 8) == ids[0] ? get<std::int32_t>(world.type1_list[8] + 8)
                                                                     : get<std::int32_t>(world.type1_list[7] + 8);
    }
    const unsigned char* manager = get<const unsigned char*>(static_cast<const unsigned char*>(argument));
    const auto* ids = get<const std::uint32_t*>(manager + manager_ids);
    const std::int32_t count = get<std::int32_t>(manager + manager_count);
    for (std::int32_t i = 0; i < count; ++i) {
        const unsigned char* craft = lookup(L->craft_table_global_rva, L->null_craft_global_rva, ids[i], craft_id);
        const unsigned char* owner = lookup(L->ship_table_global_rva, L->null_ship_global_rva, get<std::uint32_t>(craft + craft_owner), ship_id);
        if (get<std::int32_t>(owner + ship_busy) != ship_not_busy) continue;
        const unsigned char* fleet = lookup(L->fleet_table_global_rva, L->default_fleet_global_rva,
                                            get<std::uint32_t>(owner + ship_fleet), fleet_id);
        search(true, fleet, static_cast<std::size_t>(i));
        if (i % 7 == 3) search(false, fleet, static_cast<std::size_t>(i));          // another caller
        if (i % 11 == 5) search(true, world.unbuilt, static_cast<std::size_t>(i));  // a fleet not walked
    }
    return 0x5eed;
}
// The pass's entry: it writes its caller's fifth and sixth argument slots (the engine's pass writes the fifth as scratch)
// and goes on in C++. A caller that reserved only four arguments would lose its own frame here.
extern "C" __attribute__((naked)) void stl_pass_entry() {
    asm volatile("movq $-1, 0x28(%rsp)\n\tmovq $-1, 0x30(%rsp)\n\tjmp stl_pass_body\n\t");
}
using Pass6 = std::uint64_t (*)(void*, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);

// One pass as the engine's manager makes it (six arguments' room, as the manager reserves).
static std::vector<Result> run_engine_pass() {
    results.clear();
    const auto pass = reinterpret_cast<Pass6>(image + L->pass.rva);
    check(pass(world.manager_slot, 1, 2, 3, 4, 5) == 0x5eed, "the pass returns its value");
    check(live.empty(), "nothing the engine allocated is live after the pass");
    return results;
}
// One pass through the feature, as the manager's redirected call enters the wrapper.
static std::vector<Result> run_feature_pass() {
    results.clear();
    check(smt_strike_target_lists_pass(world.manager_slot, 1, 2, 3) == 0x5eed, "the wrapper returns the pass's value");
    check(live.empty(), "nothing is live after the pass: every list the search was given and every built list is freed");
    return results;
}

static void compare(const std::vector<Result>& engine, const std::vector<Result>& feature, const char* what) {
    if (engine.size() != feature.size()) {
        std::fprintf(stderr, "%s: %zu searches, the engine made %zu\n", what, feature.size(), engine.size());
        check(false, "the same searches through the feature");
    }
    for (std::size_t k = 0; k < engine.size(); ++k) {
        if (engine[k].type != feature[k].type || engine[k].id != feature[k].id || engine[k].visited != feature[k].visited) {
            std::fprintf(stderr, "%s: search %zu: target %d/%#x visiting %zu candidates, the engine %d/%#x visiting %zu\n", what, k,
                         feature[k].type, static_cast<unsigned>(feature[k].id), feature[k].visited.size(), engine[k].type,
                         static_cast<unsigned>(engine[k].id), engine[k].visited.size());
            check(false, "every search returns the engine's target and visits the engine's candidates in its order");
        }
    }
}

// The fleets the walk must build: every non-busy owner's, as the pass finds it.
static std::vector<const unsigned char*> reachable_fleets() {
    std::vector<const unsigned char*> seen;
    const auto* ids = get<const std::uint32_t*>(world.manager + manager_ids);
    for (std::int32_t i = 0; i < get<std::int32_t>(world.manager + manager_count); ++i) {
        const unsigned char* craft = lookup(L->craft_table_global_rva, L->null_craft_global_rva, ids[i], craft_id);
        const unsigned char* owner = lookup(L->ship_table_global_rva, L->null_ship_global_rva, get<std::uint32_t>(craft + craft_owner), ship_id);
        if (get<std::int32_t>(owner + ship_busy) != ship_not_busy) continue;
        const unsigned char* e = lookup(L->fleet_table_global_rva, L->default_fleet_global_rva,
                                        get<std::uint32_t>(owner + ship_fleet), fleet_id);
        bool known = false;
        for (const auto* s : seen) known |= s == e;
        if (!known) seen.push_back(e);
    }
    return seen;
}
// The fleet whose arrays the changing cases change: one in a reachable fleet's combat list (found by its id in the fleet
// table), with both arrays of two or more ids.
static unsigned char* changeable(const std::vector<const unsigned char*>& reachable) {
    for (const unsigned char* owner : reachable) {
        const unsigned char* entries = get<const unsigned char*>(owner + combat_list);
        for (std::int32_t e = 0; e < get<std::int32_t>(owner + combat_count); ++e)
            for (unsigned char* f : world.fleet_list)
                if (get<std::uint32_t>(f + fleet_id) == get<std::uint32_t>(entries + 16 * e + 8) &&
                    get<std::int32_t>(f + array_a + 12) >= 2 && get<std::int32_t>(f + array_b + 12) >= 2)
                    return f;
    }
    return nullptr;
}

static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx (data %#llx)\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at),
                 static_cast<unsigned long long>(info->ExceptionRecord->NumberParameters > 1 ? info->ExceptionRecord->ExceptionInformation[1] : 0));
    std::fflush(stderr);
    std::_Exit(1);
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: strike_target_lists_test <build-id> <strike_target_lists.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::strike_target_lists)) != 0, "the build offers strike_target_lists");
    L = &build->strike_target_lists;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private strike target lists fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSTL01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == code_count, "fixture header");
    for (auto& c : code) {
        std::uint32_t size = 0, externals = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
        c.externals.resize(externals);
        for (auto& e : c.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
                  "external");
    }
    check(std::fread(&factor_rva, 8, 1, input) == 1 && std::fread(factor_bytes, 1, 4, input) == 4, "the growth factor");
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[] = {&L->manager, &L->pass, &L->check, &L->search, &L->builder_a, &L->builder_b, &L->new_routine, &L->dtor};
    for (int k = 0; k < 8; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "allocate the fake image");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    std::memcpy(image + factor_rva, factor_bytes, 4);
    check(smt::strike_target_lists_routines_match(image, *L), "the fake image holds the reviewed routines and calls");
    for (const std::uint64_t at : {L->manager.rva + 0x20, L->pass.rva + 0x60, L->check.rva + 0x100, L->search.rva + 0x300,
                                   L->builder_a.rva + 0x40, L->builder_b.rva + 0x40, L->new_routine.rva + 0x10, L->dtor.rva + 0x10,
                                   L->pass_call + 1, L->search_call_a + 2, L->search_call_b + 3}) {
        image[at] ^= 0x5a;
        check(!smt::strike_target_lists_routines_match(image, *L), "a changed routine or call site is refused");
        image[at] ^= 0x5a;
    }
    std::uint8_t sites[3][5];
    std::memcpy(sites[0], image + L->pass_call, 5);
    std::memcpy(sites[1], image + L->search_call_a, 5);
    std::memcpy(sites[2], image + L->search_call_b, 5);

    // The engine's allocator, free and copy are tracked stand-ins; the pass is the test's; the vector's vtable holds the
    // real deallocate; the target check's search call stays as it is, framed so the test can call it.
    const std::uint64_t new_stub = external_in(append_code, 0x6d, 0x72, 0), copy = external_in(append_code, 0x84, 0x89, 0);
    const std::uint64_t free_stub = external_in(dtor_code, 0x23, 0x28, 0);
    place_stub(L->new_routine.rva, reinterpret_cast<const void*>(&stub_new));
    place_stub(new_stub, reinterpret_cast<const void*>(&stub_new));
    place_stub(copy, reinterpret_cast<const void*>(&stub_copy));
    place_stub(free_stub, reinterpret_cast<const void*>(&stub_free));
    place_stub(L->pass.rva, reinterpret_cast<const void*>(&stl_pass_entry));
    for (auto& slot : candidate_vtable_slots) slot = reinterpret_cast<void*>(&stub_trap);
    candidate_vtable_slots[1] = reinterpret_cast<void*>(&stub_position);
    candidate_vtable_slots[14] = reinterpret_cast<void*>(&stub_valid);
    void* vtable[8];
    for (auto& slot : vtable) slot = reinterpret_cast<void*>(&stub_trap);
    std::memcpy(image + L->vector_vtable, vtable, sizeof vtable);
    put<void*>(image + L->vector_vtable + 0x18, image + code[deallocate_code].rva);
    unsigned char* frame = image + L->check_return - 9;    // sub rsp, 0x28 ; (the check's own call of the search) ; add rsp, 0x28 ; ret
    frame[0] = 0x48; frame[1] = 0x83; frame[2] = 0xec; frame[3] = 0x28;
    unsigned char* after = image + L->check_return;
    after[0] = 0x48; after[1] = 0x83; after[2] = 0xc4; after[3] = 0x28; after[4] = 0xc3;
    from_check = reinterpret_cast<CheckSite>(frame);
    from_elsewhere = reinterpret_cast<SearchRoutine>(image + L->search.rva);
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    smt::configure_strike_target_lists(image, *L);
    smt::CallRedirect redirects[smt::strike_target_lists_sites];
    check(smt::prepare_strike_target_lists(image, *L, redirects) == smt::strike_target_lists_sites, "the three redirects are prepared");
    results.reserve(1u << 14);
    visited.reserve(1u << 12);

    struct Case { std::uint64_t seed; std::size_t crafts, owner_fleets; int passes, mutate_inside, mutate_between; };
    const Case cases[] = {{101, 60, 6, 140, -1, 100}, {202, 120, 12, 140, -1, 80}, {303, 25, 3, 70, -1, -1},
                          {404, 80, 9, 90, 20, -1}};
    for (const Case& c : cases) {
        build_world(c.seed, c.crafts, c.owner_fleets);
        smt::reset_strike_target_lists_for_tests();
        const std::size_t reachable = reachable_fleets().size();
        world.changed = changeable(reachable_fleets());
        check(world.changed != nullptr || (c.mutate_inside < 0 && c.mutate_between < 0), "the case has a fleet to change");
        std::uint64_t served_before = 0;
        for (int pass = 1; pass <= c.passes; ++pass) {
            pass_number = pass;
            if (pass == c.mutate_between) {   // between passes: the next build sees it
                auto* ids = get<std::int32_t*>(world.changed + array_b);
                std::swap(ids[0], ids[1]);
            }
            // The engine's pass first; a change inside it is made again in the feature's run, from the same state.
            std::vector<std::int32_t> saved_a;
            unsigned char* const kept = world.changed ? world.changed : world.fleet_list[0];
            const std::int32_t na = get<std::int32_t>(kept + array_a + 12);
            if (na > 0) saved_a.assign(get<std::int32_t*>(kept + array_a), get<std::int32_t*>(kept + array_a) + na);
            mutate_inside_pass = c.mutate_inside;
            const std::vector<Result> engine = run_engine_pass();
            if (na > 0) std::memcpy(get<std::int32_t*>(kept + array_a), saved_a.data(), saved_a.size() * 4);
            check(smt::apply_call_redirects(redirects, smt::strike_target_lists_sites), "the calls are redirected");
            const std::vector<Result> feature = run_feature_pass();
            // Outside a pass the filler leaves the search to the engine's builders.
            const smt::StrikeTargetListsTotals before_outside = smt::strike_target_lists_totals();
            results.clear();
            search(true, world.fleet_list[0], 0);
            const smt::StrikeTargetListsTotals after_outside = smt::strike_target_lists_totals();
            check(after_outside.served == before_outside.served && after_outside.other_caller == before_outside.other_caller &&
                  after_outside.not_built == before_outside.not_built && live.empty(), "outside a pass the engine's builders run");
            check(smt::apply_call_redirects(redirects, smt::strike_target_lists_sites, true), "the calls are put back");
            check(!std::memcmp(image + L->pass_call, sites[0], 5) && !std::memcmp(image + L->search_call_a, sites[1], 5) &&
                  !std::memcmp(image + L->search_call_b, sites[2], 5), "the sites hold their reviewed bytes again");
            if (na > 0) std::memcpy(get<std::int32_t*>(kept + array_a), saved_a.data(), saved_a.size() * 4);
            compare(engine, feature, "pass");

            const smt::StrikeTargetListsTotals t = smt::strike_target_lists_totals();
            check(t.passes == static_cast<std::uint64_t>(pass), "every pass went through the wrapper");
            const bool checked = static_cast<std::uint64_t>(pass) <= checked_first || pass % static_cast<int>(check_period) == 0;
            if (c.mutate_inside < 0 || pass < c.mutate_inside) {
                check(t.built == reachable * static_cast<std::uint64_t>(pass), "the walk builds every reachable fleet once a pass");
                check(live_after_build > 0 || reachable == 0, "the built lists are live while the pass runs");
                check(checked ? t.served == served_before : t.served > served_before, "checked passes serve nothing, the others serve");
                check(t.checked_different == 0 && !t.off, "no checked list differs in an unchanged world");
            } else {
                check(t.off && t.checked_different == 1,
                      "a fleet array changed inside a checked pass is caught once and turns the feature off at once: nothing is compared after it");
                check(t.served == served_before, "nothing is served once the feature is off");
                check(pass == c.mutate_inside || live_after_build == 0, "nothing is built once the feature is off");
            }
            check(t.other_caller > 0 && t.not_built > 0, "another caller's searches and unbuilt fleets go to the engine's builders");
            served_before = t.served;
        }
        const smt::StrikeTargetListsTotals t = smt::strike_target_lists_totals();
        std::printf("case %llu: %d passes, %llu fleets built, %llu lists served, %llu checked equal, %llu different, "
                    "%llu other caller, %llu not built, %llu buffers handed out\n",
                    static_cast<unsigned long long>(c.seed), c.passes, static_cast<unsigned long long>(t.built),
                    static_cast<unsigned long long>(t.served), static_cast<unsigned long long>(t.checked_equal),
                    static_cast<unsigned long long>(t.checked_different), static_cast<unsigned long long>(t.other_caller),
                    static_cast<unsigned long long>(t.not_built), static_cast<unsigned long long>(allocations));
        if (c.mutate_inside < 0) check(t.served > 0 && t.checked_equal > 0, "the case served lists and checked lists");
    }
    check(frees == allocations, "every buffer handed out was freed once");
    free_world();
    std::puts("strike_target_lists_test: every search through the wrapper and filler returns the engine's target and visits the "
              "engine's candidates in its order; every freed buffer was handed out by operator new; checked passes compare, a "
              "change inside one turns the feature off; other callers, unbuilt fleets and searches outside a pass use the "
              "engine's builders");
    return 0;
}
