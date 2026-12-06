// Feature strike_craft_speed (second word, bit 50): the strike craft manager and the per-craft update, extracted from
// the installed executable and run for real at their own RVAs in a fake image, over a model world: craft, ships with
// modifier containers, types, modifier definitions and targets. Their callees are stubs at their RVAs. Three of the
// stubs change the world: a craft in range of its target and a removed craft's destructor change a ship's modifiers,
// and, in the sabotage runs only, a target's validity test does, which no rule of the feature expects. In the harsh
// world a changed ship gets other values in the container it has, or a new container; in the mild world always a new
// container, which the feature sees by its address.
//
// The same seeded world runs the same passes with the engine alone and behind the feature's five mid-routine hooks.
// After every pass the manager's list, every craft's speed and flags and the stubs' call log must be the same:
//   - the mild world, serving every pass, after a hit too, with one craft in strike_recheck_every left to the engine;
//   - the harsh world under the strict rule (nothing served after a hit);
//   - with every pass engine-checked (nothing served; each engine speed compared with the workers');
//   - with too few craft for a fork (the framework hands the pass back);
//   - under sabotage: the check must see the difference, end the feature with a log line, and the passes still equal
//     the engine's.
// The harsh world served after a hit cannot equal the engine: there the recheck must see a speed differ and bring the
// strict rule back, with a log line, and the passes after that equal the engine's again.
//
// Feature strike_craft_skip runs over the same world behind a sixth run, at the manager's loop head. The workers decide
// a craft only where the code its update would call is one of the forms proven to write nothing, so the test places
// those forms in the fake image, and in the form world every ship's modifier getter and every target's validity and
// position are such forms (some through an adjustor thunk), and the null target is valid on every other pass. With the
// speed under the strict rule, the passes must equal the engine's:
//   - the plain world, whose getters and targets are the test's own functions: nothing is decided, nothing skipped;
//   - the form world: idle craft skipped, the rest of a pass the engine's from its first update or removal;
//   - with every pass engine-checked: nothing skipped, each decided update compared with its decision;
//   - with a few targets whose validity is the test's own code, which writes the speed of another craft in the list:
//     the first such update ends the pass's skipping, so no craft is skipped on a stale decision;
//   - the mild world and the calm world again with the offload framework's lean passes on (the workers write each
//     craft's entry and decision, and raise the flag for a craft that is not idle): the same passes, speeds and skips;
//   - a calm world, where no craft dies, returns or arrives: a pass whose craft are all idle is skipped whole, and
//     with every pass engine-checked none is;
//   - with too few craft for a fork.
// Usage: strike_craft_speed_test.exe <build-id> <strike_craft_speed.bin> <strike_craft_skip.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
#include "strike_craft_speed.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <random>
#include <string>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::strike_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { update_code, manager_code, lookup_code, distance_code, code_count };

static const smt::StrikeCraftSpeedLayout* L = nullptr;
static const smt::StrikeCraftSkipLayout* K = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x2800;
// ---- the code forms strike_craft_skip may decide through, and virtual tables naming them, in the spare page after -----
constexpr std::uint64_t form_true = 0x2800, form_false = 0x2810, form_position = 0x2820, form_true_thunk = 0x2830,
                        form_position_thunk = 0x2840, form_position_wide = 0x2850, form_getter = 0x2860;
constexpr std::uint64_t valid_table = 0x2900, invalid_table = 0x2980, thunk_table = 0x2a00, null_table = 0x2a80,
                        getter_table = 0x2b00;
constexpr std::size_t form_container = 0x200;                // a form ship's container, inside the ship
static void place_bytes(std::uint64_t rva, std::initializer_list<unsigned char> bytes) {
    std::memcpy(image + rva, bytes.begin(), bytes.size());
}
static void place_jump(std::uint64_t rva, std::uint64_t to) {    // `sub rcx,imm8` is placed by the caller
    image[rva] = 0xe9;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(to) - static_cast<std::int64_t>(rva + 5));
    std::memcpy(image + rva + 1, &rel, 4);
}
static void place_forms() {
    place_bytes(form_true, {0xb0, 0x01, 0xc3});                                       // mov al,1 ; ret
    place_bytes(form_false, {0x32, 0xc0, 0xc3});                                      // xor al,al ; ret
    place_bytes(form_position, {0x48, 0x8d, 0x41, 0x28, 0xc3});                       // lea rax,[rcx+0x28] ; ret
    place_bytes(form_true_thunk, {0x48, 0x83, 0xe9, 0x10});                           // sub rcx,0x10 ; jmp form_true
    place_jump(form_true_thunk + 4, form_true);
    place_bytes(form_position_thunk, {0x48, 0x83, 0xe9, 0x08});                       // sub rcx,8 ; jmp the wide form
    place_jump(form_position_thunk + 4, form_position_wide);
    place_bytes(form_position_wide, {0x48, 0x8d, 0x81, 0x30, 0x00, 0x00, 0x00, 0xc3}); // lea rax,[rcx+0x30] ; ret
    const std::int32_t getter_offset = static_cast<std::int32_t>(form_container - smt::strike_shape::ship_modifiers);
    place_bytes(form_getter, {0x48, 0x8d, 0x81});                                     // lea rax,[rcx+offset] ; ret
    std::memcpy(image + form_getter + 3, &getter_offset, 4);
    image[form_getter + 7] = 0xc3;
    const auto slot = [](std::uint64_t table, std::size_t at, std::uint64_t function) {
        unsigned char* f = image + function;
        std::memcpy(image + table + at, &f, 8);
    };
    slot(valid_table, position_slot, form_position); slot(valid_table, validity_slot, form_true);
    slot(invalid_table, position_slot, form_position); slot(invalid_table, validity_slot, form_false);
    slot(thunk_table, position_slot, form_position_thunk); slot(thunk_table, validity_slot, form_true_thunk);
    slot(null_table, validity_slot, form_false);
    slot(getter_table, modifiers_getter_slot, form_getter);
}
static int stubs_placed = 0;
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    unsigned char* p = image + rva;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    p[0] = 0xe9; std::memcpy(p + 1, &rel, 4);
}
// The same, for a callee the engine expects to leave r9 alone (the update reads r9 after the in-range call): the stub
// saves r9 around the function: `push r9 ; sub rsp,0x20 ; mov rax, function ; call rax ; add rsp,0x20 ; pop r9 ; ret`.
static void place_stub_keeping_r9(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed);
    stubs_placed += 2;
    check(slot + 32 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    const unsigned char head[] = {0x41, 0x51, 0x48, 0x83, 0xec, 0x20, 0x48, 0xb8};
    const unsigned char tail[] = {0xff, 0xd0, 0x48, 0x83, 0xc4, 0x20, 0x41, 0x59, 0xc3};
    std::memcpy(s, head, sizeof head);
    std::memcpy(s + sizeof head, &function, 8);
    std::memcpy(s + sizeof head + 8, tail, sizeof tail);
    unsigned char* p = image + rva;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    p[0] = 0xe9; std::memcpy(p + 1, &rel, 4);
}
// The callee, or the global, of the instruction at `offset` of a routine (the offsets are the reviewed shape's).
static std::uint64_t external_at(int routine, std::uint32_t offset, std::uint32_t kind) {
    for (const auto& e : code[routine].externals)
        if (e.offset == offset && (kind == 2 ? e.kind == 2 : e.kind <= 1)) return e.target;
    check(false, "the routine has the external the test names");
    return 0;
}

// ---- the world: one arena, laid out again from the same seed for every run, so every run meets the same addresses ---
constexpr std::size_t arena_size = 96u << 20;
static unsigned char* arena = nullptr;
static std::size_t arena_used = 0;
static unsigned char* take(std::size_t size) {
    size = (size + 15) & ~std::size_t{15};
    check(arena_used + size <= arena_size, "room in the arena");
    unsigned char* p = arena + arena_used;
    arena_used += size;
    std::memset(p, 0, size);
    return p;
}

constexpr int ship_count = 64, type_count = 12, target_count = 48, definition_count = 0x400;
constexpr std::size_t ship_size = 0xb00, type_size = 0x1300, craft_size = 0x158, container_size = 0x40;
constexpr std::size_t ship_container = 0x100;                // the model ship keeps its container pointer here
constexpr std::size_t target_valid = 0x20, target_position = 0x28;  // the model target: validity byte, position struct
static std::mt19937_64 rng;
static unsigned char *craft_table = nullptr, *ship_table = nullptr, *manager = nullptr, *definitions = nullptr;
static unsigned char *ships[ship_count + 1], *types[type_count], *targets[target_count], *null_target = nullptr;
static void* ship_vtable[32];
static void* craft_vtable[8];
static void* craft_inner_vtable[8];
static void* target_vtable[32];
static bool sabotage = false;
static bool form_world = false;                               // getters and targets are code forms strike_craft_skip decides
static bool unproven_targets = false;                         // in the form world, every eighth target is the test's code
static bool skip_sabotage = false;                            // that code writes the speed of another craft in the list
static bool calm = false;                                     // between passes no craft dies, returns or arrives
static bool harsh = true;                                     // a changed ship may keep its container, with other values
static std::uint64_t hits = 0;                                // craft that were in range of their target
static std::uint64_t events = 0;                              // counts the stubs' world changes, the same in every run
static std::uint64_t log_hash = 0;                            // the stubs' call log
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static unsigned char* new_container(int count) {
    unsigned char* c = take(container_size);
    unsigned char* ids = take(static_cast<std::size_t>(count) * 4 + 16);
    unsigned char* values = take(static_cast<std::size_t>(count) * value_size + 16);
    for (int k = 0; k < count; ++k) {
        // Now and then the fixed modifier and a type's modifiers; values of every size and sign.
        const std::int64_t id = pick(0, 9) == 0 ? fixed_modifier : pick(1, 60);
        static const std::int64_t scales[] = {1000, 100000, 100000, 100000, 5000000, 40000000000ll};
        const std::int64_t scale = scales[pick(0, 5)];
        put<std::int32_t>(ids + k * 4, static_cast<std::int32_t>(id));
        put<std::int64_t>(values + k * value_size, pick(-scale / 3, scale));
    }
    put<unsigned char*>(c + container_ids, ids);
    put<std::int32_t>(c + container_count, count);
    put<unsigned char*>(c + container_values, values);
    return c;
}
// A ship's container replaced. A form ship's container is inside the ship, so it gets the new lists in place.
static void replace_container(unsigned char* ship, int count) {
    unsigned char* fresh = new_container(count);
    if (get<unsigned char*>(ship + ship_container) != ship + form_container) {
        put<unsigned char*>(ship + ship_container, fresh);
        return;
    }
    for (const std::size_t field : {container_ids, container_values}) put<unsigned char*>(ship + form_container + field, get<unsigned char*>(fresh + field));
    put<std::int32_t>(ship + form_container + container_count, count);
}
// A world change the engine could make inside the loop: one ship gets other modifier values, or a whole new container.
static void change_a_ship() {
    const std::uint64_t n = events++;
    unsigned char* ship = ships[(n * 7 + 3) % (ship_count + 1)];
    unsigned char* container = get<unsigned char*>(ship + ship_container);
    const int count = get<std::int32_t>(container + container_count);
    if (!harsh || n % 3 == 0 || count == 0) {
        replace_container(ship, static_cast<int>(n % 37));
    } else {
        unsigned char* values = get<unsigned char*>(container + container_values);
        const int k = static_cast<int>(n % static_cast<std::uint64_t>(count));
        put<std::int64_t>(values + k * value_size, get<std::int64_t>(values + k * value_size) + 12345 + static_cast<std::int64_t>(n) * 1000);
    }
}

static std::uint64_t stub_zero() { return 0; }
[[noreturn]] static void stub_trap() { check(false, "the engine called a routine the test does not expect"); std::_Exit(1); }
static const unsigned char* stub_container(const unsigned char* modifiers) { return get<const unsigned char*>(modifiers - ship_modifiers + ship_container); }
static unsigned char* stub_target(std::uint32_t type, std::uint32_t id) { (void)type; return targets[id % target_count]; }
// A write strike_craft_skip's rule must keep away from a skip: the speed of a craft in the manager's list, often one the
// loop has not reached yet.
static void bump_a_craft(std::uint64_t n) {
    const int crafts = get<std::int32_t>(manager + manager_count);
    const std::uint32_t id = get<std::uint32_t>(get<unsigned char*>(manager + manager_ids) + (n * 7919 % static_cast<std::uint64_t>(crafts)) * 4);
    unsigned char* craft = get<unsigned char*>(get<unsigned char*>(craft_table + table_slots) + (id & slot_mask) * slot_size + slot_object);
    if (craft) put<std::int64_t>(craft + craft_speed, get<std::int64_t>(craft + craft_speed) + 1234567);
}
static std::uint64_t stub_target_valid(unsigned char* target) {
    note(0x76 + static_cast<std::uint64_t>(target - arena));
    if (sabotage && ++events % 211 == 0) change_a_ship();     // a write no rule of the feature expects
    if (skip_sabotage) {
        const std::uint64_t n = events++;
        if (n % 3 == 0) bump_a_craft(n);
    }
    return target[target_valid];
}
static const unsigned char* stub_target_position(unsigned char* target) { return target + target_position; }
// (difference, out): the engine compares the result with the type's range, squared.
static void stub_distance(const std::int64_t* difference, std::int64_t* out) {
    const std::int64_t dx = difference[0] / 1000, dy = difference[1] / 1000;
    *out = dx * dx + dy * dy;
}
// Only a craft in range of its target reaches this callee: the hit changes a ship.
static std::uint64_t stub_in_range(unsigned char* target) {
    note(0x1000 + static_cast<std::uint64_t>(target - arena));
    ++hits;
    change_a_ship();
    return 0;
}
static std::uint64_t stub_craft_destroy(unsigned char* craft) {
    note(0x2000 + get<std::uint32_t>(craft + craft_id));
    change_a_ship();                                          // a removal changes a ship too
    return 0;
}
static void* stub_clear(void* p, int value, std::size_t size) { return std::memset(p, value, size); }

static unsigned char* new_table(std::uint32_t capacity) {
    unsigned char* t = take(0x40);
    put<unsigned char*>(t + table_slots, take(static_cast<std::size_t>(capacity) * slot_size));
    put<std::uint32_t>(t + table_capacity, capacity);
    put<std::uint32_t>(t + 0x2c, 0xffffff);                    // an empty free list
    return t;
}
static void set_slot(unsigned char* table, std::uint32_t index, unsigned char* object) {
    put<unsigned char*>(get<unsigned char*>(table + table_slots) + index * slot_size + slot_object, object);
}

static void build_world(std::uint64_t seed, int crafts) {
    rng.seed(seed);
    arena_used = 0;
    events = 0;
    hits = 0;
    log_hash = 0xcbf29ce484222325ull;
    definitions = take(static_cast<std::size_t>(definition_count) * definition_size);
    for (int id = 0; id < definition_count; ++id)
        put<std::uint32_t>(definitions + id * definition_size + definition_flags, static_cast<std::uint32_t>(pick(0, 255)));
    ship_table = new_table(ship_count);
    for (int s = 0; s <= ship_count; ++s) {                    // the last one is the null ship, in no table
        ships[s] = take(ship_size);
        put<std::uint32_t>(ships[s] + ship_id, 0x3000000u + static_cast<std::uint32_t>(s));
        put<const void*>(ships[s] + ship_modifiers, form_world ? static_cast<const void*>(image + getter_table) : ship_vtable);
        if (form_world) put<unsigned char*>(ships[s] + ship_container, ships[s] + form_container);
        replace_container(ships[s], static_cast<int>(pick(0, 48)));
        if (s < ship_count) set_slot(ship_table, static_cast<std::uint32_t>(s), ships[s]);
    }
    for (int t = 0; t < type_count; ++t) {
        types[t] = take(type_size);
        const int wanted = static_cast<int>(pick(0, 6));
        unsigned char* list = take(static_cast<std::size_t>(wanted) * type_modifier_size + 16);
        for (int k = 0; k < wanted; ++k) put<std::int32_t>(list + type_modifier_id + k * type_modifier_size, static_cast<std::int32_t>(pick(1, 60)));
        put<unsigned char*>(types[t] + type_modifiers, list);
        put<std::int32_t>(types[t] + type_modifier_count, wanted);
        types[t][0x1188] = 1;                                  // a craft in range stops there: no attack code runs
        // Base speeds for each range of the engine's fixed-point code: one multiply, the split multiply (above
        // 0xb504f333), and a product beyond the plain division's range.
        static const std::int64_t bases[] = {30000, 250000, 4000000, 3500000000ll, 90000000000000ll, 2000000000000000ll};
        put<std::int64_t>(types[t] + type_base_speed, bases[t % 6] + pick(0, 9999));
        put<std::int64_t>(types[t] + 0x1198, pick(200000, 3000000));  // the range
    }
    for (int t = 0; t < target_count; ++t) {
        targets[t] = take(0x60);
        put<void*>(targets[t], target_vtable);
        targets[t][target_valid] = pick(0, 9) != 0;
        put<std::int64_t>(targets[t] + target_position + 8, pick(-4000000, 4000000));
        put<std::int64_t>(targets[t] + target_position + 0x10, pick(-4000000, 4000000));
        if (form_world && !(unproven_targets && t % 8 == 7))
            put<unsigned char*>(targets[t], image + (!targets[t][target_valid] ? invalid_table : t % 2 ? thunk_table : valid_table));
    }
    null_target = take(0x60);
    // Never valid in the plain world. In the form world it has a position, at the origin, and is valid on every other
    // pass (between_passes): a craft whose target is gone measures its range to it then, as the engine's update would.
    put<unsigned char*>(null_target, image + (form_world ? valid_table : null_table));
    craft_table = new_table(static_cast<std::uint32_t>(crafts) + 8);
    manager = take(0x40);
    unsigned char* ids = take(static_cast<std::size_t>(crafts) * 4 + 16);
    put<unsigned char*>(manager + manager_ids, ids);
    put<std::int32_t>(manager + manager_count, crafts);
    put<std::int32_t>(craft_table + 0x28, crafts);
    for (int i = 0; i < crafts; ++i) {
        unsigned char* craft = take(craft_size);
        const std::uint32_t id = (static_cast<std::uint32_t>(pick(1, 200)) << 24) | static_cast<std::uint32_t>(i);
        put<void*>(craft, craft_vtable);
        put<std::uint32_t>(craft + craft_id, id);
        put<void*>(craft + 0x18, craft_inner_vtable);
        const int target = static_cast<int>(pick(0, target_count - 1));
        // Every craft starts far from its target; between_passes brings a few into range.
        const std::int64_t spread = 60000000;
        put<std::int64_t>(craft + 0x30, get<std::int64_t>(targets[target] + target_position + 8) + pick(-spread, spread));
        put<std::int64_t>(craft + 0x38, get<std::int64_t>(targets[target] + target_position + 0x10) + pick(-spread, spread));
        put<std::int64_t>(craft + craft_speed, pick(0, 2) == 0 ? pick(0, 5000000) : pick(0, 60000));
        put<std::uint32_t>(craft + 0x98, pick(0, 30) == 0 ? 3u : 1u);                       // 3: no target
        put<std::uint32_t>(craft + 0x9c, pick(0, 30) == 0 ? 0xffffffffu : static_cast<std::uint32_t>(target));
        // A few craft name a ship that is gone: the engine gives them the null ship.
        put<std::uint32_t>(craft + craft_ship, pick(0, 40) == 0 ? 0x7000000u + 5u : 0x3000000u + static_cast<std::uint32_t>(pick(0, ship_count - 1)));
        put<unsigned char*>(craft + craft_type, types[pick(0, type_count - 1)]);
        set_slot(craft_table, id & slot_mask, craft);
        put<std::uint32_t>(ids + i * 4, id);
    }
    // The globals the two routines read.
    put<unsigned char*>(image + L->craft_table_global_rva, craft_table);
    put<unsigned char*>(image + L->null_craft_global_rva, take(craft_size));
    put<unsigned char*>(image + L->ship_table_global_rva, ship_table);
    put<unsigned char*>(image + L->null_ship_global_rva, ships[ship_count]);
    put<unsigned char*>(image + L->modifier_defs_global_rva, definitions);
    image[L->hit_flag_global_rva] = 0;
    put<unsigned char*>(image + external_at(update_code, 0x9b, 2), take(0x500));    // the null owner
    put<unsigned char*>(image + external_at(update_code, 0x3b9, 2), null_target);
    unsigned char* marker = take(0x40);                                              // compared with -1 after the hit run
    put<std::uint32_t>(marker + 0x20, 5);
    put<unsigned char*>(image + external_at(update_code, 0x4e4, 2), marker);
    unsigned char* registry = take(0x200);                                           // the returned craft's hangar chain
    put<unsigned char*>(registry + 0x198, take(0x100));
    put<unsigned char*>(image + external_at(manager_code, 0x116, 2), registry);
}

// What happens between two micro updates: craft die or return, ships get other modifiers, targets move.
static void between_passes(int pass) {
    const int crafts = get<std::int32_t>(manager + manager_count);
    const unsigned char* ids = get<unsigned char*>(manager + manager_ids);
    const unsigned char* slots = get<unsigned char*>(craft_table + table_slots);
    for (int i = 0; i < crafts; ++i) {
        const std::uint32_t id = get<std::uint32_t>(ids + i * 4);
        unsigned char* craft = get<unsigned char*>(slots + (id & slot_mask) * slot_size + slot_object);
        if (!craft) continue;
        // A craft that hit last pass (the engine zeroed its speed) flies off; a few die, return, or arrive at their
        // target at full speed, so most passes meet a hit or a removal somewhere along the loop, and some meet none.
        if (get<std::int64_t>(craft + craft_speed) == 0) put<std::int64_t>(craft + 0x30, get<std::int64_t>(craft + 0x30) + 500000000);
        const std::int64_t roll = pick(0, 8999);
        if (!calm && roll < 1) craft[craft_dead] = 1;
        else if (!calm && roll < 2) craft[craft_returned] = 1;
        else if (!calm && roll < 4 && get<std::uint32_t>(craft + 0x9c) < target_count) {
            const unsigned char* target = targets[get<std::uint32_t>(craft + 0x9c)];
            put<std::int64_t>(craft + 0x30, get<std::int64_t>(target + target_position + 8) + pick(-100000, 100000));
            put<std::int64_t>(craft + 0x38, get<std::int64_t>(target + target_position + 0x10) + pick(-100000, 100000));
            put<std::int64_t>(craft + craft_speed, std::int64_t{1} << 61);
        } else if (roll < 300) put<std::int64_t>(craft + 0x30, get<std::int64_t>(craft + 0x30) + pick(-200000, 200000));
    }
    if (pass % 3 == 0) {
        unsigned char* ship = ships[pick(0, ship_count)];
        replace_container(ship, static_cast<int>(pick(0, 48)));
    }
    image[L->hit_flag_global_rva] = pass % 5 == 4;             // both sides of the hit run's branch
    if (form_world) put<unsigned char*>(null_target, image + (pass % 2 ? invalid_table : valid_table));
}

static std::uint64_t world_hash() {
    std::uint64_t h = log_hash;
    const auto mix = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001b3ull; };
    const int crafts = get<std::int32_t>(manager + manager_count);
    const unsigned char* ids = get<unsigned char*>(manager + manager_ids);
    const unsigned char* slots = get<unsigned char*>(craft_table + table_slots);
    mix(static_cast<std::uint64_t>(crafts));
    mix(get<std::uint32_t>(craft_table + 0x28));
    for (int i = 0; i < crafts; ++i) {
        const std::uint32_t id = get<std::uint32_t>(ids + i * 4);
        mix(id);
        const unsigned char* craft = get<unsigned char*>(slots + (id & slot_mask) * slot_size + slot_object);
        if (!craft) continue;
        mix(get<std::uint64_t>(craft + craft_speed));
        mix(craft[craft_dead] | (craft[craft_returned] << 8));
    }
    return h;
}

using ManagerUpdate = void (*)(unsigned char* manager);
static std::vector<std::uint64_t> run_passes(std::uint64_t seed, int crafts, int count) {
    build_world(seed, crafts);
    const auto update = reinterpret_cast<ManagerUpdate>(image + L->manager.rva);
    std::vector<std::uint64_t> trace;
    for (int pass = 0; pass < count; ++pass) {
        between_passes(pass);
        update(manager);
        trace.push_back(world_hash());
    }
    return trace;
}
static void same(const std::vector<std::uint64_t>& engine, const std::vector<std::uint64_t>& feature, const char* what) {
    check(engine.size() == feature.size(), "the runs have the same number of passes");
    for (std::size_t pass = 0; pass < engine.size(); ++pass)
        if (engine[pass] != feature[pass]) {
            std::fprintf(stderr, "pass %zu differs from the engine's (%s)\n", pass, what);
            check(false, "a pass behind the hooks ends in another state than the engine's");
        }
}

static std::vector<std::string> lines;
static void keep_line(const char* line) noexcept { try { lines.emplace_back(line); } catch (...) {} }

// A fault inside the fake image names its RVA; code in the fake image has no unwind data, so a vectored handler sees it.
static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at));
    std::fflush(stderr);
    std::_Exit(1);
}

// One fixture file: `magic`, the routine count, then per routine its RVA, size, bytes and externals, into code[first...].
static void read_fixture(const char* path, const char* magic_expected, int first, int count) {
    FILE* input = std::fopen(path, "rb");
    check(input != nullptr, "open a private strike craft fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, magic_expected, 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == static_cast<std::uint32_t>(count), "fixture header");
    for (int k = first; k < first + count; ++k) {
        Code& c = code[k];
        std::uint32_t size = 0, externals = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
        c.externals.resize(externals);
        for (auto& e : c.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
                  "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 4, "usage: strike_craft_speed_test <build-id> <strike_craft_speed.bin> <strike_craft_skip.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::strike_craft_speed)) != 0, "the build offers strike_craft_speed");
    check((build->features2 & smt::bit(smt::Feature2::strike_craft_skip)) != 0, "the build offers strike_craft_skip");
    L = &build->strike_craft_speed;
    K = &build->strike_craft_skip;
    image_size = build->image_size;

    read_fixture(argv[2], "SMTSCS01", update_code, 2);
    read_fixture(argv[3], "SMTSKP01", lookup_code, 2);
    const smt::Routine* named[code_count] = {&L->update, &L->manager, &K->lookup, &K->distance};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(smt::strike_craft_speed_routines_match(image, *L), "the fake image holds the reviewed routines and runs");
    check(smt::strike_craft_skip_routines_match(image, *L, *K), "the fake image holds the reviewed lookup, distance and head run");
    check(code[lookup_code].rva == external_at(update_code, 0x391, 0) && code[distance_code].rva == external_at(update_code, 0x48f, 0) &&
              K->null_target_global_rva == external_at(update_code, 0x3b9, 2),
          "the skip's lookup, distance and null target are the update's own");

    // Every direct callee is a trap, except the ones the model world answers.
    const std::uint64_t target_lookup = external_at(update_code, 0x391, 0), distance = external_at(update_code, 0x48f, 0),
                        in_range = external_at(update_code, 0x4ee, 0), engine_pass = external_at(manager_code, 0x40, 0),
                        hangar = external_at(manager_code, 0x111, 0), registry_remove = external_at(manager_code, 0x12e, 0),
                        clear = external_at(manager_code, 0x1e9, 0);
    std::vector<std::uint64_t> stubbed;
    for (const auto& c : code)
        for (const auto& e : c.externals) {
            if (e.kind > 1 || e.target == L->update.rva) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            const void* function = e.target == target_lookup ? reinterpret_cast<const void*>(&stub_target)
                                 : e.target == distance ? reinterpret_cast<const void*>(&stub_distance)
                                 : e.target == in_range ? reinterpret_cast<const void*>(&stub_in_range)
                                 : e.target == clear ? reinterpret_cast<const void*>(&stub_clear)
                                 : e.target == engine_pass || e.target == hangar || e.target == registry_remove
                                       ? reinterpret_cast<const void*>(&stub_zero)
                                 : reinterpret_cast<const void*>(&stub_trap);
            if (e.target == in_range) place_stub_keeping_r9(e.target, function);
            else place_stub(e.target, function);
        }
    for (auto& slot : ship_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    ship_vtable[modifiers_getter_slot / 8] = reinterpret_cast<void*>(&stub_container);
    for (auto& slot : craft_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    craft_vtable[0] = reinterpret_cast<void*>(&stub_zero);
    craft_vtable[2] = reinterpret_cast<void*>(&stub_craft_destroy);
    for (auto& slot : craft_inner_vtable) slot = reinterpret_cast<void*>(&stub_zero);
    for (auto& slot : target_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    target_vtable[1] = reinterpret_cast<void*>(&stub_target_position);
    target_vtable[0x78 / 8] = reinterpret_cast<void*>(&stub_target_valid);
    place_forms();
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    // The speed itself, on values worked by hand: no modifiers gives the base speed; modifiers summing to almost -1
    // meet the least divisor (a twentieth), so the speed is twenty times the base.
    {
        build_world(1, 16);
        unsigned char* plain = new_container(0);
        unsigned char* type = take(type_size);
        put<unsigned char*>(type + type_modifiers, take(type_modifier_size * 2));
        put<std::int64_t>(type + type_base_speed, 70000);
        std::int64_t speed = 0;
        check(smt::strike_craft_top_speed(plain, type, definitions, speed) && speed == 70000, "no modifiers: the base speed");
        unsigned char* slowed = new_container(1);
        put<std::int32_t>(get<unsigned char*>(slowed + container_ids), 7);
        put<std::int64_t>(get<unsigned char*>(slowed + container_values), -99999);
        put<std::uint32_t>(definitions + 7 * definition_size + definition_flags, 0);
        put<std::int32_t>(type + type_modifier_count, 1);
        put<std::int32_t>(get<unsigned char*>(type + type_modifiers) + type_modifier_id, 7);
        check(smt::strike_craft_top_speed(slowed, type, definitions, speed) && speed == 70000 * 20, "the least divisor: twenty times the base");
    }

    constexpr std::uint64_t seed = 0xb75;
    constexpr int crafts = 6000, passes = 160;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);

    // 1. The engine alone.
    const std::vector<std::uint64_t> engine = run_passes(seed, crafts, passes);
    const int left = get<std::int32_t>(manager + manager_count);
    check(left < crafts && left > 4000 && events > 0 && hits > 0, "the engine's passes remove craft and meet craft in range");
    harsh = false;
    const std::vector<std::uint64_t> engine_mild = run_passes(seed, crafts, passes);
    check(get<std::int32_t>(manager + manager_count) < crafts && hits > 0 && events > 0,
          "the mild world's passes remove craft and meet craft in range");
    harsh = true;
    check(engine_mild != engine, "the two worlds give the engine different passes");
    const std::vector<std::uint64_t> engine_small = run_passes(seed + 1, 200, 40);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_passes(seed, crafts, passes);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own passes");
    // The form world, for strike_craft_skip; then with every eighth target the test's own code, writing a craft's speed.
    form_world = true;
    const std::vector<std::uint64_t> engine_form = run_passes(seed, crafts, passes);
    check(hits > 0 && get<std::int32_t>(manager + manager_count) < crafts, "the form world's passes meet craft in range and remove craft");
    unproven_targets = skip_sabotage = true;
    const std::vector<std::uint64_t> engine_unproven = run_passes(seed, crafts, passes);
    unproven_targets = skip_sabotage = false;
    calm = true;
    const std::vector<std::uint64_t> engine_calm = run_passes(seed, crafts, passes);
    calm = false;
    form_world = false;
    check(engine_unproven != engine_form, "the unproven targets' writes change the engine's own passes");

    // 2. The feature's five runs.
    smt::configure_strike_craft_speed(image, *L);
    smt::MidHookSpec specs[smt::strike_craft_speed_runs];
    smt::MidHook hooks[smt::strike_craft_speed_runs];
    check(smt::strike_craft_speed_specs(image, *L, specs) == smt::strike_craft_speed_runs, "five runs");
    check(smt::prepare_mid_hooks(specs, smt::strike_craft_speed_runs, hooks), "prepare the runs");
    check(smt::apply_mid_hooks(hooks, smt::strike_craft_speed_runs), "write the runs");
    check(smt::strike_craft_speed_serves_after_hit(), "the table is served after a hit from the start");

    // The mild world, serving every pass, after a hit too: a ship changed by a hit has a new container, so its craft
    // have no usable entry and the engine computes their speeds.
    harsh = false;
    smt::reset_strike_craft_speed_for_tests(0, 0);
    same(engine_mild, run_passes(seed, crafts, passes), "serving after a hit");
    harsh = true;
    smt::StrikeCraftSpeedTotals t = smt::strike_craft_speed_totals();
    check(t.passes == passes && t.served > static_cast<std::uint64_t>(passes) * 100, "the workers computed every pass and the update took its speeds from the table");
    check(t.served_after_hit > static_cast<std::uint64_t>(passes) * 100, "after a hit or a removal the update still takes its speeds from the table");
    check(t.same_after_hit > 0 && t.same_after_hit * (smt::strike_recheck_every - 1) <= t.served_after_hit &&
              (t.same_after_hit + passes) * (smt::strike_recheck_every - 1) >= t.served_after_hit,
          "after a hit one craft in strike_recheck_every is the engine's, compared with the table");
    check(t.no_entry > 0, "a craft whose ship got a new container after the workers ran has no usable entry");
    check(t.stale_after_hit == 0 && smt::strike_craft_speed_serves_after_hit(),
          "a ship's new container is not a speed that differed: the table is still served after a hit");
    check(t.mismatches == 0 && smt::strike_craft_speed_active(), "no speed differed before a hit");
    std::printf("mild world: %llu speeds from the table, %llu of them after a hit, %llu rechecked there by the engine, "
                "%llu without a usable entry\n", static_cast<unsigned long long>(t.served), static_cast<unsigned long long>(t.served_after_hit),
                static_cast<unsigned long long>(t.same_after_hit), static_cast<unsigned long long>(t.no_entry));

    // The mild world again with the offload framework's lean passes on: the workers write the table's entries, and the
    // update takes the same speeds.
    {
        const std::uint64_t served_plain = t.served;
        smt::set_offload_lean(true);
        harsh = false;
        smt::reset_strike_craft_speed_for_tests(0, 0);
        const std::uint64_t lean_before = smt::offload_lean_totals().items;
        same(engine_mild, run_passes(seed, crafts, passes), "serving after a hit, lean");
        harsh = true;
        t = smt::strike_craft_speed_totals();
        check(t.passes == passes && t.served == served_plain && t.mismatches == 0 && smt::strike_craft_speed_active(),
              "with the workers applying, the update takes the same speeds from the table");
        check(smt::offload_lean_totals().items > lean_before, "the workers applied the craft's entries");
        smt::set_offload_lean(false);
    }

    // The harsh world under the strict rule: from the first hit or removal the rest of the pass is the engine's.
    smt::reset_strike_craft_speed_for_tests(0, 0, false);
    same(engine, run_passes(seed, crafts, passes), "serving, the strict rule");
    t = smt::strike_craft_speed_totals();
    check(t.served > static_cast<std::uint64_t>(passes) * 100 && t.served_after_hit == 0, "under the strict rule nothing is served after a hit");
    check(t.stale_after_hit > 0, "after a hit the harsh world's table really is stale: the engine's speed differs from it");
    check(t.mismatches == 0 && smt::strike_craft_speed_active(), "no speed differed before a hit");

    // The harsh world served after a hit: the recheck sees a speed differ and brings the strict rule back.
    lines.clear();
    smt::reset_strike_craft_speed_for_tests(0, 0);
    run_passes(seed, crafts, passes);
    t = smt::strike_craft_speed_totals();
    check(t.stale_after_hit > 0 && !smt::strike_craft_speed_serves_after_hit(), "a speed that differs after a hit ends the serving after a hit");
    check(t.mismatches == 0 && smt::strike_craft_speed_active(), "a difference after a hit does not end the feature");
    bool strict_logged = false;
    for (const std::string& line : lines) strict_logged |= line.find("offload strike_craft_speed: a speed differed after a hit") != std::string::npos;
    check(strict_logged, "the return to the strict rule is logged");
    const std::uint64_t after_hit_before = t.served_after_hit, served_strict = t.served;
    same(engine, run_passes(seed, crafts, passes), "after a speed differed after a hit");
    t = smt::strike_craft_speed_totals();
    check(t.served_after_hit == after_hit_before && t.served > served_strict, "once a speed differed after a hit, only speeds before a hit are served");
    std::printf("harsh world: the strict rule came back after %llu speeds served after a hit\n", static_cast<unsigned long long>(after_hit_before));

    // Every pass engine-checked: nothing served, every engine speed compared.
    smt::reset_strike_craft_speed_for_tests(1u << 30, 0);
    same(engine, run_passes(seed, crafts, passes), "engine-checked");
    t = smt::strike_craft_speed_totals();
    check(t.served == 0 && t.engine_checked > static_cast<std::uint64_t>(passes) * 100, "an engine-checked pass serves nothing and compares every speed");
    check(t.mismatches == 0 && smt::strike_craft_speed_active(), "the workers' speeds equal the engine's on every range of its arithmetic");

    // Too few craft: the pass is the engine's.
    smt::reset_strike_craft_speed_for_tests(0, 0);
    same(engine_small, run_passes(seed + 1, 200, 40), "too few craft");
    t = smt::strike_craft_speed_totals();
    check(t.passes == 0 && t.passes_declined == 40 && t.served == 0, "a pass below the fork's minimum is handed back");

    // Sabotage, checked on the first passes as in the game: the check sees it, the feature ends, the game is the engine's.
    sabotage = true;
    lines.clear();
    smt::reset_strike_craft_speed_for_tests(smt::strike_check_first, smt::strike_check_every, false);
    same(engine_sabotaged, run_passes(seed, crafts, passes), "sabotaged");
    t = smt::strike_craft_speed_totals();
    check(t.mismatches > 0 && !smt::strike_craft_speed_active(), "a write no rule expects is seen by the check and ends the feature");
    bool logged = false;
    for (const std::string& line : lines) logged |= line.find("offload strike_craft_speed: failed") != std::string::npos;
    check(logged, "the end is logged");
    const std::uint64_t served_before = t.served;
    same(engine_sabotaged, run_passes(seed, crafts, passes), "after the feature ended");
    check(smt::strike_craft_speed_totals().served == served_before, "an ended feature serves nothing");
    sabotage = false;

    // 3. strike_craft_skip: its run at the manager's loop head beside the five, the speed under the strict rule.
    smt::configure_strike_craft_skip(image, image_size, *K);
    smt::MidHookSpec skip_specs[smt::strike_craft_skip_runs];
    smt::MidHook skip_hooks[smt::strike_craft_skip_runs];
    check(smt::strike_craft_skip_specs(image, *K, skip_specs) == smt::strike_craft_skip_runs, "one run");
    check(smt::prepare_mid_hooks(skip_specs, smt::strike_craft_skip_runs, skip_hooks), "prepare the head run");
    check(smt::apply_mid_hooks(skip_hooks, smt::strike_craft_skip_runs), "write the head run");

    // The plain world: the getters and targets are the test's own functions, so no craft is decided.
    smt::reset_strike_craft_speed_for_tests(0, 0, false);
    same(engine, run_passes(seed, crafts, passes), "the skip in the plain world");
    smt::StrikeCraftSkipTotals k = smt::strike_craft_skip_totals();
    check(k.passes == passes && k.unknown > 0 && k.skipped == 0 && k.idle_checked == 0, "code the workers cannot prove is never skipped");

    // The form world: idle craft skipped; from a pass's first update or removal by the engine, the rest is the engine's.
    form_world = true;
    smt::reset_strike_craft_speed_for_tests(0, 0, false);
    same(engine_form, run_passes(seed, crafts, passes), "the skip in the form world");
    k = smt::strike_craft_skip_totals();
    check(k.skipped > static_cast<std::uint64_t>(passes) * 100, "idle craft are skipped");
    check(k.busy > 0 && k.unknown > 0 && k.after_engine > 0, "craft in range, removed craft and the rest of their pass are the engine's");
    check(k.mismatches == 0 && smt::strike_craft_skip_active(), "nothing differed");
    std::printf("form world: %llu craft skipped; the engine's: %llu in range, %llu undecided, %llu after the pass's first engine update\n",
                static_cast<unsigned long long>(k.skipped), static_cast<unsigned long long>(k.busy),
                static_cast<unsigned long long>(k.unknown), static_cast<unsigned long long>(k.after_engine));

    // Every pass engine-checked: nothing skipped, and every decided update does what its decision says.
    smt::reset_strike_craft_speed_for_tests(1u << 30, 0, false);
    same(engine_form, run_passes(seed, crafts, passes), "the skip engine-checked");
    k = smt::strike_craft_skip_totals();
    check(k.mismatches == 0 && smt::strike_craft_skip_active(), "every decision equals the engine's update");
    check(k.skipped == 0 && k.idle_checked > static_cast<std::uint64_t>(passes) * 100 && k.busy_checked > 0,
          "an engine-checked pass skips nothing and compares idle and busy updates with their decisions");

    // Unproven targets whose validity writes the speed of another craft: the first such update ends the pass's skipping,
    // so no craft is skipped on a decision that write made stale.
    unproven_targets = skip_sabotage = true;
    smt::reset_strike_craft_speed_for_tests(0, 0, false);
    same(engine_unproven, run_passes(seed, crafts, passes), "the skip with unproven targets");
    k = smt::strike_craft_skip_totals();
    check(k.skipped > 0 && k.unknown > 0 && k.after_engine > k.skipped && k.mismatches == 0,
          "craft before a pass's first unproven target are skipped, and the rest of the pass is the engine's");
    unproven_targets = skip_sabotage = false;

    // A calm world, where no craft dies, returns or arrives between passes: a pass whose craft are all idle is skipped
    // whole, its new speeds stored in one loop; a pass with a craft in range goes craft by craft.
    calm = true;
    smt::reset_strike_craft_speed_for_tests(0, 0, false);
    same(engine_calm, run_passes(seed, crafts, passes), "the skip in a calm world");
    k = smt::strike_craft_skip_totals();
    check(k.mismatches == 0 && smt::strike_craft_skip_active(), "nothing differed in the calm world");
    check(k.whole_passes > 0 && k.whole_passes < k.passes, "passes whose craft are all idle are skipped whole, the others are not");
    std::printf("calm world: %llu of %llu passes skipped whole, %llu craft skipped\n", static_cast<unsigned long long>(k.whole_passes),
                static_cast<unsigned long long>(k.passes), static_cast<unsigned long long>(k.skipped));
    // The same calm world with the lean passes on: the workers write each craft's entry and decision and raise the flag
    // for a craft that is not idle; the passes equal the engine's, and the same passes are skipped whole.
    {
        const std::uint64_t whole_plain = k.whole_passes, skipped_plain = k.skipped;
        smt::set_offload_lean(true);
        smt::reset_strike_craft_speed_for_tests(0, 0, false);
        const std::uint64_t lean_before = smt::offload_lean_totals().items;
        same(engine_calm, run_passes(seed, crafts, passes), "the skip in a calm world, lean");
        k = smt::strike_craft_skip_totals();
        check(k.mismatches == 0 && smt::strike_craft_skip_active() && k.whole_passes == whole_plain && k.skipped == skipped_plain,
              "with the workers applying, the same craft and passes are skipped and nothing differed");
        check(smt::offload_lean_totals().items > lean_before, "the workers applied the craft's decisions");
        smt::set_offload_lean(false);
    }
    smt::reset_strike_craft_speed_for_tests(1u << 30, 0, false);
    same(engine_calm, run_passes(seed, crafts, passes), "the skip engine-checked in a calm world");
    k = smt::strike_craft_skip_totals();
    check(k.mismatches == 0 && smt::strike_craft_skip_active(), "every decision equals the engine's update in the calm world");
    check(k.whole_passes == 0 && k.skipped == 0 && k.idle_checked > 0, "an engine-checked pass is never skipped whole");
    calm = false;
    form_world = false;

    // Too few craft: the pass is the engine's, and nothing is decided.
    smt::reset_strike_craft_speed_for_tests(0, 0, false);
    same(engine_small, run_passes(seed + 1, 200, 40), "the skip with too few craft");
    k = smt::strike_craft_skip_totals();
    check(k.passes == 0 && k.skipped == 0, "a pass below the fork's minimum decides nothing");

    // 4. The runs restored: the engine's bytes again.
    check(smt::apply_mid_hooks(skip_hooks, smt::strike_craft_skip_runs, true), "restore the head run");
    check(std::memcmp(image + K->head.site, K->head.original, K->head.length) == 0, "the head run holds its original bytes again");
    check(smt::apply_mid_hooks(hooks, smt::strike_craft_speed_runs, true), "restore the runs");
    for (const smt::MidSite* run : {&L->prepare, &L->end, &L->serve, &L->check, &L->hit})
        check(std::memcmp(image + run->site, run->original, run->length) == 0, "a run holds its original bytes again");
    same(engine, run_passes(seed, crafts, passes), "restored");
    std::printf("PASS strike_craft_speed and strike_craft_skip: %d craft, %d passes, %d left; game was not launched\n", crafts, passes, left);
    return 0;
}
