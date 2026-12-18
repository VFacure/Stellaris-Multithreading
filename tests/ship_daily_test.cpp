// Features ship_exp_idle (bit 2^41) and ai_ship_regen_weekly (bit 2^42): task 101's per-ship daily update, its
// experience and regen routines and the engine's ship -> owner chain, extracted from the installed executable, run here
// for real. Each sits at its own RVA in a fake image, so the engine's relative calls between them are the engine's own.
// Every other routine they call is a stub placed at its RVA; the globals they read are the fake image's.
// The production hooks are installed with MinHook on the fake image. Two identical worlds of countries, fleets and
// ships live through the same days, one unhooked and one hooked, with a model of the engine's repair applied to both
// after each update. Everything repair and the game read must stay equal.
// Usage: ship_daily_test.exe <build-id> <ship_daily.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "parallel_guard.hpp"
#include "ship_daily.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <thread>
#include <vector>
#include "ported.hpp"
#include "engine_layout.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }

struct Code { std::uint64_t rva; std::vector<unsigned char> bytes; std::vector<std::uint64_t> calls; };

// ---- the engine world --------------------------------------------------------------------------------------------
constexpr std::int64_t one = 100000;
constexpr int country_count = 24, fleet_count = 160, ship_count = 640, days = 42;
constexpr std::size_t ship_size = 0x1400, fleet_size = 0x900, country_size = 0x3700;
// Fields the engine routines read outside the reviewed layout (evidence: the disassembly in research/Fleet Performance.md).
constexpr std::size_t ship_alive_vtable = 0x40, ship_design_iface = 0x518, ship_component = 0xa44, ship_exp = 0xea8,
                      rules_flags = 0x80, component_flags = 0x100;
const std::size_t country_rules = country_field(0x2ee8);
const std::uint64_t rva_game_state = P(0x3340908), rva_null_country = P(0x333ee98);
const std::uint64_t rva_exp_veteran = P(0x337d480), rva_exp_experienced = P(0x337d488), rva_exp_elite = P(0x337d490);

struct World {
    std::vector<unsigned char> ships, fleets, countries, combat;
    unsigned char fleet_registry[0x40]{}, country_registry[0x40]{}, null_fleet[fleet_size]{}, null_country[country_size]{};
    std::vector<unsigned char> fleet_entries, country_entries;
    unsigned char* ship(int i) { return ships.data() + i * ship_size; }
    unsigned char* fleet(int i) { return fleets.data() + i * fleet_size; }
    unsigned char* country(int i) { return countries.data() + i * country_size; }
};
static World worlds[2];
static const smt::ShipDailyLayout* L = nullptr;

// Shared read-only engine objects the routines reach through pointers.
static unsigned char rules[0x100], design[0x40], component_plain[0x200], component_bonus[0x200], combat_none[0x400];
static unsigned char design_entries[2 * 0x110];
static void* design_vtable[8];
static void* alive_vtable[0x400 / 8];

// Per ship index: its true regen rates today (what the engine's modifier evaluation would return).
static std::int64_t true_rate[ship_count][3];
static std::uint64_t regen_evaluations[2];
static int current_world = 0;

static int ship_index(const unsigned char* ship) {
    for (int w = 0; w < 2; ++w) {
        const unsigned char* base = worlds[w].ships.data();
        if (ship >= base && ship < base + ship_count * ship_size) return static_cast<int>((ship - base) / ship_size);
    }
    std::fprintf(stderr, "FAIL: a routine passed an unknown ship\n");
    std::exit(1);
}

// 0xdcadb0 (ship, out, params): one regen rate. The params' id (+0x40) names hull 0x211, armor 0x212, shield 0x210.
static std::int64_t* stub_regen_rate(const unsigned char* ship, std::int64_t* out, const unsigned char* params) {
    ++regen_evaluations[current_world];
    const std::uint32_t id = get<std::uint32_t>(params + 0x40);
    const int which = id == 0x211 ? 0 : id == 0x212 ? 1 : id == 0x210 ? 2 : -1;
    check(which >= 0, "the regen routine asks for its three reviewed modifier ids");
    *out = true_rate[ship_index(ship)][which];
    return out;
}
// 0xe40d40 and 0x2d3750: a modifier value, written to the out slot.
static std::int64_t* stub_modifier(const void*, std::int64_t* out, const void*, std::uint32_t id) {
    *out = id == 0x64 ? 25000 : 0;
    return out;
}
static std::int64_t* stub_modifier_bonus(const void*, std::int64_t* out, std::uint32_t id) {
    *out = id == 0x65 ? 50000 : 0;
    return out;
}
// 0xa621c0 / 0xa62140: a CDate's year and day of year.
static std::int32_t stub_year(const std::int32_t* date) { return (*date / 24) / 360; }
static std::int32_t stub_day(const std::int32_t* date) { return (*date / 24) % 360; }
static std::uint64_t stub_zero() { return 0; }
static std::uint64_t stub_alive_check(const void*) { return 0; }
static const unsigned char* stub_design(const void*) { return design; }
[[noreturn]] static void stub_trap() { std::fprintf(stderr, "FAIL: a routine called an engine function the test does not provide\n"); std::exit(1); }

static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static void place_stub(std::uint64_t rva, const void* function) {
    unsigned char* p = image + rva;
    p[0] = 0x48; p[1] = 0xb8; std::memcpy(p + 2, &function, 8); p[10] = 0xff; p[11] = 0xe0;
}

static void bind_world(int w) {
    current_world = w;
    World& W = worlds[w];
    put<void*>(image + L->fleet_registry_rva, W.fleet_registry);
    put<void*>(image + L->null_fleet_rva, W.null_fleet);
    put<void*>(image + P(0x3340f38), W.country_registry);  // checked against the weekly AI layout in main
    put<void*>(image + rva_null_country, W.null_country);
}

static std::mt19937_64 rng(0x5d1a7e);
static std::int64_t rnd(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static void build_world(World& W, const smt::WeeklyAiLayout& wk) {
    W.ships.assign(ship_count * ship_size, 0);
    W.fleets.assign(fleet_count * fleet_size, 0);
    W.countries.assign(country_count * country_size, 0);
    W.combat.assign(fleet_count * 0x400, 0);
    W.fleet_entries.assign(fleet_count * 16, 0);
    W.country_entries.assign(country_count * 16, 0);
    put<void*>(W.fleet_registry + wk.registry_entries_offset, W.fleet_entries.data());
    put<std::uint32_t>(W.fleet_registry + wk.registry_count_offset, fleet_count);
    put<void*>(W.country_registry + wk.registry_entries_offset, W.country_entries.data());
    put<std::uint32_t>(W.country_registry + wk.registry_count_offset, country_count);
    put<void*>(W.null_fleet + L->fleet_combat, combat_none);
    put<void*>(W.null_country + country_rules, rules);
    for (int c = 0; c < country_count; ++c) {
        unsigned char* country = W.country(c);
        put<std::uint32_t>(country + wk.country_id_offset, 0x3000000u + c);
        put<void*>(country + country_rules, rules);
        put<void*>(W.country_entries.data() + c * 16 + wk.registry_entry_object_offset, country);
    }
    for (int f = 0; f < fleet_count; ++f) {
        unsigned char* fleet = W.fleet(f);
        put<std::uint32_t>(fleet + L->fleet_id, 0x1000000u + f);
        put<void*>(fleet + L->fleet_combat, W.combat.data() + f * 0x400);
        put<void*>(W.fleet_entries.data() + f * 16 + wk.registry_entry_object_offset, fleet);
    }
    for (int s = 0; s < ship_count; ++s) {
        unsigned char* ship = W.ship(s);
        put<void*>(ship + ship_alive_vtable, alive_vtable);
        put<void*>(ship + ship_design_iface, design_vtable);
        put<std::int32_t>(ship + ship_component, 0);
    }
}

// The same random choices drive both worlds: the generator state is saved and replayed.
struct DayPlan {
    std::vector<std::uint8_t> human, war, combat_count, combat_flag, component;
    std::vector<std::uint32_t> ship_fleet, fleet_owner;
    std::vector<std::int64_t> hp[3], max[3], ratio[2], damage[3];
};
static DayPlan plan_day(int day, bool drains) {
    DayPlan p;
    p.human.resize(country_count); p.war.resize(country_count);
    for (int c = 0; c < country_count; ++c) { p.human[c] = c == 0 || c == 5; p.war[c] = (c % 4 == 3) && (day / 9) % 2; }
    p.combat_count.resize(fleet_count); p.combat_flag.resize(fleet_count); p.fleet_owner.resize(fleet_count);
    for (int f = 0; f < fleet_count; ++f) {
        const bool fight = rnd(0, 9) == 0;
        p.combat_count[f] = fight || rnd(0, 7) == 0;   // a participant without the flag, and the flag without one
        p.combat_flag[f] = fight || rnd(0, 7) == 0;
        p.fleet_owner[f] = (f % 31 == 7) ? 0x3000000u + 99 : 0x3000000u + f % country_count;   // some stale owners
    }
    p.ship_fleet.resize(ship_count); p.component.resize(ship_count);
    for (int s = 0; s < ship_count; ++s) {
        // Stale fleets: an index past the registry, and a recycled slot whose object carries another full id.
        p.ship_fleet[s] = (s % 53 == 11) ? 0x1000000u + fleet_count + 3 : (s % 47 == 5) ? 0x2000000u + s % fleet_count
                                                                                         : 0x1000000u + s % fleet_count;
        p.component[s] = rnd(0, 3) == 0;
    }
    for (int k = 0; k < 3; ++k) { p.damage[k].resize(ship_count); }
    for (int s = 0; s < ship_count; ++s)
        for (int k = 0; k < 3; ++k) {
            p.damage[k][s] = rnd(0, 24) == 0 ? rnd(1, 40) * one : 0;
            std::int64_t r = rnd(0, 6) == 0 ? 0 : rnd(1, 30) * one / 10;
            if (drains && rnd(0, 9) == 0) r = -rnd(1, 20) * one / 10;
            true_rate[s][k] = r;
        }
    return p;
}
static void apply_plan(World& W, const DayPlan& p, const smt::WeeklyAiLayout& wk, bool first) {
    for (int c = 0; c < country_count; ++c) {
        put<std::int32_t>(W.country(c) + wk.human_players_offset, p.human[c]);
        put<std::int32_t>(W.country(c) + wk.at_war_offset, p.war[c]);
    }
    for (int f = 0; f < fleet_count; ++f) {
        put<std::int32_t>(W.combat.data() + f * 0x400 + L->combat_count, p.combat_count[f]);
        put<std::int32_t>(W.fleet(f) + L->fleet_combat_flag, p.combat_flag[f]);
        put<std::uint32_t>(W.fleet(f) + L->fleet_owner_id, p.fleet_owner[f]);
    }
    const std::size_t hp[3] = {L->hull, L->armor, L->shield}, mx[3] = {L->hull_max, L->armor_max, L->shield_max};
    for (int s = 0; s < ship_count; ++s) {
        unsigned char* ship = W.ship(s);
        put<std::uint32_t>(ship + L->ship_fleet_id, p.ship_fleet[s]);
        put<std::int32_t>(ship + ship_component, p.component[s]);
        if (first) {
            for (int k = 0; k < 3; ++k) {
                const std::int64_t m = (100 + s % 300) * one;
                put<std::int64_t>(ship + mx[k], m);
                put<std::int64_t>(ship + hp[k], s % 3 ? m : m / 2);
            }
            put<std::int64_t>(ship + L->armor_ratio, s % 17 == 4 ? 130000 : s % 5 == 1 ? 80000 : one);
            put<std::int64_t>(ship + L->shield_ratio, s % 19 == 2 ? 110000 : one);
            put<std::int64_t>(ship + ship_exp, (s % 40) * one);
        }
        for (int k = 0; k < 3; ++k)
            if (p.damage[k][s]) put<std::int64_t>(ship + hp[k], get<std::int64_t>(ship + hp[k]) - p.damage[k][s]);
    }
}
// A model of the engine's repair (0xdb1bf0 with 0xdcabb0): a positive rate repairs up to the cap, a negative rate
// drains while above one point. The cap is the maximum, times the cap ratio for armor and shields.
static void repair(World& W) {
    const std::size_t hp[3] = {L->hull, L->armor, L->shield}, mx[3] = {L->hull_max, L->armor_max, L->shield_max};
    const std::size_t rate[3] = {L->hull_rate, L->armor_rate, L->shield_rate};
    for (int s = 0; s < ship_count; ++s) {
        unsigned char* ship = W.ship(s);
        for (int k = 0; k < 3; ++k) {
            std::int64_t cap = get<std::int64_t>(ship + mx[k]);
            if (k == 1) cap = cap * get<std::int64_t>(ship + L->armor_ratio) / one;
            if (k == 2) cap = cap * get<std::int64_t>(ship + L->shield_ratio) / one;
            const std::int64_t r = get<std::int64_t>(ship + rate[k]), v = get<std::int64_t>(ship + hp[k]);
            if (r > 0 && v < cap) put<std::int64_t>(ship + hp[k], v + r > cap ? cap : v + r);
            if (r < 0 && v > one) put<std::int64_t>(ship + hp[k], v + r < one ? one : v + r);
        }
    }
}

using Update = void (*)(void*);
static Update update = nullptr;
static void set_day(int day, const smt::WeeklyAiLayout& wk, unsigned char* state) {
    put<std::int32_t>(state + wk.date_offset, wk.date_epoch + (1000 + day) * wk.hours_per_day);
}

// What the game and repair can see of a ship: everything but the three kept rates.
static bool same_ship(const unsigned char* a, const unsigned char* b, bool with_rates) {
    if (with_rates) return !std::memcmp(a, b, ship_size);
    std::vector<unsigned char> x(a, a + ship_size), y(b, b + ship_size);
    for (std::size_t f : {L->hull_rate, L->armor_rate, L->shield_rate}) { std::memset(&x[f], 0, 8); std::memset(&y[f], 0, 8); }
    return x == y;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::ship_exp_idle) && (build->features & smt::ai_ship_regen_weekly) &&
          (build->features & smt::weekly_ai), "named build offers both ship daily features and weekly AI");
    L = &build->ship_daily;
    const smt::WeeklyAiLayout& wk = build->weekly_ai;
    check(wk.country_registry_global_rva == P(0x3340f38) && wk.game_state_global_rva == rva_game_state,
          "the weekly AI globals the owner chain and the update read");

    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private ship daily fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSHD01", 8), "fixture header");
    const smt::Routine* routines[4] = {&L->update, &L->experience, &L->regen, &L->owner};
    Code code[4];
    for (int i = 0; i < 4; ++i) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&code[i].rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              code[i].rva == routines[i]->rva && size == routines[i]->size, "fixture routine is the build's routine");
        code[i].bytes.resize(size);
        check(std::fread(code[i].bytes.data(), 1, size, input) == size && std::fread(&count, 4, 1, input) == 1, "routine bytes");
        for (std::uint32_t e = 0; e < count; ++e) {
            std::uint32_t kind, offset, disp; std::uint64_t target;
            check(std::fread(&kind, 4, 1, input) == 1 && std::fread(&offset, 4, 1, input) == 1 &&
                  std::fread(&disp, 4, 1, input) == 1 && std::fread(&target, 8, 1, input) == 1, "external");
            if (kind <= 1) code[i].calls.push_back(target);
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);

    image_size = build->image_size;
    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    for (auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    // The regen routine's second caller (0xdd0409 on 4.6.0, outside the update): a real call to it in the image, so a
    // return address after it is refused for lying outside the update, not for the bytes.
    const std::uint64_t other_regen_call = 0xdd0409;
    image[other_regen_call] = 0xe8;
    const auto other_rel = static_cast<std::int32_t>(static_cast<std::int64_t>(L->regen.rva) - static_cast<std::int64_t>(other_regen_call + 5));
    std::memcpy(image + other_regen_call + 1, &other_rel, 4);
    check(!smt::ship_daily_routines_match(image, *L), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::ship_daily_routines_match(image, *L), "the update, experience, regen and owner routines match");
    int mutations = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned char* at = image + code[i].rva + code[i].bytes.size() / 2;
        *at ^= 1;
        check(!smt::ship_daily_routines_match(image, *L), "a modified routine is refused");
        *at ^= 1; ++mutations;
    }
    {
        image[L->regen_return - 5] ^= 0x01;
        check(!smt::ship_daily_routines_match(image, *L), "the regen return address must follow a call");
        image[L->regen_return - 5] ^= 0x01;
        smt::ShipDailyLayout shifted = *L;
        shifted.regen_return += 1;
        check(!smt::ship_daily_routines_match(image, shifted), "a regen return address that follows no call is refused");
        shifted = *L; shifted.regen_return = L->update.rva + L->update.size + 5;
        check(!smt::ship_daily_routines_match(image, shifted), "a regen return address outside the update is refused");
        // The regen routine's other caller (0xdd0409 on 4.6.0) is a real call to it, outside the update.
        shifted = *L; shifted.regen_return = other_regen_call + 5;
        check(!smt::ship_daily_routines_match(image, shifted), "a return address after a regen call outside the update is refused");
        shifted = *L; shifted.owner.size = 0;
        check(!smt::ship_daily_routines_match(image, shifted), "an empty routine is refused");
        mutations += 5;
    }

    // Stubs at every callee the four routines reach outside themselves.
    std::map<std::uint64_t, const void*> stubs = {
        {P(0xdcadb0), reinterpret_cast<const void*>(&stub_regen_rate)}, {P(0xe40d40), reinterpret_cast<const void*>(&stub_modifier)},
        {P(0x2d3750), reinterpret_cast<const void*>(&stub_modifier_bonus)}, {P(0xa621c0), reinterpret_cast<const void*>(&stub_year)},
        {P(0xa62140), reinterpret_cast<const void*>(&stub_day)}, {P(0x883050), reinterpret_cast<const void*>(&stub_zero)},
        {P(0xdb2df0), reinterpret_cast<const void*>(&stub_zero)}, {P(0xdb33c0), reinterpret_cast<const void*>(&stub_zero)}};
    for (auto& c : code)
        for (std::uint64_t target : c.calls) {
            bool own = false;
            for (auto& r : code) own |= target == r.rva;
            if (own) continue;
            auto found = stubs.find(target);
            place_stub(target, found != stubs.end() ? found->second : reinterpret_cast<const void*>(&stub_trap));
        }
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    // Shared engine objects.
    put<std::uint32_t>(rules + rules_flags, 1u << 27);
    alive_vtable[object_slot(0x318) / 8] = reinterpret_cast<void*>(&stub_alive_check);
    design_vtable[0x10 / 8] = reinterpret_cast<void*>(&stub_design);
    put<void*>(design + 0x20, design_entries);
    put<std::int32_t>(design + 0x2c, 2);
    put<void*>(design_entries + 8, component_plain);
    put<void*>(design_entries + 0x110 + 8, component_bonus);
    put<std::uint32_t>(component_bonus + component_flags, 1u << 14);
    put<std::int64_t>(image + rva_exp_experienced, 10 * one);
    put<std::int64_t>(image + rva_exp_veteran, 25 * one);
    put<std::int64_t>(image + rva_exp_elite, 45 * one);
    put<std::int64_t>(image + L->exp_gain_rva, 2 * one);
    static unsigned char game_state[0x200];
    put<void*>(image + rva_game_state, game_state);

    smt::arm_multiplayer_guard(image, build->multiplayer);
    smt::configure_weekly_ai(image, wk);
    check(MH_Initialize() == MH_OK, "MinHook");
    void* experience = image + L->experience.rva;
    void* regen = image + L->regen.rva;
    check(MH_CreateHook(experience, reinterpret_cast<void*>(&smt::ship_experience_entry),
                        reinterpret_cast<void**>(&smt::original_ship_experience)) == MH_OK &&
          MH_CreateHook(regen, reinterpret_cast<void*>(&smt::ship_regen_entry),
                        reinterpret_cast<void**>(&smt::original_ship_regen)) == MH_OK, "hooks created");
    update = reinterpret_cast<Update>(image + L->update.rva);
    smt::configure_ship_daily(image, wk, *L, smt::ship_exp_idle | smt::ai_ship_regen_weekly);

    // ---- the differential run ----------------------------------------------------------------------------------
    for (int scenario = 0; scenario < 2; ++scenario) {
        const bool drains = scenario == 1;
        for (auto& W : worlds) build_world(W, wk);
        std::uint64_t compared = 0, exp_gained = 0, regen_skips = 0, drain_late = 0;
        for (int day = 0; day < days; ++day) {
            const DayPlan plan = plan_day(day, drains);
            set_day(day, wk, game_state);
            const std::int32_t engine = smt::engine_day(image, wk);
            for (int w = 0; w < 2; ++w) {
                apply_plan(worlds[w], plan, wk, day == 0);
                bind_world(w);
                check((w ? MH_EnableHook(MH_ALL_HOOKS) : MH_DisableHook(MH_ALL_HOOKS)) == MH_OK, "toggle hooks");
                const std::uint64_t skipped_before = smt::ship_regen_skipped();
                std::vector<std::uint8_t> was_skippable(ship_count);
                if (w) {
                    for (int s = 0; s < ship_count; ++s) {
                        const unsigned char* ship = worlds[1].ship(s);
                        const unsigned char* fleet = smt::ship_fleet(ship);
                        const unsigned char* owner = smt::country_by_id(image, wk, get<std::uint32_t>(fleet + L->fleet_owner_id));
                        was_skippable[s] = owner && smt::ship_at_full_strength(ship) && !smt::fleet_in_combat(fleet) &&
                                           smt::ai_cadence_skip(owner);
                    }
                }
                if (w && day % 7 == 3) {
                    // One day on four threads, as task 101 runs.
                    std::vector<std::thread> pool;
                    for (int t = 0; t < 4; ++t)
                        pool.emplace_back([t] { for (int s = t; s < ship_count; s += 4) update(worlds[1].ship(s)); });
                    for (auto& th : pool) th.join();
                } else {
                    for (int s = 0; s < ship_count; ++s) update(worlds[w].ship(s));
                }
                if (w) regen_skips += smt::ship_regen_skipped() - skipped_before;
                // Every skipped ship was one the policy allows: AI at peace on an off day, out of combat, full.
                if (w)
                    for (int s = 0; s < ship_count; ++s) {
                        const bool kept = !std::memcmp(worlds[1].ship(s) + L->hull_rate, worlds[0].ship(s) + L->hull_rate, 24);
                        if (!kept) {
                            check(was_skippable[s], "only a full AI ship at peace out of combat on its off day keeps its rates");
                            const unsigned char* fleet = smt::ship_fleet(worlds[1].ship(s));
                            const auto owner_id = get<std::uint32_t>(fleet + L->fleet_owner_id);
                            check(!smt::cadence_day(owner_id, engine, wk.cadence_days), "a kept rate is never on the owner's weekday");
                        }
                    }
                repair(worlds[w]);
            }
            for (int s = 0; s < ship_count; ++s) {
                if (!same_ship(worlds[0].ship(s), worlds[1].ship(s), false)) {
                    // Only the documented difference: a drain on a full AI ship at peace starts on its weekday.
                    check(drains, "every ship the game can see is equal to the unhooked engine's");
                    bool drained = false;
                    for (int k = 0; k < 3; ++k) drained |= true_rate[s][k] < 0;
                    check(drained, "a difference comes only from a drain on a ship that kept its rates");
                    ++drain_late;
                    std::memcpy(worlds[1].ship(s), worlds[0].ship(s), ship_size);   // resynchronise
                }
                exp_gained += get<std::int64_t>(worlds[0].ship(s) + ship_exp) != (s % 40) * one;
                ++compared;
            }
        }
        std::printf("scenario %s: %llu ship-days equal, %llu regen recomputes skipped, %llu ships gained experience, %llu late drains\n",
                    drains ? "drains" : "plain", static_cast<unsigned long long>(compared),
                    static_cast<unsigned long long>(regen_skips), static_cast<unsigned long long>(exp_gained),
                    static_cast<unsigned long long>(drain_late));
        check(regen_skips > 1000 && exp_gained > 50, "the run exercised skips and experience gains");
        if (drains) check(drain_late > 0, "the drain scenario shows its documented difference");
    }
    check(smt::ship_exp_skipped() > 0 && smt::ship_exp_passed() > 0, "experience: both zero-gain returns and real gains");
    check(regen_evaluations[1] < regen_evaluations[0], "fewer regen evaluations in the hooked world");

    // ---- targeted cases ------------------------------------------------------------------------------------------
    check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "hooks on");
    bind_world(1);
    World& W = worlds[1];
    build_world(W, wk);
    DayPlan plan = plan_day(0, false);
    for (int f = 0; f < fleet_count; ++f) { plan.combat_count[f] = 0; plan.combat_flag[f] = 0; }
    for (int s = 0; s < ship_count; ++s) for (int k = 0; k < 3; ++k) plan.damage[k][s] = 0;
    apply_plan(W, plan, wk, true);
    int ai = -1;
    for (int c = 1; c < country_count && ai < 0; ++c) if (!plan.human[c] && !plan.war[c]) ai = c;
    int off_day = 0;
    while (smt::cadence_day(0x3000000u + ai, off_day, wk.cadence_days)) ++off_day;
    set_day(off_day - 1000, wk, game_state);
    check(smt::engine_day(image, wk) == off_day, "off day");
    unsigned char* ship = W.ship(ai);  // ship `ai` sits in fleet `ai`, owned by country `ai`
    unsigned char* fleet = W.fleet(ai);
    check(smt::ship_fleet(ship) == fleet, "the ship's fleet by the engine's lookup");
    put<std::uint32_t>(ship + L->ship_fleet_id, 0x2000000u + ai);
    check(smt::ship_fleet(ship) == W.null_fleet, "a recycled fleet slot gives the null fleet");
    put<std::uint32_t>(ship + L->ship_fleet_id, 0x1000000u + fleet_count);
    check(smt::ship_fleet(ship) == W.null_fleet, "an index past the registry gives the null fleet");
    put<std::uint32_t>(ship + L->ship_fleet_id, 0x1000000u + ai);
    const std::size_t hp[3] = {L->hull, L->armor, L->shield};
    auto reset = [&] {
        for (int k = 0; k < 3; ++k) put<std::int64_t>(ship + hp[k], get<std::int64_t>(ship + (k == 0 ? L->hull_max : k == 1 ? L->armor_max : L->shield_max)));
        put<std::int64_t>(ship + L->armor_ratio, one); put<std::int64_t>(ship + L->shield_ratio, one);
        for (std::size_t r : {L->hull_rate, L->armor_rate, L->shield_rate}) put<std::int64_t>(ship + r, 7);
        put<std::int32_t>(W.combat.data() + ai * 0x400 + L->combat_count, 0); put<std::int32_t>(fleet + L->fleet_combat_flag, 0);
        put<std::int32_t>(W.country(ai) + wk.human_players_offset, 0); put<std::int32_t>(W.country(ai) + wk.at_war_offset, 0);
        put<std::uint32_t>(fleet + L->fleet_owner_id, 0x3000000u + ai);
        true_rate[ai][0] = true_rate[ai][1] = true_rate[ai][2] = 99;
    };
    auto kept = [&] { update(ship); return get<std::int64_t>(ship + L->hull_rate) == 7; };
    reset(); check(kept(), "a full AI ship at peace on an off day keeps its rates");
    reset(); put<std::int32_t>(W.country(ai) + wk.human_players_offset, 1); check(!kept(), "a human empire's ship recomputes");
    reset(); put<std::int32_t>(W.country(ai) + wk.at_war_offset, 2); check(!kept(), "an AI at war recomputes");
    reset(); put<std::int32_t>(W.combat.data() + ai * 0x400 + L->combat_count, 3); put<std::int32_t>(fleet + L->fleet_combat_flag, 1);
    check(!kept(), "a fleet in combat recomputes");
    // The engine's combat test needs both the participants and the flag; either alone is not combat.
    reset(); put<std::int32_t>(W.combat.data() + ai * 0x400 + L->combat_count, 3);
    check(kept(), "participants without the combat flag are not combat");
    reset(); put<std::int32_t>(fleet + L->fleet_combat_flag, 1);
    check(kept(), "the combat flag without participants is not combat");
    {
        const std::uint64_t skipped = smt::ship_exp_skipped();
        reset(); put<std::int32_t>(fleet + L->fleet_combat_flag, 1); update(ship);
        reset(); put<std::int32_t>(W.combat.data() + ai * 0x400 + L->combat_count, 3); update(ship);
        check(smt::ship_exp_skipped() == skipped + 2, "half a combat test gives a zero gain, which is skipped");
    }
    for (int k = 0; k < 3; ++k) {
        reset(); put<std::int64_t>(ship + hp[k], get<std::int64_t>(ship + hp[k]) - 1); check(!kept(), "a damaged ship recomputes");
    }
    reset(); put<std::int64_t>(ship + L->armor_ratio, one + 1); check(!kept(), "an armor cap above the maximum recomputes");
    reset(); put<std::int64_t>(ship + L->shield_ratio, one + 1); check(!kept(), "a shield cap above the maximum recomputes");
    for (std::size_t r : {L->hull_rate, L->armor_rate, L->shield_rate}) {
        reset(); put<std::int64_t>(ship + r, -1); update(ship);
        check(get<std::int64_t>(ship + r) == 99, "a negative kept rate recomputes");
    }
    reset(); put<std::uint32_t>(fleet + L->fleet_owner_id, 0x3000000u + 99); check(!kept(), "an unknown owner recomputes");
    reset(); set_day(off_day - 1000 + 1, wk, game_state);
    while (!smt::cadence_day(0x3000000u + ai, smt::engine_day(image, wk), wk.cadence_days))
        set_day(smt::engine_day(image, wk) - 1000 + 1, wk, game_state);
    check(!kept(), "the owner's weekday recomputes");
    set_day(off_day - 1000, wk, game_state);
    // The regen routine's other caller is never held.
    reset();
    reinterpret_cast<std::uintptr_t (*)(void*)>(regen)(ship);
    check(get<std::int64_t>(ship + L->hull_rate) == 99, "a call from anywhere but the update's own site recomputes");
    // Only the bits configured act.
    smt::configure_ship_daily(image, wk, *L, smt::ship_exp_idle);
    reset(); check(!kept(), "with ai_ship_regen_weekly off, rates are recomputed");
    smt::configure_ship_daily(image, wk, *L, smt::ai_ship_regen_weekly);
    const std::uint64_t before = smt::ship_exp_skipped();
    reset(); update(ship);
    check(smt::ship_exp_skipped() == before, "with ship_exp_idle off, the experience routine always runs");
    smt::configure_ship_daily(image, wk, *L, smt::ship_exp_idle | smt::ai_ship_regen_weekly);
    // Experience: in combat the engine's gain is added exactly; a zero define is a zero gain and is skipped.
    reset();
    put<std::int32_t>(W.combat.data() + ai * 0x400 + L->combat_count, 1); put<std::int32_t>(fleet + L->fleet_combat_flag, 1);
    put<std::int32_t>(ship + ship_component, 0);
    const std::int64_t xp = get<std::int64_t>(ship + ship_exp);
    update(ship);
    check(get<std::int64_t>(ship + ship_exp) == xp + 2 * one * 125000 / one, "in combat the engine adds gain x (1 + 0.25)");
    put<std::int64_t>(image + L->exp_gain_rva, 0);
    const std::uint64_t zero_before = smt::ship_exp_skipped();
    update(ship);
    check(smt::ship_exp_skipped() == zero_before + 1 && get<std::int64_t>(ship + ship_exp) == xp + 250000,
          "a zero SHIP_EXP_GAIN_COMBAT is skipped and changes nothing");
    put<std::int64_t>(image + L->exp_gain_rva, 2 * one);
    // The multiplayer guard: a multiplayer session never keeps a rate.
    reset();
    static unsigned char session[0x100];
    session[build->multiplayer.flag_offset] = 1;
    put<void*>(image + build->multiplayer.global_rva, session);
    check(!kept(), "in a multiplayer session rates are recomputed");
    put<void*>(image + build->multiplayer.global_rva, nullptr);
    reset(); check(kept(), "back in single-player, kept again");

    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    std::printf("ship_daily_test passed: %d fingerprint and layout mutations refused; experience skipped %llu, passed %llu; "
                "regen skipped %llu, passed %llu\n", mutations,
                static_cast<unsigned long long>(smt::ship_exp_skipped()), static_cast<unsigned long long>(smt::ship_exp_passed()),
                static_cast<unsigned long long>(smt::ship_regen_skipped()), static_cast<unsigned long long>(smt::ship_regen_passed()));
    return 0;
}
