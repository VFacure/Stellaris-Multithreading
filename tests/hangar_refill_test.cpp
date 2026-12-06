// Feature hangar_refill (second word, bit 60, on ship_step_skip): the micro update, the per-ship step, the hangar update
// and its capacity, extracted from the installed executable and run for real at their own RVAs in a fake image, over a
// model world: ships with component groups, weapons and hangars (each hangar with its type), the ships' modifier lists,
// the ship table the update looks a hangar's ship up in, fleets with their combat parts and the game rules. The test
// enters the micro update at its per-ship loop, as tests/ship_step_skip_test.cpp does, so the engine's own loop, step
// and hangar update run, alone and behind ship_step_skip's two runs with the refill armed. The update's launch of a
// craft (in combat only) is a stub that logs; it also changes the world the way the engine could inside the loop: now
// and then it puts the fleet of a ship further down the list into combat, and, in the sabotage runs only, it changes
// the refill rate of a ship further down that is out of combat and has hangars, which no rule of the feature expects.
//
// The same seeded world runs the same passes with the engine alone and behind the feature. After every pass every
// ship's counter and flags, every weapon's and hangar's fields and the stubs' call log must be the same:
//   - refilling on every pass; with every refill pass engine-checked; with every walk engine-checked;
//   - under sabotage: checked as in the game, the check sees the difference, ends the refill with a log line (the skip
//     goes on), and the passes still equal the engine's; unchecked, the passes differ.
// Usage: hangar_refill_test.exe <build-id> <hangar_refill.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
#include "ship_step_skip.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::ship_step_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { micro_code, step_code, update_code, capacity_code, code_count };

static const smt::ShipStepSkipLayout* L = nullptr;
static const smt::HangarRefillLayout* H = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000, trampoline = 0x3000, exit_code = 0x3040;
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
static std::uint64_t external_at(int routine, std::uint32_t offset, std::uint32_t kind) {
    for (const auto& e : code[routine].externals)
        if (e.offset == offset && (kind == 2 ? e.kind == 2 : e.kind <= 1)) return e.target;
    check(false, "the routine has the external the test names");
    return 0;
}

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

// The model's layouts: the micro loop's and the step's as in tests/ship_step_skip_test.cpp; the update's from its
// instructions (tools/hangar_refill.py's reviewed lines and the update's own reads).
constexpr std::size_t ship_size = 0xc00, fleet_size = 0x1400, combat_size = 0x400, group_size = 0x80, weapon_size = 0xc0,
                      hangar_bytes = 0x40, type_size = 0x1200, part_size = 0x100;
constexpr std::size_t group_weapons = 0x58, group_weapon_count = 0x64;
constexpr std::size_t weapon_fired = 0xb9, weapon_target_kind = 0xb0, weapon_hit = 0xb8;
constexpr std::size_t hangar_type = 8, hangar_part = 0x18, part_ship_id = 0x80;
constexpr std::size_t type_base = 0x1170, type_rate = 0x1178, type_progress = 0x1180;
constexpr std::size_t ship_id = 0x18, ship_modifiers = 0x40, ship_modifier_list = 0x48;   // +0x48: the model's own
constexpr std::size_t list_keys = 0x10, list_count = 0x1c, list_values = 0x38;
constexpr std::size_t rules_flags_rate = 0x133f8, rules_flags_a = 0x134a8, rules_floor = 0x13550, rules_flags_b = 0x13558;
constexpr std::int32_t modifier_rate = 0x1bf, modifier_capacity = 0x1c1, modifier_capacity_add = 0x1c0;
constexpr std::size_t ship_active = 0xb80, ship_index = 0xb88, fleet_alive = 0x1300;  // the model's own fields
constexpr int max_ships = 4000, max_fleets = 400;
static std::mt19937_64 rng;
static unsigned char *fleet_table = nullptr, *null_fleet = nullptr, *game_state = nullptr, *ship_list = nullptr;
static unsigned char *ship_table = nullptr, *null_ship = nullptr, *rules = nullptr;
static unsigned char *ships[max_ships], *fleets[max_fleets];
static int ship_count = 0, fleet_count = 0;
static void* ship_kind_vtable[32];
static void* fleet_kind_vtable[32];
static void* modifier_vtable[32];
static bool sabotage = false;
static std::uint64_t log_hash = 0, world_changes = 0, launches = 0, sabotaged = 0;
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static unsigned char* new_combat(bool in) {
    unsigned char* c = take(combat_size);
    put<std::int32_t>(c + combat_participants, in ? static_cast<std::int32_t>(pick(1, 9)) : 0);
    return c;
}
static void set_combat(unsigned char* fleet, bool in) {
    put<std::int32_t>(get<unsigned char*>(fleet + fleet_combat) + combat_participants, in ? 3 : 0);
    put<std::int32_t>(fleet + fleet_engaged, in ? 1 : 0);
}
static unsigned char* fleet_of_ship(const unsigned char* ship) {
    const std::uint32_t id = get<std::uint32_t>(ship + ship_fleet_id);
    const std::uint32_t index = id & slot_mask;
    if (index >= get<std::uint32_t>(fleet_table + table_capacity)) return null_fleet;
    unsigned char* f = get<unsigned char*>(get<unsigned char*>(fleet_table + table_slots) + index * slot_size + slot_object);
    return f && get<std::uint32_t>(f + fleet_id) == id ? f : null_fleet;
}

// A ship's modifier list: the refill rate always, the capacity's two now and then.
static unsigned char* new_modifiers() {
    unsigned char* list = take(0x60);
    std::int32_t* keys = reinterpret_cast<std::int32_t*>(take(16));
    unsigned char* values = take(64);
    int n = 0;
    keys[n] = 0x11; put<std::int64_t>(values + n * 16, pick(-50000, 50000)); ++n;
    keys[n] = modifier_rate; put<std::int64_t>(values + n * 16, pick(0, 3) == 0 ? pick(-120000, -1) : pick(0, 200000)); ++n;
    if (pick(0, 2) == 0) { keys[n] = modifier_capacity; put<std::int64_t>(values + n * 16, pick(0, 150000)); ++n; }
    if (pick(0, 3) == 0) { keys[n] = modifier_capacity_add; put<std::int64_t>(values + n * 16, pick(0, 3) * 100000); ++n; }
    put<std::int32_t*>(list + list_keys, keys);
    put<std::int32_t>(list + list_count, n);
    put<unsigned char*>(list + list_values, values);
    return list;
}

static void build_world(std::uint64_t seed, int count) {
    rng.seed(seed);
    arena_used = 0;
    log_hash = 0xcbf29ce484222325ull;
    world_changes = launches = sabotaged = 0;
    ship_count = count;
    fleet_count = count / 10 + 1;
    check(fleet_count <= max_fleets && ship_count <= max_ships, "the model fits");
    game_state = take(0x400);
    rules = take(rules_flags_b + 16);
    put<std::uint32_t>(rules + rules_flags_rate, (seed & 1) ? 0x20u : 0u);
    put<std::uint32_t>(rules + rules_flags_a, (seed & 2) ? 0x20u : 0u);
    put<std::uint32_t>(rules + rules_flags_b, (seed & 4) ? 0x20u : 0u);
    put<std::int64_t>(rules + rules_floor, 20000);
    fleet_table = take(0x40);
    unsigned char* slots = take(static_cast<std::size_t>(fleet_count + 8) * slot_size);
    put<unsigned char*>(fleet_table + table_slots, slots);
    put<std::uint32_t>(fleet_table + table_capacity, static_cast<std::uint32_t>(fleet_count + 8));
    for (int f = 0; f < fleet_count; ++f) {
        unsigned char* fleet = fleets[f] = take(fleet_size);
        put<void**>(fleet + fleet_kind, fleet_kind_vtable);
        put<std::uint32_t>(fleet + fleet_id, static_cast<std::uint32_t>(f) | (static_cast<std::uint32_t>(pick(1, 200)) << 24));
        const int combat = static_cast<int>(pick(0, 9));
        put<unsigned char*>(fleet + fleet_combat, new_combat(combat <= 1 || combat == 3));
        put<std::int32_t>(fleet + fleet_engaged, combat <= 2 ? 1 : 0);
        fleet[fleet_alive] = pick(0, 19) != 0;
        put<unsigned char*>(slots + static_cast<std::size_t>(f) * slot_size + slot_object, fleet);
    }
    null_fleet = take(fleet_size);
    put<void**>(null_fleet + fleet_kind, fleet_kind_vtable);
    put<unsigned char*>(null_fleet + fleet_combat, new_combat(false));
    null_fleet[fleet_alive] = 1;
    // The ship table the update looks a hangar's ship up in; slot i holds ship i.
    ship_table = take(0x40);
    unsigned char* ship_slots = take(static_cast<std::size_t>(count + 8) * slot_size);
    put<unsigned char*>(ship_table + table_slots, ship_slots);
    put<std::uint32_t>(ship_table + table_capacity, static_cast<std::uint32_t>(count + 8));
    null_ship = take(ship_size);
    put<void**>(null_ship + ship_modifiers, modifier_vtable);
    put<unsigned char*>(null_ship + ship_modifier_list, new_modifiers());
    unsigned char* types[6];
    for (unsigned char*& type : types) {
        type = take(type_size);
        put<std::int32_t>(type + type_base, static_cast<std::int32_t>(pick(1, 8)));
        put<std::int64_t>(type + type_rate, pick(1000, 90000));
        put<std::int64_t>(type + type_progress, pick(50000, 400000));
    }
    ship_list = take(static_cast<std::size_t>(count) * 8);
    for (int s = 0; s < count; ++s) {
        unsigned char* ship = ships[s] = take(ship_size);
        put<void**>(ship + ship_kind, ship_kind_vtable);
        put<std::uint64_t>(ship + ship_index, static_cast<std::uint64_t>(s));
        const std::uint32_t id = static_cast<std::uint32_t>(s) | (static_cast<std::uint32_t>(pick(1, 90)) << 24);
        put<std::uint32_t>(ship + ship_id, id);
        put<unsigned char*>(ship_slots + static_cast<std::size_t>(s) * slot_size + slot_object, ship);
        put<void**>(ship + ship_modifiers, modifier_vtable);
        put<unsigned char*>(ship + ship_modifier_list, new_modifiers());
        const int f = static_cast<int>(pick(0, fleet_count - 1));
        const std::uint32_t fid = get<std::uint32_t>(fleets[f] + fleet_id);
        put<std::uint32_t>(ship + ship_fleet_id, pick(0, 29) == 0 ? fid ^ 0x01000000u : fid);
        ship[ship_active] = pick(0, 14) != 0;
        put<std::uint32_t>(ship + ship_flags, static_cast<std::uint32_t>(pick(0, 9) == 0 ? 0x20 : 0) |
                                              static_cast<std::uint32_t>(pick(0, 9) == 0 ? 0x100 : 0) |
                                              static_cast<std::uint32_t>(pick(0, 1) ? 0x4 : 0));
        put<std::int32_t>(ship + ship_counter, static_cast<std::int32_t>(pick(-1, 3)));
        const bool carrier = pick(0, 2) == 0;
        const int groups = static_cast<int>(pick(0, 3));
        unsigned char* list = groups ? take(static_cast<std::size_t>(groups) * 8) : nullptr;
        for (int g = 0; g < groups; ++g) {
            unsigned char* group = take(group_size);
            put<unsigned char*>(list + g * 8, group);
            const int weapons = static_cast<int>(pick(0, 3));
            unsigned char* wl = weapons ? take(static_cast<std::size_t>(weapons) * 8) : nullptr;
            for (int w = 0; w < weapons; ++w) {
                unsigned char* weapon = take(weapon_size);
                put<unsigned char*>(wl + w * 8, weapon);
                weapon[weapon_fired] = pick(0, 1) ? 1 : 0;
                put<std::uint32_t>(weapon + weapon_target_kind, 3);
                weapon[weapon_hit] = 0;
                put<std::uint64_t>(weapon + 0x98, static_cast<std::uint64_t>(pick(1, 1 << 30)));
                put<std::uint64_t>(weapon + 0xa0, static_cast<std::uint64_t>(pick(1, 1 << 30)));
            }
            put<unsigned char*>(group + group_weapons, wl);
            put<std::int32_t>(group + group_weapon_count, weapons);
            // Carriers: one to three hangars a group (three groups of three is more than an entry holds).
            const int hangars = carrier ? static_cast<int>(pick(1, 3)) : 0;
            unsigned char* hl = take(4 * 8);
            for (int h = 0; h < hangars; ++h) {
                unsigned char* hangar = take(hangar_bytes);
                unsigned char* part = take(part_size);
                put<std::uint32_t>(part + part_ship_id, pick(0, 39) == 0 ? id ^ 0x01000000u : id);   // now and then stale
                unsigned char* type = types[pick(0, 5)];
                put<unsigned char*>(hangar + hangar_type, type);
                put<unsigned char*>(hangar + hangar_part, part);
                const std::int64_t capacity = static_cast<std::int64_t>(get<std::int32_t>(type + type_base)) * 100000;
                const int fill = static_cast<int>(pick(0, 3));   // empty, partly full, full, over capacity
                put<std::int64_t>(hangar + hangar_stock, fill == 0 ? 0 : fill == 1 ? pick(0, capacity) : fill == 2 ? capacity
                                                                     : capacity + pick(1, 300000));
                put<std::int64_t>(hangar + hangar_progress, pick(0, 1) ? get<std::int64_t>(type + type_progress) : pick(0, 400000));
                put<unsigned char*>(hl + h * 8, hangar);
            }
            put<unsigned char*>(group + group_hangars, hl);
            put<std::int32_t>(group + group_hangar_count, hangars);
        }
        put<unsigned char*>(ship + ship_groups, list);
        put<std::int32_t>(ship + ship_group_count, groups);
        put<unsigned char*>(ship_list + s * 8, ship);
    }
    // The loop's last ship is a carrier out of combat on every pass (the null fleet, active, no flags), so on an
    // engine-checked pass the last step beside a refill ends the pass: its compare must not reach the next pass.
    {
        unsigned char* last = ships[count - 1];
        put<std::uint32_t>(last + ship_fleet_id, get<std::uint32_t>(fleets[0] + fleet_id) ^ 0x01000000u);
        last[ship_active] = 1;
        put<std::uint32_t>(last + ship_flags, 0);
        unsigned char* list = take(8);
        unsigned char* group = take(group_size);
        unsigned char* hl = take(4 * 8);
        for (int h = 0; h < 2; ++h) {
            unsigned char* hangar = take(hangar_bytes);
            unsigned char* part = take(part_size);
            put<std::uint32_t>(part + part_ship_id, get<std::uint32_t>(last + ship_id));
            put<unsigned char*>(hangar + hangar_type, types[h]);
            put<unsigned char*>(hangar + hangar_part, part);
            put<unsigned char*>(hl + h * 8, hangar);
        }
        put<unsigned char*>(group + group_hangars, hl);
        put<std::int32_t>(group + group_hangar_count, 2);
        put<unsigned char*>(list, group);
        put<unsigned char*>(last + ship_groups, list);
        put<std::int32_t>(last + ship_group_count, 1);
    }
    put<unsigned char*>(image + L->ship_list_global_rva, ship_list);
    put<std::int32_t>(image + L->ship_count_global_rva, count);
    put<unsigned char*>(image + L->fleet_table_global_rva, fleet_table);
    put<unsigned char*>(image + L->null_fleet_global_rva, null_fleet);
    put<unsigned char*>(image + external_at(update_code, 0x17, 2), ship_table);
    put<unsigned char*>(image + external_at(update_code, 0x58, 2), null_ship);
    put<unsigned char*>(image + external_at(update_code, 0xb7, 2), rules);
    put<std::int64_t>(image + external_at(update_code, 0x2bb, 2), 300000);
}

static void between_passes(int pass) {
    // Craft come back between micro updates: every hangar's stock and launch progress drop a little.
    for (int s = 0; s < ship_count; ++s) {
        const unsigned char* ship = ships[s];
        for (int g = 0; g < get<std::int32_t>(ship + ship_group_count); ++g) {
            const unsigned char* group = get<unsigned char*>(get<unsigned char*>(ship + ship_groups) + g * 8);
            for (int h = 0; h < get<std::int32_t>(group + group_hangar_count); ++h) {
                unsigned char* hangar = get<unsigned char*>(get<unsigned char*>(group + group_hangars) + h * 8);
                put<std::int64_t>(hangar + hangar_stock, get<std::int64_t>(hangar + hangar_stock) * 7 / 8);
                put<std::int64_t>(hangar + hangar_progress, get<std::int64_t>(hangar + hangar_progress) * 7 / 8);
            }
        }
    }
    for (int k = 0; k < fleet_count / 4; ++k) {
        unsigned char* fleet = fleets[(pass * 13 + k * 31) % fleet_count];
        set_combat(fleet, (pass + k) % 3 == 0);
    }
    for (int k = 0; k < 40; ++k) {
        unsigned char* ship = ships[(pass * 97 + k * 61) % ship_count];
        const int groups = get<std::int32_t>(ship + ship_group_count);
        for (int g = 0; g < groups; ++g) {
            unsigned char* group = get<unsigned char*>(get<unsigned char*>(ship + ship_groups) + g * 8);
            for (int w = 0; w < get<std::int32_t>(group + group_weapon_count); ++w)
                get<unsigned char*>(get<unsigned char*>(group + group_weapons) + w * 8)[weapon_fired] = 1;
            for (int h = 0; h < get<std::int32_t>(group + group_hangar_count); ++h) {   // craft come back: hangars drain
                unsigned char* hangar = get<unsigned char*>(get<unsigned char*>(group + group_hangars) + h * 8);
                put<std::int64_t>(hangar + hangar_stock, get<std::int64_t>(hangar + hangar_stock) / 2);
            }
        }
    }
}

// micro_prefetch's read-ahead in the ship loop: every address it asks for, in order, and, while `marking`, each ship
// the loop asks whether it is alive (the ship's address plus one).
static std::vector<const unsigned char*> seen;
static bool marking = false;
static void see(const unsigned char* address) noexcept { try { seen.push_back(address); } catch (...) {} }

// ---- the stubs -----------------------------------------------------------------------------------------------------
static bool stub_fleet_alive(const unsigned char* kind) { return (kind - fleet_kind)[fleet_alive] != 0; }
static bool stub_ship_active(const unsigned char* kind) {
    if (marking) see(kind - ship_kind + 1);
    return (kind - ship_kind)[ship_active] != 0;
}
static bool stub_frame_due(const unsigned char* state, int) { note(state == game_state ? 0x11 : 0x12); return true; }
static void stub_frame() { note(0x13); }
static void stub_weapon_copy(unsigned char* to, const unsigned char* from) {
    note(reinterpret_cast<std::uintptr_t>(to) - reinterpret_cast<std::uintptr_t>(arena));
    std::memcpy(to, from, 16);
}
// The ship's modifier list, by the ship's container (the getter at vtable +0x90 of ship+0x40); any thread.
static const unsigned char* stub_modifiers(const unsigned char* container) {
    return get<const unsigned char*>(container - ship_modifiers + ship_modifier_list);
}
// A craft launched (in combat only): logged. Every fifth launch puts the fleet of a ship further down into combat;
// under sabotage every third changes the refill rate of a ship further down that is out of combat with hangars.
static void stub_launch(unsigned char* manager, const unsigned char* ship, const unsigned char* hangar) {
    note(reinterpret_cast<std::uintptr_t>(hangar) - reinterpret_cast<std::uintptr_t>(arena));
    note(reinterpret_cast<std::uintptr_t>(manager) & 0xfff);
    const std::uint64_t s = get<std::uint64_t>(ship + ship_index);
    const std::uint64_t n = ++launches;
    if (n % 5 == 0) {
        unsigned char* fleet = fleet_of_ship(ships[(s + 37) % static_cast<std::uint64_t>(ship_count)]);
        if (fleet != null_fleet) { set_combat(fleet, true); ++world_changes; }
    }
    if (sabotage && n % 3 == 0)
        for (std::uint64_t k = s + 1; k < s + 80 && k < static_cast<std::uint64_t>(ship_count); ++k) {
            const unsigned char* later = ships[k];
            if (smt::classify_ship_step(later, fleet_table, null_fleet) != smt::ShipStepState::hangars) continue;
            unsigned char* list = get<unsigned char*>(later + ship_modifier_list);
            put<std::int64_t>(get<unsigned char*>(list + list_values) + 16, get<std::int64_t>(get<unsigned char*>(list + list_values) + 16) + 12345);
            ++sabotaged;
            break;
        }
}
static void stub_trap() { check(false, "the engine called a function the test did not provide"); }

static std::uint64_t world_hash() {
    std::uint64_t h = log_hash;
    const auto mix = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001b3ull; };
    for (int s = 0; s < ship_count; ++s) {
        const unsigned char* ship = ships[s];
        mix(get<std::uint32_t>(ship + ship_flags));
        mix(static_cast<std::uint32_t>(get<std::int32_t>(ship + ship_counter)));
        const int groups = get<std::int32_t>(ship + ship_group_count);
        for (int g = 0; g < groups; ++g) {
            const unsigned char* group = get<unsigned char*>(get<unsigned char*>(ship + ship_groups) + g * 8);
            for (int w = 0; w < get<std::int32_t>(group + group_weapon_count); ++w) {
                const unsigned char* weapon = get<unsigned char*>(get<unsigned char*>(group + group_weapons) + w * 8);
                mix(weapon[weapon_fired]);
                mix(get<std::uint64_t>(weapon + 0x38));
                mix(get<std::uint64_t>(weapon + 0x40));
                mix(get<std::uint64_t>(weapon + 8));
            }
            for (int k = 0; k < get<std::int32_t>(group + group_hangar_count); ++k) {
                const unsigned char* hangar = get<unsigned char*>(get<unsigned char*>(group + group_hangars) + k * 8);
                mix(get<std::uint64_t>(hangar + hangar_stock));
                mix(get<std::uint64_t>(hangar + hangar_progress));
            }
        }
    }
    return h;
}

using Enter = void (*)(std::int64_t count, unsigned char* state);
static std::vector<std::uint64_t> run_passes(std::uint64_t seed, int count, int passes) {
    build_world(seed, count);
    const auto enter = reinterpret_cast<Enter>(image + trampoline);
    std::vector<std::uint64_t> trace;
    for (int pass = 0; pass < passes; ++pass) {
        between_passes(pass);
        enter(count, game_state);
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

// The skip and the refill reset, the refill armed again (a reset disarms it).
static void reset(std::uint32_t walk_first, std::uint32_t walk_every, std::uint32_t refill_first, std::uint32_t refill_every) {
    smt::reset_ship_step_skip_for_tests(walk_first, walk_every);
    smt::reset_hangar_refill_for_tests(refill_first, refill_every);
    smt::configure_hangar_refill(image, *H);
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: hangar_refill_test <build-id> <hangar_refill.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::hangar_refill)) != 0 &&
          (build->features2 & smt::bit(smt::Feature2::ship_step_skip)) != 0, "the build offers hangar_refill and ship_step_skip");
    L = &build->ship_step_skip;
    H = &build->hangar_refill;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private hangar refill fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTHRF01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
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
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[code_count] = {&L->micro, &L->step, &H->update, &H->capacity};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(smt::ship_step_skip_routines_match(image, *L), "the fake image holds the skip's reviewed routines and runs");
    check(smt::hangar_refill_routines_match(image, *H), "the fake image holds the refill's routines, and the step calls the update");
    {
        smt::HangarRefillLayout wrong = *H;
        wrong.hangar_call += 1;
        check(!smt::hangar_refill_routines_match(image, wrong), "a hangar call that is not the step's call of the update is refused");
    }
    check(external_at(step_code, 0x23f, 0) == H->update.rva && external_at(update_code, 0x34c, 0) == H->capacity.rva,
          "the step calls the update and the update the capacity");
    check(external_at(capacity_code, 0x10, 2) == external_at(update_code, 0xb7, 2), "the update and the capacity read one game rules object");

    // Every direct callee is a trap, except the engine's own (the step, the update, the capacity) and the ones the
    // model world answers.
    const std::uint64_t frame_due = external_at(micro_code, 0xa4a, 0), frame = external_at(micro_code, 0xa53, 0),
                        weapon_copy = external_at(step_code, 0x114, 0), launch = external_at(update_code, 0x29f, 0);
    check(external_at(micro_code, 0xa11, 0) == L->step.rva, "the loop calls the step");
    std::vector<std::uint64_t> stubbed;
    for (const auto& c : code)
        for (const auto& e : c.externals) {
            if (e.kind > 1 || e.target == L->step.rva || e.target == H->update.rva || e.target == H->capacity.rva) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            const void* function = e.target == frame_due ? reinterpret_cast<const void*>(&stub_frame_due)
                                 : e.target == frame ? reinterpret_cast<const void*>(&stub_frame)
                                 : e.target == weapon_copy ? reinterpret_cast<const void*>(&stub_weapon_copy)
                                 : e.target == launch ? reinterpret_cast<const void*>(&stub_launch)
                                 : reinterpret_cast<const void*>(&stub_trap);
            place_stub(e.target, function);
        }
    for (auto& slot : ship_kind_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    ship_kind_vtable[0x70 / 8] = reinterpret_cast<void*>(&stub_ship_active);
    for (auto& slot : fleet_kind_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    fleet_kind_vtable[0x20 / 8] = reinterpret_cast<void*>(&stub_fleet_alive);
    for (auto& slot : modifier_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    modifier_vtable[0x90 / 8] = reinterpret_cast<void*>(&stub_modifiers);
    {
        static const unsigned char in[] = {0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
                                           0x48, 0x83, 0xec, 0x28, 0x49, 0x89, 0xcc, 0x49, 0x89, 0xd5, 0x31, 0xf6};
        static const unsigned char out[] = {0x48, 0x83, 0xc4, 0x28, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c,
                                            0x5f, 0x5e, 0x5d, 0x5b, 0xc3};
        std::memcpy(image + trampoline, in, sizeof in);
        jump(trampoline + sizeof in, L->prepare.site);
        std::memcpy(image + exit_code, out, sizeof out);
        jump(L->micro.rva + 0xa67, exit_code);
    }
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    constexpr std::uint64_t seed = 0x5a7;
    constexpr int count = 3000, passes = 120;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);

    // 1. The engine alone.
    const std::vector<std::uint64_t> engine = run_passes(seed, count, passes);
    check(launches > 0 && world_changes > 0, "the engine's passes launch craft and put fleets into combat inside the loop");
    const std::vector<std::uint64_t> engine_rules = run_passes(seed + 6, count, 40);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_passes(seed, count, passes);
    sabotage = false;
    check(sabotaged > 0 && engine_sabotaged != engine, "the sabotage changes the engine's own passes");

    // 2. The skip's two runs, the refill armed.
    smt::configure_ship_step_skip(image, *L);
    smt::configure_hangar_refill(image, *H);
    smt::MidHookSpec specs[smt::ship_step_skip_runs];
    smt::MidHook hooks[smt::ship_step_skip_runs];
    check(smt::ship_step_skip_specs(image, *L, specs) == smt::ship_step_skip_runs, "two runs");
    check(smt::prepare_mid_hooks(specs, smt::ship_step_skip_runs, hooks), "prepare the runs");
    check(smt::apply_mid_hooks(hooks, smt::ship_step_skip_runs), "write the runs");

    reset(0, 0, 0, 0);
    same(engine, run_passes(seed, count, passes), "refilling");
    smt::HangarRefillTotals r = smt::hangar_refill_totals();
    smt::ShipStepSkipTotals t = smt::ship_step_skip_totals();
    check(r.passes == passes && r.refilled > static_cast<std::uint64_t>(passes) * 20 && r.hangars > r.refilled,
          "the workers refilled every pass and the loop took the hangars' values");
    check(t.skipped > 0 && t.hangars > 0 && t.combat_began > 0, "the skip went on; ships with too many hangars and fleets put into combat kept the step");
    check(r.mismatches == 0 && smt::hangar_refill_active() && smt::ship_step_skip_active(), "nothing differed");
    std::printf("refilling: %llu steps skipped with their hangars refilled (%llu hangars), %llu skipped without hangars, "
                "%llu run for hangars, %llu where combat began\n", static_cast<unsigned long long>(r.refilled),
                static_cast<unsigned long long>(r.hangars), static_cast<unsigned long long>(t.skipped),
                static_cast<unsigned long long>(t.hangars), static_cast<unsigned long long>(t.combat_began));
    reset(0, 0, 0, 0);
    same(engine_rules, run_passes(seed + 6, count, 40), "refilling, the other game rules");

    // micro_prefetch's read-ahead in the ship loop, on the serve run (feature micro_prefetch, ship_step_skip.hpp): the
    // passes are still the engine's, and at each ship's serve run the ships up to the distance ahead that were not
    // asked for yet are, in order, each with its four lines, and its fleet's line when the ship before it named another
    // fleet. The loop's alive question about each ship marks the log (the ship's address plus one), so the log shows at
    // which ship each ask was made.
    {
        std::atomic<std::uint64_t> asked_ships{0};
        seen.clear();
        seen.reserve(1u << 22);
        smt::set_ship_prefetch_observer(&see);
        smt::configure_ship_prefetch(&asked_ships);
        reset(0, 0, 0, 0);
        marking = true;
        same(engine, run_passes(seed, count, passes), "reading the ships ahead");
        marking = false;
        smt::configure_ship_prefetch(nullptr);
        smt::set_ship_prefetch_observer(nullptr);
        using namespace smt::ship_prefetch_shape;
        std::vector<const unsigned char*> pass_asks;
        std::uint64_t pass_ships = 0;
        std::size_t asked_through = 0;
        const unsigned char* last = nullptr;
        for (int k = 0; k < count; ++k) {
            if (!fleet_of_ship(ships[k])[fleet_alive]) continue;                    // the loop asks nothing more of it
            pass_asks.push_back(ships[k] + 1);                                      // the loop's alive question
            if (!ships[k][ship_active] || (get<std::uint32_t>(ships[k] + ship_flags) & 0x20)) continue;   // no serve run
            const std::size_t to = std::min<std::size_t>(static_cast<std::size_t>(k) + distance + 1, static_cast<std::size_t>(count));
            for (std::size_t j = std::max<std::size_t>(asked_through, static_cast<std::size_t>(k) + 1); j < to; ++j) {
                for (const std::size_t field : ship_fields) pass_asks.push_back(ships[j] + field);
                const unsigned char* fleet = fleet_of_ship(ships[j]);
                if (fleet != last)
                    for (const std::size_t field : fleet_fields) pass_asks.push_back(fleet + field);
                last = fleet;
                ++pass_ships;
            }
            asked_through = std::max(asked_through, to);
        }
        check(pass_ships + 2 > static_cast<std::uint64_t>(count) - distance, "nearly every ship is asked for ahead");
        std::vector<const unsigned char*> want;
        for (int pass = 0; pass < passes; ++pass) want.insert(want.end(), pass_asks.begin(), pass_asks.end());
        check(seen == want, "at each serve run the ships up to the distance ahead are asked for once, with their fleet's line, in order");
        check(asked_ships.load() == static_cast<std::uint64_t>(passes) * pass_ships, "the count names every ship asked for");
        std::printf("reading the ships ahead: %llu ships asked for over %d passes, %zu lines, the passes the engine's\n",
                    static_cast<unsigned long long>(asked_ships.load()), passes, seen.size());
    }

    // Every refill pass engine-checked: the step runs and every hangar is compared at the next ship.
    reset(0, 0, 1u << 30, 0);
    same(engine, run_passes(seed, count, passes), "refill engine-checked");
    r = smt::hangar_refill_totals();
    check(r.refilled == 0 && r.engine_checked > static_cast<std::uint64_t>(passes) * 20, "an engine-checked refill pass serves nothing and compares the ships");
    check(r.mismatches == 0 && smt::hangar_refill_active(), "the copies' values equal the step's");

    // Every walk engine-checked: the step runs for every ship, and the refills are compared too.
    reset(1u << 30, 0, 0, 0);
    same(engine, run_passes(seed, count, passes), "walk engine-checked");
    r = smt::hangar_refill_totals();
    check(r.refilled == 0 && r.engine_checked > 0 && r.mismatches == 0, "with the walk engine-checked no refill is served and every one is compared");

    // The refill disarmed: the skip alone, the hangar ships keep the engine's step.
    smt::reset_ship_step_skip_for_tests(0, 0);
    smt::reset_hangar_refill_for_tests(0, 0);
    same(engine, run_passes(seed, count, passes), "the skip alone");
    check(smt::hangar_refill_totals().passes == 0, "a disarmed refill runs no pass");

    // Sabotage, unchecked: the passes differ.
    sabotage = true;
    reset(0, 0, 0, 0);
    check(run_passes(seed, count, passes) != engine_sabotaged, "an unchecked sabotage changes the passes (the test can fail)");
    // Sabotage, checked as in the game: the refill ends, the skip goes on, the game is the engine's.
    lines.clear();
    reset(smt::ship_step_check_first, smt::ship_step_check_every, smt::hangar_refill_check_first, smt::hangar_refill_check_every);
    same(engine_sabotaged, run_passes(seed, count, passes), "sabotaged");
    r = smt::hangar_refill_totals();
    check(r.mismatches > 0 && !smt::hangar_refill_active() && smt::ship_step_skip_active(),
          "a write no rule expects is seen by the check and ends the refill, not the skip");
    bool logged = false;
    for (const std::string& line : lines) logged |= line.find("offload hangar_refill: failed") != std::string::npos;
    check(logged, "the end is logged");
    const std::uint64_t refilled_before = r.refilled;
    same(engine_sabotaged, run_passes(seed, count, passes), "after the refill ended");
    check(smt::hangar_refill_totals().refilled == refilled_before, "an ended refill stores nothing");
    sabotage = false;

    check(smt::apply_mid_hooks(hooks, smt::ship_step_skip_runs, true), "restore the runs");
    for (const smt::MidSite* run : {&L->prepare, &L->serve})
        check(std::memcmp(image + run->site, run->original, run->length) == 0, "a run holds its original bytes again");
    same(engine, run_passes(seed, count, passes), "restored");
    std::printf("PASS hangar_refill: %d ships, %d passes; game was not launched\n", count, passes);
    return 0;
}
