// Feature fleet_upgrade_cache (bit 16777216): NFleetUtil::CanAffordUpgrade, the engine's CString append and the upgrade
// button's call site, extracted from the installed executable. The fingerprints are checked at the routines' own RVAs
// in a fake image. CanAffordUpgrade itself (2.5 KB of resource tables) is not run: a stand-in with the same contract
// prices a fleet against a treasury and writes its reason with the engine's own CString append, which runs here for
// real. The production detour sits on the stand-in; the button site is played by a call stub registered as the site.
// The policy is checked case by case, then by a differential run in which every answer, result and reason text, must
// equal the stand-in's own computation.
// Usage: fleet_upgrade_cache_test.exe <build-id> <fleet_upgrade_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "fleet_upgrade_cache.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Span { std::uint64_t site, rva; std::vector<unsigned char> code; };
const std::uint64_t rva_memcpy = P(0x21dcc30);

// ---- an engine CString: an MSVC string at +0x10 (text or pointer, size at +0x20, capacity at +0x28) -------------------
struct CString { unsigned char bytes[0x40]; };
static char text_storage[64][1024];
static int next_storage = 0;
static void make_string(CString& s, const char* initial = "") {
    std::memset(s.bytes, 0, sizeof(s.bytes));
    char* buffer = text_storage[next_storage++ % 64];
    const std::size_t length = std::strlen(initial), capacity = sizeof(text_storage[0]) - 1;
    std::memcpy(buffer, initial, length + 1);
    std::memcpy(s.bytes + 0x10, &buffer, 8);
    std::memcpy(s.bytes + 0x20, &length, 8);
    std::memcpy(s.bytes + 0x28, &capacity, 8);
}
static std::string text_of(const CString& s) {
    char* buffer;
    std::size_t length;
    std::memcpy(&buffer, s.bytes + 0x10, 8);
    std::memcpy(&length, s.bytes + 0x20, 8);
    return std::string(buffer, length);
}

// ---- the stand-in check: the treasury against the fleet's upgrade price; the reason through the engine's append ------
using Append = void* (*)(void*, const char*, std::size_t);
static Append engine_append = nullptr;
static std::int64_t treasury = 0;
static int afford_calls = 0;
struct Fleet { unsigned char bytes[0x400]; std::vector<std::uint32_t> ids; };
static std::int64_t price_of(const Fleet* f) {
    std::int64_t price = 0;
    for (std::uint32_t id : f->ids) price += 100 + id % 50;
    return price;
}
__attribute__((noinline)) static bool stand_in_afford(const void* fleet, void* reason) {
    ++afford_calls;
    asm volatile("");
    const auto* f = static_cast<const Fleet*>(fleet);
    const std::int64_t price = price_of(f);
    const bool result = price <= treasury;
    if (reason) {
        char text[96];
        const int n = std::snprintf(text, sizeof text, result ? "Upgrade cost %lld" : "Cannot afford: %lld of %lld",
                                    static_cast<long long>(price), static_cast<long long>(treasury));
        engine_append(reason, text, static_cast<std::size_t>(n));
    }
    return result;
}

static std::uint32_t arena[1 << 18];
static std::size_t arena_top = 0;
static void set_ships(Fleet& f, const std::vector<std::uint32_t>& ids) {
    f.ids = ids;
    std::uint32_t* data = arena + arena_top;
    check(arena_top + ids.size() + 1 <= sizeof(arena) / 4, "arena");
    std::memcpy(data, ids.data(), ids.size() * 4);
    arena_top += ids.size() + 1;
    const auto count = static_cast<std::int32_t>(ids.size());
    std::memcpy(f.bytes + 0x320, &data, 8);
    std::memcpy(f.bytes + 0x32c, &count, 4);
}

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
static smt::GuiInput input{1, 0};
static smt::GuiInput fake_input(std::uint64_t) { return input; }
static void press() { ++input.epoch; input.changed_ms = now_ms; }

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::fleet_upgrade_cache) && (build->features & smt::weekly_ai), "named build offers the upgrade cache");
    const auto& layout = build->fleet_upgrade_cache;
    check(layout.max_age_ms == 1000 && layout.settle_ms == 100 && layout.reason_text_offset == 0x10 && layout.site_count == 1 &&
          layout.ships_offset == 0x320 && layout.ship_count_offset == 0x32c, "reviewed policy and layout");
    FILE* input_file = std::fopen(argv[2], "rb");
    check(input_file, "open private fleet upgrade cache fixture");
    char magic[8];
    std::uint32_t size = 0, count = 0;
    check(std::fread(magic, 1, 8, input_file) == 8 && !std::memcmp(magic, "SMTUPG01", 8), "fixture header");
    check(std::fread(&size, 4, 1, input_file) == 1 && std::fread(&count, 4, 1, input_file) == 1 && size == layout.append.size, "append header");
    std::vector<unsigned char> append(size);
    check(std::fread(append.data(), 1, size, input_file) == size, "append bytes");
    std::vector<relocated::External> externals;
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, input_file) == 1 && std::fread(&e.offset, 4, 1, input_file) == 1 &&
              std::fread(&e.disp, 4, 1, input_file) == 1 && std::fread(&e.target, 8, 1, input_file) == 1 && e.disp + 4 <= size, "external");
        externals.push_back(e);
    }
    check(std::fread(&size, 4, 1, input_file) == 1 && size == layout.afford.size, "afford header");
    std::vector<unsigned char> afford(size);
    check(std::fread(afford.data(), 1, size, input_file) == size, "afford bytes");
    std::uint32_t site_count = 0;
    check(std::fread(&site_count, 4, 1, input_file) == 1 && site_count == 1, "site count");
    Span span;
    std::uint32_t length = 0;
    check(std::fread(&span.site, 8, 1, input_file) == 1 && std::fread(&span.rva, 8, 1, input_file) == 1 &&
          std::fread(&length, 4, 1, input_file) == 1 && length < 0x10000, "site header");
    span.code.resize(length);
    check(std::fread(span.code.data(), 1, length, input_file) == length && std::fgetc(input_file) == EOF, "site span and end");
    std::fclose(input_file);
    check(span.site == layout.sites[0].site && span.rva == layout.sites[0].routine.rva, "fixture site is the build's site");

    // Fingerprints through the production check, every routine at its own RVA in a fake image.
    std::uint64_t top = 0;
    for (std::uint64_t end : {layout.afford.rva + layout.afford.size, layout.append.rva + layout.append.size, span.rva + span.code.size()})
        if (end > top) top = end;
    const std::size_t image_size = (top + 0xfff) & ~std::uint64_t{0xfff};
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image + layout.afford.rva, afford.data(), afford.size());
    std::memcpy(image + layout.append.rva, append.data(), append.size());
    std::memcpy(image + span.rva, span.code.data(), span.code.size());
    check(!smt::fleet_upgrade_cache_routines_match(image, *build), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::fleet_upgrade_cache_routines_match(image, *build), "CanAffordUpgrade, the append and the button routine match");
    int mutations = 0;
    for (std::uint64_t at : {layout.afford.rva + 0x100, layout.append.rva + 0x20, span.rva + 0x40, span.site + 3}) {
        image[at] ^= 0x01;
        check(!smt::fleet_upgrade_cache_routines_match(image, *build), "a modified routine or call target is refused");
        image[at] ^= 0x01;
        ++mutations;
    }
    {
        smt::BuildAdapter off = *build;
        off.fleet_upgrade_cache.max_age_ms = 0;
        check(!smt::fleet_upgrade_cache_routines_match(image, off), "a layout without an age limit is refused");
        off = *build;
        off.fleet_upgrade_cache.append.size = 0;
        check(!smt::fleet_upgrade_cache_routines_match(image, off), "a layout without the append is refused");
        mutations += 2;
    }

    // The engine's CString append, relocated: memcpy is the only call an in-capacity append makes.
    relocated::Routine run;
    run.bind(rva_memcpy, reinterpret_cast<const void*>(&std::memcpy));
    engine_append = reinterpret_cast<Append>(run.load(append.data(), append.size(), layout.append.rva, externals));
    {
        CString s;
        make_string(s, "abc");
        engine_append(&s, "defgh", 5);
        check(text_of(s) == "abcdefgh", "the engine's append appends");
    }

    // The date the cache keys on, and a base that maps the layout's RVAs onto this test's objects.
    const auto& weekly = build->weekly_ai;
    static unsigned char state[0x400];
    static unsigned char* state_slot = state;
    auto set_day = [&](std::int32_t day) {
        const std::int32_t hours = weekly.date_epoch + day * weekly.hours_per_day;
        std::memcpy(state + weekly.date_offset, &hours, 4);
    };
    const auto base_address = reinterpret_cast<std::uintptr_t>(&state_slot) - weekly.game_state_global_rva;
    const auto* base = reinterpret_cast<const unsigned char*>(base_address);
    auto* stubs = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(stubs, "site stub");
    void* target = reinterpret_cast<void*>(&stand_in_afford);
    using Afford = bool (*)(const void*, void*);
    const auto button = reinterpret_cast<Afford>(stubs);
    const unsigned char* button_return = make_site(stubs, target);
    FlushInstructionCache(GetCurrentProcess(), stubs, 0x1000);
    const smt::GuiCallSite site{reinterpret_cast<std::uintptr_t>(button_return) - 5 - base_address, {}};
    smt::FleetUpgradeCacheLayout test_layout = layout;
    test_layout.append.rva = reinterpret_cast<std::uintptr_t>(engine_append) - base_address;
    test_layout.sites = &site;
    smt::configure_fleet_upgrade_cache(base, weekly, test_layout, &fake_clock, &fake_input);
    check(MH_Initialize() == MH_OK && MH_CreateHook(target, reinterpret_cast<void*>(&smt::can_afford_upgrade_entry),
                                                     reinterpret_cast<void**>(&smt::original_can_afford_upgrade)) == MH_OK &&
          MH_EnableHook(target) == MH_OK, "production detour on the stand-in check");
    Afford volatile direct = &stand_in_afford;
    struct Answer { bool result; std::string reason; };
    auto truth = [&](const Fleet& f, bool with_reason) {
        CString s;
        make_string(s);
        const bool r = smt::original_can_afford_upgrade(f.bytes, with_reason ? &s : nullptr);
        return Answer{r, with_reason ? text_of(s) : std::string()};
    };
    auto ask = [&](const Fleet& f, bool with_reason) {
        CString s;
        make_string(s);
        const bool r = button(f.bytes, with_reason ? &s : nullptr);
        return Answer{r, with_reason ? text_of(s) : std::string()};
    };
    auto same = [](const Answer& a, const Answer& b) { return a.result == b.result && a.reason == b.reason; };

    set_day(300);
    now_ms = 50000;
    treasury = 1000;
    static Fleet fleet;
    set_ships(fleet, {1, 2, 3});
    // The upgrade command's check (any other caller): always computed.
    int before = afford_calls;
    for (int i = 0; i < 3; ++i) { CString s; make_string(s); direct(fleet.bytes, &s); }
    check(afford_calls - before == 3 && smt::fleet_upgrade_cache_passed() == 3, "other callers always reach the engine");
    // The button: computed once, then kept with its reason text.
    const Answer expected = truth(fleet, true);
    check(expected.result && expected.reason.find("Upgrade cost") == 0, "the stand-in's answer");
    before = afford_calls;
    check(same(ask(fleet, true), expected) && afford_calls - before == 1, "first button call computes");
    now_ms += 400;
    check(same(ask(fleet, true), expected) && afford_calls - before == 1, "kept: same result, the same reason written by the append");
    check(same(ask(fleet, false), truth(fleet, false)) && afford_calls - before == 3, "without a reason: its own entry");
    check(same(ask(fleet, false), truth(fleet, false)) && afford_calls - before == 4, "without a reason: kept too");
    // A reason that already holds text is left to the engine (it appends).
    {
        CString s;
        make_string(s, "Prefix. ");
        before = afford_calls;
        button(fleet.bytes, &s);
        check(afford_calls - before == 1 && text_of(s) == "Prefix. " + expected.reason, "a reason with text: computed and appended");
    }
    // Inputs: a press asks again; an answer computed within the settle time is not kept.
    press();
    before = afford_calls;
    now_ms += 50;
    check(same(ask(fleet, true), expected) && afford_calls - before == 1, "after a press: computed");
    now_ms += 10;
    check(same(ask(fleet, true), expected) && afford_calls - before == 2, "within the settle time: computed again, nothing kept");
    now_ms += 100;
    check(same(ask(fleet, true), expected) && afford_calls - before == 3, "settled: computed");
    check(same(ask(fleet, true), expected) && afford_calls - before == 3, "settled: kept");
    // A purchase that changes the answer: once settled, the new answer, never the one from before the input.
    treasury = 10;
    press();
    now_ms += 150;
    check(same(ask(fleet, true), truth(fleet, true)) && !truth(fleet, true).result, "after a settled input: the new answer");
    treasury = 1000;
    press();
    now_ms += 150;
    check(same(ask(fleet, true), expected), "and back");
    before = afford_calls;
    // The ship count changing in place (the same array) asks again.
    {
        std::int32_t two = 2;
        std::memcpy(fleet.bytes + 0x32c, &two, 4);
        fleet.ids.resize(2);
        check(same(ask(fleet, true), truth(fleet, true)) && truth(fleet, true).reason != expected.reason, "a count changed in place: the new answer");
        set_ships(fleet, {1, 2, 3});
        before = afford_calls;
        check(same(ask(fleet, true), expected) && afford_calls - before == 1, "restored");
    }
    // Age, day, ships.
    before = afford_calls;
    check(same(ask(fleet, true), expected) && afford_calls == before, "kept again");
    now_ms += 1000;
    check(same(ask(fleet, true), expected) && afford_calls - before == 1, "1000 ms: computed again");
    set_day(301);
    check(same(ask(fleet, true), expected) && afford_calls - before == 2, "a new day: computed again");
    set_ships(fleet, {11, 12, 13});
    check(same(ask(fleet, true), truth(fleet, true)) && truth(fleet, true).reason != expected.reason,
          "a new ship array of the same size: the new answer at once");
    {
        // More fleets than slots on one shared ship array, each with its own price: a slot's entry belongs to one fleet.
        static Fleet crowd[64];
        for (std::size_t k = 0; k < 64; ++k) {
            set_ships(crowd[k], {static_cast<std::uint32_t>(k)});
            std::memcpy(crowd[k].bytes + 0x320, crowd[0].bytes + 0x320, 16);
        }
        for (int pass = 0; pass < 2; ++pass)
            for (auto& f : crowd) check(same(ask(f, true), truth(f, true)), "fleets sharing a slot and a ship array keep their own answers");
    }
    set_ships(fleet, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    const Answer bigger = truth(fleet, true);
    check(!bigger.result && same(ask(fleet, true), bigger), "a fleet that grew: the new answer at once");
    // The treasury changing inside the key (income, no input) shows within the age limit.
    treasury = 100000;
    check(same(ask(fleet, true), bigger), "a treasury change inside the key: the kept answer for now");
    now_ms += 1000;
    check(same(ask(fleet, true), truth(fleet, true)) && truth(fleet, true).result, "after the age limit: the new answer");
    // No game state: every call computes. Another thread: passed through.
    state_slot = nullptr;
    before = afford_calls;
    ask(fleet, true); ask(fleet, true);
    check(afford_calls - before == 2, "before a game state exists, every call computes");
    state_slot = state;
    button(fleet.bytes, nullptr);  // the key the second thread asks for is now kept
    before = afford_calls;
    button(fleet.bytes, nullptr);
    check(afford_calls == before, "kept on the GUI thread");
    struct Ask { Afford site; Fleet* fleet; } other{button, &fleet};
    HANDLE thread = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        auto* a = static_cast<Ask*>(p);
        a->site(a->fleet->bytes, nullptr);
        return 0;
    }, &other, 0, nullptr);
    check(thread && WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0, "second thread");
    CloseHandle(thread);
    check(afford_calls - before == 1, "a second thread is never answered from the cache");

    // Differential: 12 selected fleets, the treasury changing only with an input (a purchase) or a new day (income).
    static Fleet fleets[12];
    std::mt19937 random(777);
    for (auto& f : fleets) {
        std::vector<std::uint32_t> ids(1 + random() % 20);
        for (auto& i : ids) i = random() % 1000;
        set_ships(f, ids);
    }
    smt::configure_fleet_upgrade_cache(base, weekly, test_layout, &fake_clock, &fake_input);
    std::int32_t day = 500;
    set_day(day);
    std::uint64_t calls = 0;
    for (int step = 0; step < 30000; ++step) {
        if (step % 4 == 0) now_ms += 1;
        const unsigned r = random() % 1000;
        // A purchase about every 1.25 s of GUI time (4 asks a millisecond); income on a new day.
        if (step % 5000 == 2500) { treasury = random() % 4000; press(); }
        else if (r < 1) { treasury += 50; set_day(++day); }
        else if (r < 4) { Fleet& f = fleets[random() % 12]; auto ids = f.ids; ids.push_back(random() % 1000); set_ships(f, ids); }
        Fleet& f = fleets[random() % 12];
        const bool with_reason = random() % 4 != 0;
        const Answer got = ask(f, with_reason);
        ++calls;
        if (!same(got, truth(f, with_reason))) { std::fprintf(stderr, "step %d\n", step); check(false, "differential: a kept answer differs"); }
    }
    const std::uint64_t kept = smt::fleet_upgrade_cache_kept(), computed = smt::fleet_upgrade_cache_computed();
    if (kept + computed != calls || kept <= calls / 2)
        std::fprintf(stderr, "kept %llu computed %llu calls %llu\n", static_cast<unsigned long long>(kept),
                     static_cast<unsigned long long>(computed), static_cast<unsigned long long>(calls));
    check(kept + computed == calls && kept > calls / 2, "differential: every button call accounted, most kept");
    check(MH_DisableHook(target) == MH_OK && MH_RemoveHook(target) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    std::printf("PASS: fleet upgrade cache on %s: CanAffordUpgrade, the CString append and the upgrade button routine "
                "fingerprinted; the engine's append writes every kept reason; other callers always computed; kept per fleet "
                "and reason for under 1 s on one game day while no input happens, nothing kept within the settle time; second "
                "thread passed through; differential run %llu calls, %llu kept, all equal; %d mutations caught.\n",
                build->id, static_cast<unsigned long long>(calls), static_cast<unsigned long long>(kept), mutations);
}
