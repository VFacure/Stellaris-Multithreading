// Feature fleet_power_cache (bit 8388608): CFleet::CalcMilitaryPower and the 19 reviewed GUI call sites, extracted from
// the installed executable. The fingerprints are checked at the routines' own RVAs in a fake image. The engine's
// CalcMilitaryPower then runs here for real (its per-ship power call goes to a counting stub, the ship registry to a
// stand-in) behind the production detour. Two GUI sites are played by call stubs registered as sites; every other
// caller is this test's own code. The policy is checked case by case, then by a differential run against the
// unhooked engine.
// Usage: fleet_power_cache_test.exe <build-id> <fleet_power_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "activity_reading.hpp"
#include "build_adapter.hpp"
#include "fleet_power_cache.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <random>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Span { std::uint64_t site, rva; std::vector<unsigned char> code; };

// ---- the engine world CalcMilitaryPower touches -------------------------------------------------------------------
// global 0x3340f50 -> ship registry: +0x18 entries (16 bytes, object at +8), +0x20 count; a ship's full id at +0x18.
// global 0x333f4f8 -> the engine's null ship, used for a stale id. 0xdd0890 (ship, out, cached) -> out: one ship's power.
const std::uint64_t rva_registry = P(0x3340f50), rva_null_ship = P(0x333f4f8), rva_ship_power = P(0xdd0890);
constexpr int max_ships = 4096;
struct Ship { unsigned char bytes[0x40]; };
static Ship ships[max_ships], null_ship;
static unsigned char registry[0x40];
static unsigned char entries[max_ships * 16];
static std::int64_t power_of[max_ships];
static std::uint64_t ship_calls = 0;
static int cached_seen[2];
static std::int64_t* stub_ship_power(const unsigned char* ship, std::int64_t* out, std::uint64_t cached) {
    ++ship_calls;
    ++cached_seen[(cached & 0xff) ? 1 : 0];
    // A ship's cached value differs from its full recomputation by one here, so the two flags have different answers.
    *out = ship == null_ship.bytes ? 0 : power_of[(ship - ships[0].bytes) / static_cast<std::ptrdiff_t>(sizeof(Ship))] + ((cached & 0xff) ? 1 : 0);
    return out;
}

struct Fleet { unsigned char bytes[0x1300]; std::vector<std::uint32_t> ids; };
// Every new set of ships gets a fresh array, never reused, as the engine's array reallocates when it changes.
static std::uint32_t arena[1 << 20];
static std::size_t arena_top = 0;
static void set_ships(Fleet& f, const std::vector<std::uint32_t>& ids) {
    f.ids = ids;
    if (arena_top + f.ids.size() > sizeof(arena) / 4) { std::fprintf(stderr, "FAIL: arena\n"); std::exit(1); }
    std::uint32_t* data = arena + arena_top;
    std::memcpy(data, f.ids.data(), f.ids.size() * 4);
    arena_top += f.ids.size() + 1;
    const auto count = static_cast<std::int32_t>(f.ids.size());
    std::memcpy(f.bytes + 0x320, &data, 8);
    std::memcpy(f.bytes + 0x32c, &count, 4);
}

// A stand-in GUI call site: sub rsp,28h ; mov rax,target ; call rax ; add rsp,28h ; ret. The call returns to stub+16.
static unsigned char* make_site(unsigned char* at, void* target) {
    unsigned char* p = at;
    *p++ = 0x48; *p++ = 0x83; *p++ = 0xec; *p++ = 0x28;
    *p++ = 0x48; *p++ = 0xb8; std::memcpy(p, &target, 8); p += 8;
    *p++ = 0xff; *p++ = 0xd0;
    *p++ = 0x48; *p++ = 0x83; *p++ = 0xc4; *p++ = 0x28;
    *p++ = 0xc3;
    return at + 16;
}

static std::uint64_t now_ms = 0;
static std::uint64_t fake_clock() { return now_ms; }
using Power = std::int64_t* (*)(const void*, std::int64_t*, std::uint64_t, std::uint64_t);

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::fleet_power_cache) && (build->features & smt::weekly_ai), "named build offers the fleet power cache");
    const auto& layout = build->fleet_power_cache;
    check(layout.max_age_ms == 1000 && layout.ships_offset == 0x320 && layout.ship_count_offset == 0x32c && layout.site_count == 19,
          "reviewed policy and layout");
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private fleet power cache fixture");
    char magic[8];
    std::uint32_t size = 0, count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTPWR01", 8), "fixture header");
    check(std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size == layout.power.size, "power header");
    std::vector<unsigned char> power(size);
    check(std::fread(power.data(), 1, size, input) == size, "power bytes");
    std::vector<relocated::External> externals;
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
              std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
        externals.push_back(e);
    }
    std::uint32_t site_count = 0;
    check(std::fread(&site_count, 4, 1, input) == 1 && site_count == layout.site_count, "site count");
    std::vector<Span> spans(site_count);
    for (std::uint32_t i = 0; i < site_count; ++i) {
        std::uint32_t length = 0;
        check(std::fread(&spans[i].site, 8, 1, input) == 1 && std::fread(&spans[i].rva, 8, 1, input) == 1 &&
              std::fread(&length, 4, 1, input) == 1 && length < 0x10000, "site header");
        spans[i].code.resize(length);
        check(std::fread(spans[i].code.data(), 1, length, input) == length, "site span bytes");
        check(spans[i].site == layout.sites[i].site && spans[i].rva == layout.sites[i].routine.rva &&
              length == layout.sites[i].routine.size, "fixture site is the build's site");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);

    // Fingerprints through the production check, every routine at its own RVA in a fake image.
    std::uint64_t top = layout.power.rva + layout.power.size;
    for (const auto& s : spans) if (s.rva + s.code.size() > top) top = s.rva + s.code.size();
    const std::size_t image_size = (top + 0xfff) & ~std::uint64_t{0xfff};
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image + layout.power.rva, power.data(), power.size());
    for (const auto& s : spans) std::memcpy(image + s.rva, s.code.data(), s.code.size());
    check(!smt::fleet_power_cache_routines_match(image, *build), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READ, &old), "executable image");
    check(smt::fleet_power_cache_routines_match(image, *build), "the power routine and all 19 site routines match, each site calls it");
    int mutations = 0;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READWRITE, &old), "writable image");
    const std::uint64_t flips[] = {layout.power.rva + 0x40, spans[0].rva + spans[0].code.size() / 2, spans[18].rva,
                                   layout.sites[7].site, layout.sites[11].site + 2};
    for (std::uint64_t at : flips) {
        image[at] ^= 0x01;
        check(!smt::fleet_power_cache_routines_match(image, *build), "a modified routine, call opcode or call target is refused");
        image[at] ^= 0x01;
        ++mutations;
    }
    {
        smt::BuildAdapter off = *build;
        off.fleet_power_cache.max_age_ms = 0;
        check(!smt::fleet_power_cache_routines_match(image, off), "a layout without an age limit is refused");
        std::vector<smt::GuiCallSite> moved(layout.sites, layout.sites + layout.site_count);
        moved[3].site += 1;
        off = *build;
        off.fleet_power_cache.sites = moved.data();
        check(!smt::fleet_power_cache_routines_match(image, off), "a site that is not the call is refused");
        mutations += 2;
    }
    check(smt::fleet_power_cache_routines_match(image, *build), "image restored");

    // The engine's CalcMilitaryPower, relocated, with its per-ship power call on a stub and its globals on stand-ins.
    relocated::Routine run;
    run.bind(rva_ship_power, reinterpret_cast<const void*>(&stub_ship_power));
    auto* entry = run.load(power.data(), power.size(), layout.power.rva, externals);
    void* registry_pointer = registry;
    void* null_pointer = null_ship.bytes;
    void* entries_pointer = entries;
    const std::uint32_t registry_count = max_ships;
    std::memcpy(registry + 0x18, &entries_pointer, 8);
    std::memcpy(registry + 0x20, &registry_count, 4);
    for (std::uint32_t i = 0; i < max_ships; ++i) {
        const std::uint32_t id = i | (7u << 24);  // index in the low 24 bits, a generation above
        void* object = ships[i].bytes;
        std::memcpy(entries + i * 16 + 8, &object, 8);
        std::memcpy(ships[i].bytes + 0x18, &id, 4);
        power_of[i] = 1000 + 37 * i;
    }
    std::memcpy(run.data(rva_registry), &registry_pointer, 8);
    std::memcpy(run.data(rva_null_ship), &null_pointer, 8);
    auto engine = reinterpret_cast<Power>(entry);
    auto id = [](std::uint32_t i) { return i | (7u << 24); };
    static Fleet fleet;
    set_ships(fleet, {id(1), id(2), id(3), id(4), id(5)});
    std::int64_t out = 0;
    check(engine(fleet.bytes, &out, 1, 0) == &out && out == 5 * 1000 + 37 * 15 && ship_calls == 5, "the engine sums its ships");
    set_ships(fleet, {id(1), 99u | (3u << 24), id(5)});
    check(*engine(fleet.bytes, &out, 0, 1) == 2000 + 37 * 6 + 2 && cached_seen[1] == 3, "a stale ship id counts as the null ship; the flag reaches the ships");

    // The game date the cache keys on: the weekly AI layout's game state pointer, its date in hours.
    const auto& weekly = build->weekly_ai;
    static unsigned char state[0x400];
    check(weekly.date_offset + 4 <= sizeof(state) && weekly.hours_per_day > 0, "date layout fits the stand-in");
    static unsigned char* state_slot = state;
    auto set_day = [&](std::int32_t day) {
        const std::int32_t hours = weekly.date_epoch + day * weekly.hours_per_day;
        std::memcpy(state + weekly.date_offset, &hours, 4);
    };
    // The cache reads base + game_state_global_rva; the base is chosen so that lands on state_slot.
    const auto base = reinterpret_cast<const unsigned char*>(reinterpret_cast<std::uintptr_t>(&state_slot) - weekly.game_state_global_rva);
    auto* stubs = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(stubs, "site stubs");
    const auto site_a = reinterpret_cast<Power>(stubs), site_b = reinterpret_cast<Power>(stubs + 64);
    const unsigned char* return_a = make_site(stubs, entry);
    const unsigned char* return_b = make_site(stubs + 64, entry);
    FlushInstructionCache(GetCurrentProcess(), stubs, 0x1000);
    const smt::GuiCallSite sites[2] = {{reinterpret_cast<std::uintptr_t>(return_a) - 5 - reinterpret_cast<std::uintptr_t>(base), {}},
                                       {reinterpret_cast<std::uintptr_t>(return_b) - 5 - reinterpret_cast<std::uintptr_t>(base), {}}};
    smt::FleetPowerCacheLayout test_layout = layout;
    test_layout.sites = sites;
    test_layout.site_count = 2;
    smt::configure_fleet_power_cache(base, weekly, test_layout, &fake_clock);
    check(MH_Initialize() == MH_OK && MH_CreateHook(entry, reinterpret_cast<void*>(&smt::calc_military_power_entry),
                                                     reinterpret_cast<void**>(&smt::original_calc_military_power)) == MH_OK &&
          MH_EnableHook(entry) == MH_OK, "production detour on the engine's CalcMilitaryPower");
    auto truth = [&](const Fleet& f, std::uint64_t type, std::uint64_t cached) {
        std::int64_t value = 0;
        smt::original_calc_military_power(f.bytes, &value, type, cached);
        return value;
    };

    set_day(400);
    now_ms = 10000;
    set_ships(fleet, {id(10), id(11), id(12), id(13)});
    const std::int64_t expected = truth(fleet, 1, 0);
    // Not a GUI site: every call reaches the engine.
    std::uint64_t before = ship_calls;
    for (int i = 0; i < 3; ++i) check(*engine(fleet.bytes, &out, 1, 0) == expected, "other callers get the engine's value");
    check(ship_calls - before == 12 && smt::fleet_power_cache_passed() == 3, "other callers are never answered from the cache");
    {
        const ActivityReading a = activity_reading("fleet_power_cache");
        check(a.registered && a.work == 0 && a.other == 0 && a.declined == 0 && smt::fleet_power_cache_gui_passed() == 0,
              "the AI's and the simulation's calls are not the feature's chances: its activity line counts none of them");
    }
    // A GUI site: computed once, then kept.
    before = ship_calls;
    check(site_a(fleet.bytes, &out, 1, 0) == &out && out == expected, "first GUI call: the engine's value");
    check(ship_calls - before == 4, "first GUI call computes");
    now_ms += 500;
    out = 0;
    check(site_b(fleet.bytes, &out, 1, 0) == &out && out == expected && ship_calls - before == 4, "another GUI site, 500 ms later: kept, written to out");
    now_ms += 499;
    check(*site_a(fleet.bytes, &out, 1, 0) == expected && ship_calls - before == 4, "999 ms: still kept");
    now_ms += 1;
    check(*site_a(fleet.bytes, &out, 1, 0) == expected && ship_calls - before == 8, "1000 ms: computed again");
    // Each key part asks again.
    before = ship_calls;
    check(*site_a(fleet.bytes, &out, 0, 0) == truth(fleet, 0, 0) && *site_a(fleet.bytes, &out, 1, 1) == truth(fleet, 1, 1), "type and flag have their own answers");
    {
        // A fleet of kind 4 counts its ships only when asked for type 1; for type 0 the engine answers 0.
        static Fleet kind4;
        kind4.bytes[0x1280] = 4;
        set_ships(kind4, {id(40), id(41)});
        const std::int64_t whole = truth(kind4, 1, 0);
        check(whole > 0 && truth(kind4, 0, 0) == 0, "the engine's type rule for a kind-4 fleet");
        check(*site_a(kind4.bytes, &out, 1, 0) == whole && *site_a(kind4.bytes, &out, 0, 0) == 0 &&
              *site_b(kind4.bytes, &out, 1, 0) == whole && *site_b(kind4.bytes, &out, 0, 0) == 0, "each type keeps its own answer");
        // A type no reviewed site passes is never cached.
        before = ship_calls;
        site_a(fleet.bytes, &out, 2, 0);
        site_a(fleet.bytes, &out, 2, 0);
        check(ship_calls - before == 8, "a type other than 0 or 1 always reaches the engine");
    }
    before = ship_calls;
    check(*site_a(fleet.bytes, &out, 0, 0) == truth(fleet, 0, 0) && ship_calls - before == 4, "the other type is kept too");
    set_day(401);
    before = ship_calls;
    check(*site_a(fleet.bytes, &out, 1, 0) == expected && ship_calls - before == 4, "a new game day computes again");
    set_ships(fleet, {id(10), id(11), id(12), id(13), id(14)});
    check(*site_a(fleet.bytes, &out, 1, 0) == truth(fleet, 1, 0) && truth(fleet, 1, 0) != expected, "a ship added: the new sum at once");
    set_ships(fleet, {id(20), id(21), id(22), id(23), id(24)});
    check(*site_a(fleet.bytes, &out, 1, 0) == truth(fleet, 1, 0), "a new ship array of the same size: the new sum at once");
    // Display staleness is bounded: a ship's power changing inside the key shows within the age limit.
    power_of[20] += 5000;
    const std::int64_t fresh = truth(fleet, 1, 0);
    check(*site_a(fleet.bytes, &out, 1, 0) == fresh - 5000, "a changed ship inside the key: the kept value for now");
    now_ms += 1000;
    check(*site_a(fleet.bytes, &out, 1, 0) == fresh, "after the age limit: the new value");
    // Unknown date: no game state yet.
    state_slot = nullptr;
    before = ship_calls;
    site_a(fleet.bytes, &out, 1, 0);
    site_a(fleet.bytes, &out, 1, 0);
    check(ship_calls - before == 10, "before a game state exists, every call computes");
    state_slot = state;
    // Another thread through a GUI site: passed through.
    struct Ask { Power site; Fleet* fleet; std::int64_t value; } ask{site_a, &fleet, 0};
    site_a(fleet.bytes, &out, 1, 0);
    before = ship_calls;
    HANDLE thread = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        auto* a = static_cast<Ask*>(p);
        std::int64_t v = 0;
        a->site(a->fleet->bytes, &v, 1, 0);
        a->value = v;
        return 0;
    }, &ask, 0, nullptr);
    check(thread && WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0, "second thread");
    CloseHandle(thread);
    check(ask.value == fresh && ship_calls - before == 5, "a second thread is never answered from the cache");
    {
        // The GUI calls the cache could not take: two of type 2, two before a game state, one from another thread.
        const ActivityReading a = activity_reading("fleet_power_cache");
        check(a.declined == 5 && smt::fleet_power_cache_gui_passed() == 5 && smt::fleet_power_cache_passed() == 8,
              "a GUI call the cache could not take is declined in the activity line");
        check(a.work == smt::fleet_power_cache_kept() && a.other == smt::fleet_power_cache_computed() && a.work > 0,
              "the activity line's work is the kept GUI answers, its other the computed ones");
    }

    // Differential run: 300 fleets, random calls from both GUI sites, random ship changes, days and time. With ship
    // power fixed, every answer must equal the engine's own, and most must come from the cache.
    static Fleet fleets[300];
    std::mt19937 random(12345);
    for (auto& f : fleets) {
        std::vector<std::uint32_t> ids(1 + random() % 40);
        for (auto& i : ids) i = id(random() % max_ships);
        set_ships(f, ids);
        if (random() % 4 == 0) f.bytes[0x1280] = 4;  // some fleets answer 0 for type 0
    }
    smt::configure_fleet_power_cache(base, weekly, test_layout, &fake_clock);
    std::int32_t day = 900;
    set_day(day);
    std::uint64_t calls = 0;
    for (int step = 0; step < 40000; ++step) {
        Fleet& f = fleets[random() % 300];
        const unsigned r = random() % 1000;
        if (r < 4) {
            f.ids.push_back(id(random() % max_ships));
            set_ships(f, f.ids);
        } else if (r < 6 && f.ids.size() > 1) {
            f.ids.pop_back();
            set_ships(f, f.ids);
        }
        if (step % 5000 == 4999) set_day(++day);
        if (step % 8 == 0) now_ms += 1;  // a GUI asking a few thousand times a second
        const std::uint64_t type = random() % 2, cached = random() % 2;
        std::int64_t value = -1;
        (random() % 2 ? site_a : site_b)(f.bytes, &value, type, cached);
        ++calls;
        if (value != truth(f, type, cached)) { std::fprintf(stderr, "step %d\n", step); check(false, "differential: a cached answer differs from the engine"); }
    }
    const std::uint64_t kept = smt::fleet_power_cache_kept(), computed = smt::fleet_power_cache_computed();
    if (kept + computed != calls || kept <= calls / 2)
        std::fprintf(stderr, "kept %llu computed %llu calls %llu\n", static_cast<unsigned long long>(kept),
                     static_cast<unsigned long long>(computed), static_cast<unsigned long long>(calls));
    check(kept + computed == calls && kept > calls / 2, "differential: every GUI call accounted, most kept");

    // More fleets than table slots, all on one ship array, alternately kind 0 and kind 4 (which answers 0 for type 0):
    // fleets that share a slot are told apart by the fleet itself.
    {
        constexpr std::size_t crowd = 4096, stride = 0x1300;
        auto* room = static_cast<unsigned char*>(VirtualAlloc(nullptr, crowd * stride, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        check(room, "crowd of fleets");
        static Fleet holder;
        set_ships(holder, {id(50), id(51), id(52)});
        for (std::size_t k = 0; k < crowd; ++k) {
            std::memcpy(room + k * stride + 0x320, holder.bytes + 0x320, 16);
            room[k * stride + 0x1280] = (k & 1) ? 4 : 0;
        }
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t k = 0; k < crowd; ++k) {
                std::int64_t value = -1, engine_value = -1;
                site_a(room + k * stride, &value, 0, 0);
                smt::original_calc_military_power(room + k * stride, &engine_value, 0, 0);
                check(value == engine_value, "fleets sharing a slot and a ship array keep their own answers");
            }
        VirtualFree(room, 0, MEM_RELEASE);
    }

    // Mutation: a wrong ship count offset in the layout. A count changed in place (same array) then reads stale.
    {
        auto grow_in_place = [&](const smt::FleetPowerCacheLayout& cache) {
            smt::configure_fleet_power_cache(base, weekly, cache, &fake_clock);
            Fleet& f = fleets[0];
            set_ships(f, {id(30), id(31), id(32), id(33), id(34)});
            std::int32_t c = 1;
            std::memcpy(f.bytes + 0x32c, &c, 4);
            site_a(f.bytes, &out, 1, 0);
            c = 5;
            std::memcpy(f.bytes + 0x32c, &c, 4);
            return *site_a(f.bytes, &out, 1, 0) == truth(f, 1, 0);
        };
        smt::FleetPowerCacheLayout wrong = test_layout;
        wrong.ship_count_offset = 0x328;
        check(!grow_in_place(wrong), "mutation: without the count in the key a grown fleet reads stale");
        check(grow_in_place(test_layout), "the reviewed layout sees the count change");
        ++mutations;
    }
    check(MH_DisableHook(entry) == MH_OK && MH_RemoveHook(entry) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    check(!std::memcmp(entry, power.data(), 5), "CalcMilitaryPower's entry restored");
    std::printf("PASS: fleet power cache on %s: CalcMilitaryPower and %u GUI site routines fingerprinted; the engine's routine "
                "behind the production detour: other callers always computed, GUI calls kept per fleet, type and flag for "
                "under 1 s on one game day, recomputed on a new day, ship array or count; second thread passed through; "
                "differential run %llu calls, %llu kept, all equal to the engine; %d mutations caught.\n",
                build->id, site_count, static_cast<unsigned long long>(calls), static_cast<unsigned long long>(kept), mutations);
}
