// Feature ship_step_skip (second word, bit 52): the micro update and the per-ship step, extracted from the installed
// executable and run for real at their own RVAs in a fake image, over a model world: ships with component groups,
// weapons and hangars, fleets with their combat parts, the fleet table and the loop's ship list. The test enters the
// micro update at its per-ship loop (a trampoline sets the loop's registers and jumps to the prepare run; the loop's
// end jumps back), so the engine's own loop and step run, alone and behind the feature's two mid-routine hooks.
// Their callees are stubs at their RVAs. Two of them change the world the way the engine could inside the loop: the
// hangar update puts a fleet further down the list into combat (its ships must then fire), and, in the sabotage runs
// only, gives a ship further down a hangar, which no rule of the feature expects.
//
// The same seeded world runs the same passes with the engine alone and behind the feature. After every pass every
// ship's counter and flags, every weapon's and hangar's fields and the stubs' call log must be the same:
//   - skipping on every pass (no engine-checked pass);
//   - with every pass engine-checked (nothing skipped; each walk compared at the step call);
//   - with too few ships for a fork (the framework hands the pass back);
//   - under sabotage: checked as in the game, the check sees the difference, ends the feature with a log line, and the
//     passes still equal the engine's; unchecked, the passes differ, which shows the check is what keeps them equal.
// Usage: ship_step_skip_test.exe <build-id> <ship_step_skip.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
#include "ship_step_skip.hpp"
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
enum { micro_code, step_code, code_count };

static const smt::ShipStepSkipLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------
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

// ---- the world: one arena, laid out again from the same seed for every run, so every run meets the same addresses ---
constexpr std::size_t arena_size = 64u << 20;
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

constexpr std::size_t ship_size = 0xc00, fleet_size = 0x1400, combat_size = 0x400, group_size = 0x80, weapon_size = 0xc0,
                      hangar_size = 0x40;
constexpr std::size_t group_weapons = 0x58, group_weapon_count = 0x64, group_hangars = 0x70;
constexpr std::size_t weapon_fired = 0xb9, weapon_target_kind = 0xb0, weapon_hit = 0xb8;
constexpr std::size_t hangar_stock = 0x20, hangar_progress = 0x28;
constexpr std::size_t ship_active = 0xb80, ship_index = 0xb88, fleet_alive = 0x1300;  // the model's own fields
constexpr int max_ships = 4000, max_fleets = 400;
static std::mt19937_64 rng;
static unsigned char *fleet_table = nullptr, *null_fleet = nullptr, *game_state = nullptr, *ship_list = nullptr;
static unsigned char *ships[max_ships], *fleets[max_fleets], *spare_hangars = nullptr;
static int ship_count = 0, fleet_count = 0;
static void* ship_kind_vtable[32];
static void* fleet_kind_vtable[32];
static bool sabotage = false;
static std::uint64_t log_hash = 0;              // the stubs' call log
static std::uint64_t world_changes = 0;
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

static void build_world(std::uint64_t seed, int count) {
    rng.seed(seed);
    arena_used = 0;
    log_hash = 0xcbf29ce484222325ull;
    world_changes = 0;
    ship_count = count;
    fleet_count = count / 10 + 1;
    check(fleet_count <= max_fleets && ship_count <= max_ships, "the model fits");
    game_state = take(0x400);
    // The fleet table: slot i holds fleet i, whose id carries a generation above the slot bits.
    fleet_table = take(0x40);
    unsigned char* slots = take(static_cast<std::size_t>(fleet_count + 8) * slot_size);
    put<unsigned char*>(fleet_table + table_slots, slots);
    put<std::uint32_t>(fleet_table + table_capacity, static_cast<std::uint32_t>(fleet_count + 8));
    for (int f = 0; f < fleet_count; ++f) {
        unsigned char* fleet = fleets[f] = take(fleet_size);
        put<void**>(fleet + fleet_kind, fleet_kind_vtable);
        put<std::uint32_t>(fleet + fleet_id, static_cast<std::uint32_t>(f) | (static_cast<std::uint32_t>(pick(1, 200)) << 24));
        const int combat = static_cast<int>(pick(0, 9));        // 0-1 in combat, 2 only engaged, 3 only participants
        put<unsigned char*>(fleet + fleet_combat, new_combat(combat <= 1 || combat == 3));
        put<std::int32_t>(fleet + fleet_engaged, combat <= 2 ? 1 : 0);
        fleet[fleet_alive] = pick(0, 19) != 0;
        put<unsigned char*>(slots + static_cast<std::size_t>(f) * slot_size + slot_object, fleet);
    }
    null_fleet = take(fleet_size);
    put<void**>(null_fleet + fleet_kind, fleet_kind_vtable);
    put<unsigned char*>(null_fleet + fleet_combat, new_combat(false));
    null_fleet[fleet_alive] = 1;                                // the step must run for a ship without a fleet too
    spare_hangars = take(hangar_size * 64);
    ship_list = take(static_cast<std::size_t>(count) * 8);
    for (int s = 0; s < count; ++s) {
        unsigned char* ship = ships[s] = take(ship_size);
        put<void**>(ship + ship_kind, ship_kind_vtable);
        put<std::uint64_t>(ship + ship_index, static_cast<std::uint64_t>(s));
        const int f = static_cast<int>(pick(0, fleet_count - 1));
        const std::uint32_t id = get<std::uint32_t>(fleets[f] + fleet_id);
        // Now and then a stale id (another generation): the engine's lookup gives the null fleet.
        put<std::uint32_t>(ship + ship_fleet_id, pick(0, 29) == 0 ? id ^ 0x01000000u : id);
        ship[ship_active] = pick(0, 14) != 0;
        put<std::uint32_t>(ship + ship_flags, static_cast<std::uint32_t>(pick(0, 9) == 0 ? 0x20 : 0) |
                                              static_cast<std::uint32_t>(pick(0, 9) == 0 ? 0x100 : 0) |
                                              static_cast<std::uint32_t>(pick(0, 1) ? 0x4 : 0));
        put<std::int32_t>(ship + ship_counter, static_cast<std::int32_t>(pick(-1, 3)));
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
                weapon[weapon_fired] = pick(0, 1) ? 1 : 0;          // fired this tick: the step tidies it in combat
                put<std::uint32_t>(weapon + weapon_target_kind, 3);  // no target to clear
                weapon[weapon_hit] = 0;                              // nothing to hit
                put<std::uint64_t>(weapon + 0x98, static_cast<std::uint64_t>(pick(1, 1 << 30)));
                put<std::uint64_t>(weapon + 0xa0, static_cast<std::uint64_t>(pick(1, 1 << 30)));
            }
            put<unsigned char*>(group + group_weapons, wl);
            put<std::int32_t>(group + group_weapon_count, weapons);
            const int hangars = pick(0, 4) == 0 ? static_cast<int>(pick(1, 2)) : 0;
            unsigned char* hl = take(4 * 8);                         // room for a hangar the sabotage adds
            for (int h = 0; h < hangars; ++h) {
                unsigned char* hangar = take(hangar_size);
                put<std::int64_t>(hangar + hangar_stock, pick(0, 500000));
                put<unsigned char*>(hl + h * 8, hangar);
            }
            put<unsigned char*>(group + group_hangars, hl);
            put<std::int32_t>(group + group_hangar_count, hangars);
        }
        put<unsigned char*>(ship + ship_groups, list);
        put<std::int32_t>(ship + ship_group_count, groups);
        put<unsigned char*>(ship_list + s * 8, ship);
    }
    put<unsigned char*>(image + L->ship_list_global_rva, ship_list);
    put<std::int32_t>(image + L->ship_count_global_rva, count);
    put<unsigned char*>(image + L->fleet_table_global_rva, fleet_table);
    put<unsigned char*>(image + L->null_fleet_global_rva, null_fleet);
}

// Between passes: some fleets leave combat, others enter it, and a weapon fires again, so every pass meets all cases.
static void between_passes(int pass) {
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
        }
    }
}

// ---- the stubs the loop and the step reach -------------------------------------------------------------------------
static bool stub_fleet_alive(const unsigned char* kind) { return (kind - fleet_kind)[fleet_alive] != 0; }
static bool stub_ship_active(const unsigned char* kind) { return (kind - ship_kind)[ship_active] != 0; }
static bool stub_frame_due(const unsigned char* state, int) { note(state == game_state ? 0x11 : 0x12); return true; }
static void stub_frame() { note(0x13); }
// The weapon's tidy-up after firing: the engine copies a position; the model copies 16 bytes and logs the weapon.
static void stub_weapon_copy(unsigned char* to, const unsigned char* from) {
    note(reinterpret_cast<std::uintptr_t>(to) - reinterpret_cast<std::uintptr_t>(arena));
    std::memcpy(to, from, 16);
}
// The hangar update: refills the hangar, logs the call and the context. Every eleventh call puts a fleet of a ship
// further down the list into combat; under sabotage every thirteenth gives a ship further down a hangar.
static void stub_hangar(unsigned char* hangar, const unsigned char* context) {
    const unsigned char* ship = get<unsigned char*>(context);
    const std::uint64_t s = get<std::uint64_t>(ship + ship_index);
    note(reinterpret_cast<std::uintptr_t>(hangar) - reinterpret_cast<std::uintptr_t>(arena));
    note(context[0x10]);
    put<std::int64_t>(hangar + hangar_stock, get<std::int64_t>(hangar + hangar_stock) + 7);
    put<std::int64_t>(hangar + hangar_progress, get<std::int64_t>(hangar + hangar_progress) + 10000);
    const std::uint64_t n = ++world_changes;
    if (n % 11 == 0) {
        unsigned char* later = ships[(s + 37) % static_cast<std::uint64_t>(ship_count)];
        unsigned char* fleet = fleet_of_ship(later);
        if (fleet != null_fleet) set_combat(fleet, true);
    }
    if (sabotage && n % 13 == 0) {
        unsigned char* later = ships[(s + 41) % static_cast<std::uint64_t>(ship_count)];
        if (get<std::int32_t>(later + ship_group_count) > 0) {
            unsigned char* group = get<unsigned char*>(get<unsigned char*>(later + ship_groups));
            const std::int32_t held = get<std::int32_t>(group + group_hangar_count);
            if (held < 4) {
                put<unsigned char*>(get<unsigned char*>(group + group_hangars) + held * 8, spare_hangars + (n % 64) * hangar_size);
                put<std::int32_t>(group + group_hangar_count, held + 1);
            }
        }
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

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: ship_step_skip_test <build-id> <ship_step_skip.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::ship_step_skip)) != 0, "the build offers ship_step_skip");
    L = &build->ship_step_skip;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private ship step fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSSS01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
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
    const smt::Routine* named[code_count] = {&L->micro, &L->step};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(smt::ship_step_skip_routines_match(image, *L), "the fake image holds the reviewed routines and runs");

    // Every direct callee is a trap, except the ones the model world answers. The step is the engine's own.
    const std::uint64_t frame_due = external_at(micro_code, 0xa4a, 0), frame = external_at(micro_code, 0xa53, 0),
                        weapon_copy = external_at(step_code, 0x114, 0), hangar = external_at(step_code, 0x23f, 0);
    check(external_at(micro_code, 0xa11, 0) == L->step.rva, "the loop calls the step");
    std::vector<std::uint64_t> stubbed;
    for (const auto& c : code)
        for (const auto& e : c.externals) {
            if (e.kind > 1 || e.target == L->step.rva) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            const void* function = e.target == frame_due ? reinterpret_cast<const void*>(&stub_frame_due)
                                 : e.target == frame ? reinterpret_cast<const void*>(&stub_frame)
                                 : e.target == weapon_copy ? reinterpret_cast<const void*>(&stub_weapon_copy)
                                 : e.target == hangar ? reinterpret_cast<const void*>(&stub_hangar)
                                 : reinterpret_cast<const void*>(&stub_trap);
            place_stub(e.target, function);
        }
    for (auto& slot : ship_kind_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    ship_kind_vtable[0x70 / 8] = reinterpret_cast<void*>(&stub_ship_active);
    for (auto& slot : fleet_kind_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    fleet_kind_vtable[0x20 / 8] = reinterpret_cast<void*>(&stub_fleet_alive);

    // The way in: save the callee-saved registers, give the loop its count (r12), the game state (r13) and esi = 0,
    // and jump to the prepare run. The loop's end jumps to the way out, which restores them and returns.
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

    // The walk itself, on worlds made by hand: the same three facts as the step's own reads.
    {
        build_world(7, 300);
        unsigned char* ship = ships[0];
        unsigned char* fleet = fleets[0];
        put<std::uint32_t>(ship + ship_fleet_id, get<std::uint32_t>(fleet + fleet_id));
        set_combat(fleet, false);
        put<std::int32_t>(ship + ship_group_count, 0);
        check(smt::classify_ship_step(ship, fleet_table, null_fleet) == smt::ShipStepState::no_op, "no groups, out of combat: nothing to do");
        set_combat(fleet, true);
        check(smt::classify_ship_step(ship, fleet_table, null_fleet) == smt::ShipStepState::in_combat, "participants and engaged: in combat");
        put<std::int32_t>(fleet + fleet_engaged, 0);
        check(smt::classify_ship_step(ship, fleet_table, null_fleet) == smt::ShipStepState::no_op, "participants without engaged: out of combat");
        put<std::uint32_t>(ship + ship_fleet_id, get<std::uint32_t>(fleet + fleet_id) ^ 0x02000000u);
        set_combat(fleet, true);
        check(smt::classify_ship_step(ship, fleet_table, null_fleet) == smt::ShipStepState::no_op, "a stale fleet id reads the null fleet");
    }

    constexpr std::uint64_t seed = 0x55a;
    constexpr int count = 3000, passes = 120;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);

    // 1. The engine alone.
    const std::vector<std::uint64_t> engine = run_passes(seed, count, passes);
    check(world_changes > 0, "the engine's passes call the hangar update and put fleets into combat inside the loop");
    const std::vector<std::uint64_t> engine_small = run_passes(seed + 1, 200, 30);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_passes(seed, count, passes);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own passes");

    // 2. The feature's two runs.
    smt::configure_ship_step_skip(image, *L);
    smt::MidHookSpec specs[smt::ship_step_skip_runs];
    smt::MidHook hooks[smt::ship_step_skip_runs];
    check(smt::ship_step_skip_specs(image, *L, specs) == smt::ship_step_skip_runs, "two runs");
    check(smt::prepare_mid_hooks(specs, smt::ship_step_skip_runs, hooks), "prepare the runs");
    check(smt::apply_mid_hooks(hooks, smt::ship_step_skip_runs), "write the runs");

    // Skipping on every pass.
    smt::reset_ship_step_skip_for_tests(0, 0);
    same(engine, run_passes(seed, count, passes), "skipping");
    smt::ShipStepSkipTotals t = smt::ship_step_skip_totals();
    check(t.passes == passes && t.skipped > static_cast<std::uint64_t>(passes) * 100, "the workers walked every pass and the loop skipped steps");
    check(t.in_combat > 0 && t.hangars > 0, "ships in combat and ships with hangars kept the engine's step");
    check(t.combat_began > 0, "a fleet put into combat inside the loop kept its ships' steps");
    check(t.mismatches == 0 && smt::ship_step_skip_active(), "nothing differed");
    std::printf("skipping: %llu steps skipped, %llu run in combat, %llu run for hangars, %llu where combat began in the loop, "
                "%llu without a usable entry\n", static_cast<unsigned long long>(t.skipped), static_cast<unsigned long long>(t.in_combat),
                static_cast<unsigned long long>(t.hangars), static_cast<unsigned long long>(t.combat_began),
                static_cast<unsigned long long>(t.no_entry));

    // Every pass engine-checked: nothing skipped, every walk compared at the call (and the framework's own check).
    smt::reset_ship_step_skip_for_tests(1u << 30, 0);
    same(engine, run_passes(seed, count, passes), "engine-checked");
    t = smt::ship_step_skip_totals();
    check(t.skipped == 0 && t.engine_checked > static_cast<std::uint64_t>(passes) * 100, "an engine-checked pass skips nothing and compares every walk");
    check(t.mismatches == 0 && smt::ship_step_skip_active(), "the workers' walks equal the walk at the call");

    // Too few ships: the pass is the engine's.
    smt::reset_ship_step_skip_for_tests(0, 0);
    same(engine_small, run_passes(seed + 1, 200, 30), "too few ships");
    t = smt::ship_step_skip_totals();
    check(t.passes == 0 && t.passes_declined == 30 && t.skipped == 0, "a pass below the fork's minimum is handed back");

    // Sabotage, unchecked: the passes differ, so the check below is what keeps them equal.
    sabotage = true;
    smt::reset_ship_step_skip_for_tests(0, 0);
    check(run_passes(seed, count, passes) != engine_sabotaged, "an unchecked sabotage changes the passes (the test can fail)");
    // Sabotage, checked on the first passes as in the game: the check sees it, the feature ends, the game is the engine's.
    lines.clear();
    smt::reset_ship_step_skip_for_tests(smt::ship_step_check_first, smt::ship_step_check_every);
    same(engine_sabotaged, run_passes(seed, count, passes), "sabotaged");
    t = smt::ship_step_skip_totals();
    check(t.mismatches > 0 && !smt::ship_step_skip_active(), "a write no rule expects is seen by the check and ends the feature");
    bool logged = false;
    for (const std::string& line : lines) logged |= line.find("offload ship_step_skip: failed") != std::string::npos;
    check(logged, "the end is logged");
    const std::uint64_t skipped_before = t.skipped;
    same(engine_sabotaged, run_passes(seed, count, passes), "after the feature ended");
    check(smt::ship_step_skip_totals().skipped == skipped_before, "an ended feature skips nothing");
    sabotage = false;

    // 3. The runs restored: the engine's bytes again.
    check(smt::apply_mid_hooks(hooks, smt::ship_step_skip_runs, true), "restore the runs");
    for (const smt::MidSite* run : {&L->prepare, &L->serve})
        check(std::memcmp(image + run->site, run->original, run->length) == 0, "a run holds its original bytes again");
    same(engine, run_passes(seed, count, passes), "restored");
    std::printf("PASS ship_step_skip: %d ships, %d passes; game was not launched\n", count, passes);
    return 0;
}
