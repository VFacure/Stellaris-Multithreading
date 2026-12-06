// The clock's install (phase_clock_install.hpp) through the real detour library, over this build's own phase routines.
//
//   phase_clock_install_test <build-id> <phase_map.bin>
//
// tools/phase_map.py --fixture writes every phase routine and every site's caller with its bytes. The test lays them at
// their RVAs in a stand-in image and installs the clock there as SMT_Initialize does, with MinHook, the thunk pages and
// the site patches all real. It fails unless:
//   - with `tick`'s routine changed, the clock declines: it says why, and leaves no entry detour and no site behind;
//   - with the reviewed code, every phase with a span place is armed (an entry detour where no feature owns the entry,
//     else its call sites), the start-up line names the phases left out, and every entry and site is in place after
//     MH_ApplyQueued and apply_phase_clock_sites;
//   - game days close through the real `tick` and `tick/day` entries (detour, thunk, relay, trampoline): the CSV gets one
//     row per closed day, with both phases' time and calls;
//   - the sites go back to their reviewed bytes on restore;
//   - with every feature that writes inside a phase routine or a site's caller turned on as SMT_Initialize turns it on
//     (the reviewed code patches through the patch writer; ship_step_skip's and aura_apply_skip's runs through their own
//     specs and the mid-hook writer; fleet_prefetch's and micro_prefetch's redirected calls through their own
//     preparations and the redirect writer), every phase with a span place is still armed and no site is left out: the clock
//     reads those routines beneath this DLL's own ranges (code_patch.hpp). tools/hook_overlaps.py fails when another
//     feature writes there (CLOCK_COVERED), so this list cannot fall behind;
//   - beside them, a byte that is not ours still leaves its phase out (one in tick/micro outside our runs; one inside a
//     run of ours in a caller, which leaves that caller's sites out), a range of ours on an entry's first bytes moves
//     that phase to its call sites, and a range of ours on a call site leaves that site out.
// `tick` and `tick/day` are driven through their real prologues: on both builds each opens with one 5-byte instruction
// that stores a register in its caller's shadow space, so the trampoline resumes at routine+5, where the test writes a
// jump to a stand-in body (the test checks that prologue first). The game is not launched.
#include "aura_apply_skip.hpp"
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include "fleet_prefetch.hpp"
#include "micro_prefetch.hpp"
#include "daily_ship_prefetch.hpp"
#include "combat_map_lean.hpp"
#include "fleet_loop5_prefetch.hpp"
#include "mid_hook.hpp"
#include "phase_clock.hpp"
#include "phase_clock_install.hpp"
#include "ship_step_skip.hpp"
#include "MinHook.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

static std::string stage = "start";
static void check(bool ok, const std::string& why) {
    if (ok) return;
    std::fprintf(stderr, "FAIL (%s): %s\n", stage.c_str(), why.c_str());
    std::exit(1);
}

namespace {
std::map<std::uint32_t, std::vector<unsigned char>> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input != nullptr, "open the phase map fixture");
    char magic[8];
    std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTPHM01", 8), "fixture magic");
    check(std::fread(&count, 4, 1, input) == 1 && count > 0 && count < 4096, "fixture routine count");
    std::map<std::uint32_t, std::vector<unsigned char>> routines;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t rva = 0, size = 0;
        check(std::fread(&rva, 4, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && size > 0 && size < 0x100000,
              "fixture routine header");
        std::vector<unsigned char> code(size);
        check(std::fread(code.data(), 1, size, input) == size, "fixture routine bytes");
        routines.emplace(rva, std::move(code));
    }
    std::fclose(input);
    return routines;
}

std::map<std::uint32_t, std::vector<unsigned char>> fixture;
std::size_t image_size = 0;

// The stand-in image: the fixture's routines at their RVAs, int3 everywhere else, executable as the game's code is.
unsigned char* make_image() {
    auto* base = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(base != nullptr, "the stand-in image");
    std::memset(base, 0xcc, image_size);
    for (const auto& [rva, code] : fixture) std::memcpy(base + rva, code.data(), code.size());
    return base;
}

std::string lines, csv;
void keep_line(const char* line) noexcept { lines += line; lines += '\n'; }
void keep_csv(const char* line, bool replace) noexcept {
    if (replace) csv.clear();
    csv += line;
    csv += '\n';
}
std::int32_t game_day = 1000;
std::int32_t read_day() noexcept { return game_day; }

// The stand-in bodies the trampolines resume into.
using Routine = void (*)(void*, void*, void*, void*);
Routine day_entry = nullptr;   // tick/day's entry in the stand-in image, through its detour
int sub_tick = 0;
volatile std::uint64_t sink = 0;
void spin(int n) {
    std::uint64_t x = sink;
    for (int i = 0; i < n; ++i) x = x * 6364136223846793005ull + 1;
    sink = x;
}
void tick_body(void*, void*, void*, void*) {
    if (sub_tick++ % 10 == 0) day_entry(nullptr, nullptr, nullptr, nullptr);
    spin(2000);
}
void day_body(void*, void*, void*, void*) { spin(20000); }

// Writes `mov rax, body; jmp rax` where the trampoline of `routine` resumes, after checking that the trampoline
// relocates exactly one 5-byte store of a register into the caller's shadow space (mov [rsp+disp8], r64).
void resume_into(const std::vector<unsigned char>& original, unsigned char* routine, Routine body, const char* name) {
    const unsigned char* p = original.data();
    check(p[0] == 0x48 && p[1] == 0x89 && (p[2] & 0xc7) == 0x44 && p[3] == 0x24,
          std::string(name) + " opens with mov [rsp+disp8], r64 (5 bytes), so its trampoline resumes at +5");
    unsigned char* at = routine + 5;
    at[0] = 0x48; at[1] = 0xb8;
    std::memcpy(at + 2, &body, 8);
    at[10] = 0xff; at[11] = 0xe0;
    FlushInstructionCache(GetCurrentProcess(), at, 12);
}

// The fixture routine that holds [rva, rva + length) whole, or 0.
std::uint32_t holder(std::uintptr_t rva, std::uint32_t length) {
    for (const auto& [begin, code] : fixture)
        if (rva >= begin && rva + length <= begin + code.size()) return begin;
    return 0;
}

// The features whose written ranges lie inside the fixture's routines (phase routines and site callers), written into
// `base` as SMT_Initialize writes them.
struct FeaturesOn {
    std::vector<smt::LivePatch> patches;      // the reviewed code patches
    smt::MidHook hooks[smt::ship_step_skip_runs + smt::aura_apply_skip_runs]{};
    std::size_t hook_count = 0;
    smt::CallRedirect redirects[smt::fleet_prefetch_sites + smt::micro_prefetch_sites + smt::daily_ship_prefetch_sites + smt::combat_map_lean_sites]{};   // fleet_prefetch's two, micro_prefetch's two
    std::size_t redirect_count = 0;
    std::uint32_t aura_dispatcher = 0;        // the routine holding aura_apply_skip's runs
    std::set<std::uint32_t> holders;          // every routine holding a range
    std::string names;
};
FeaturesOn turn_on_features(unsigned char* base, const smt::BuildAdapter& build) {
    FeaturesOn on;
    const auto name = [&](const std::string& n) {
        if (on.names.find(n) == std::string::npos) on.names += (on.names.empty() ? "" : ", ") + n;
    };
    for (std::size_t k = 0; k < build.code_patch_count; ++k) {
        const smt::CodePatch& patch = build.code_patches[k];
        const std::uint32_t in = holder(patch.site, patch.length);
        if (!in) continue;
        check(in == patch.routine.rva, std::string("code patch ") + patch.name + " lies in the routine it names");
        on.patches.push_back({base + patch.site, patch.length, patch.original, patch.patched});
        on.holders.insert(in);
        name(patch.name);
    }
    check(on.patches.empty() || smt::apply_live_patches(on.patches.data(), on.patches.size()),
          "the code patches inside the fixture's routines are written");
    std::vector<smt::MidHookSpec> specs;
    const auto inside = [&](const smt::MidSite& run) { return run.length && holder(run.site, run.length) == run.routine.rva; };
    const smt::ShipStepSkipLayout& ship = build.ship_step_skip;
    if (ship.micro.size && inside(ship.prepare) && inside(ship.serve)) {
        smt::MidHookSpec made[smt::ship_step_skip_runs];
        specs.insert(specs.end(), made, made + smt::ship_step_skip_specs(base, ship, made));
        on.holders.insert(ship.prepare.routine.rva);
        on.holders.insert(ship.serve.routine.rva);
        name("ship_step_skip");
    }
    const smt::AuraApplySkipLayout& aura = build.aura_apply_skip;
    if (aura.dispatcher.size && inside(aura.prepare) && inside(aura.serve)) {
        smt::MidHookSpec made[smt::aura_apply_skip_runs];
        specs.insert(specs.end(), made, made + smt::aura_apply_skip_specs(base, aura, made));
        on.holders.insert(aura.dispatcher.rva);
        on.aura_dispatcher = aura.dispatcher.rva;
        name("aura_apply_skip");
    }
    check(specs.size() == smt::ship_step_skip_runs + smt::aura_apply_skip_runs,
          "both offloads of the micro update write their runs inside the fixture's routines on this build");
    check(smt::prepare_mid_hooks(specs.data(), specs.size(), on.hooks) && smt::apply_mid_hooks(on.hooks, specs.size()),
          "the mid-routine runs are written");
    on.hook_count = specs.size();
    const smt::FleetPrefetchLayout& prefetch = build.fleet_prefetch;
    if (prefetch.micro.size && holder(prefetch.step_call, smt::direct_call_length) == prefetch.micro.rva &&
        holder(prefetch.apply_call, smt::direct_call_length) == prefetch.movement.rva) {
        smt::configure_fleet_prefetch(base, prefetch);
        smt::CallRedirect made[smt::fleet_prefetch_sites];
        on.redirect_count = smt::prepare_fleet_prefetch(base, prefetch, made);
        for (std::size_t k = 0; k < on.redirect_count; ++k) on.redirects[k] = made[k];
        check(on.redirect_count == smt::fleet_prefetch_sites && smt::apply_call_redirects(on.redirects, on.redirect_count),
              "the fleet prefetch's calls are redirected");
        on.holders.insert(prefetch.micro.rva);
        on.holders.insert(prefetch.movement.rva);
        name("fleet_prefetch");
    }
    check(on.redirect_count == smt::fleet_prefetch_sites || !prefetch.micro.size,
          "the fleet prefetch's calls lie inside the fixture's routines on this build");
    const smt::MicroPrefetchLayout& micro = build.micro_prefetch;
    if (micro.micro.size && holder(micro.engage_call, smt::direct_call_length) == micro.micro.rva &&
        holder(micro.alive_call, smt::direct_call_length) == micro.micro.rva) {
        smt::configure_micro_prefetch(base, micro);
        smt::CallRedirect made[smt::micro_prefetch_sites];
        check(smt::prepare_micro_prefetch(base, micro, made) == smt::micro_prefetch_sites &&
                  smt::apply_call_redirects(made, smt::micro_prefetch_sites),
              "the micro prefetch's calls are redirected");
        for (const smt::CallRedirect& r : made) on.redirects[on.redirect_count++] = r;
        on.holders.insert(micro.micro.rva);
        name("micro_prefetch");
    }
    check(on.redirect_count == smt::fleet_prefetch_sites + smt::micro_prefetch_sites || !micro.micro.size,
          "the micro prefetch's calls lie inside the fixture's routines on this build");
    const smt::CombatMapLeanLayout& map = build.combat_map_lean;
    const std::size_t before_map = on.redirect_count;
    if (map.micro.size && holder(map.lookup_call, smt::direct_call_length) == map.micro.rva &&
        holder(map.missile_call, smt::direct_call_length) == map.micro.rva) {
        smt::configure_combat_map_lean(base, map);
        // With the fifth loop's read-ahead offered, the shared lookup site is written chained through its relay.
        const bool loop5 = build.fleet_loop5_prefetch.micro.size != 0;
        if (loop5) smt::configure_fleet_loop5_prefetch(base, build.fleet_loop5_prefetch,
                                                       reinterpret_cast<const void*>(&smt_combat_map_lookup));
        smt::CallRedirect made[smt::combat_map_lean_sites];
        check(smt::prepare_combat_map_lean(base, map, made, loop5 ? smt::fleet_loop5_prefetch_relay_address() : nullptr) ==
                  smt::combat_map_lean_sites &&
                  smt::apply_call_redirects(made, smt::combat_map_lean_sites),
              "the combat map's calls are redirected");
        for (const smt::CallRedirect& r : made) on.redirects[on.redirect_count++] = r;
        on.holders.insert(map.micro.rva);
        name("combat_map_lean");
        if (loop5) name("fleet_loop5_prefetch");
    }
    check(on.redirect_count == before_map + smt::combat_map_lean_sites || !map.micro.size,
          "the combat map's calls lie inside the fixture's routines on this build");
    const smt::DailyShipPrefetchLayout& day = build.daily_ship_prefetch;
    const std::size_t before_day = on.redirect_count;
    if (day.day.size && holder(day.ship_call, smt::direct_call_length) == day.day.rva) {
        smt::configure_daily_ship_prefetch(base, day, build.ship_daily, build.weekly_ai, build.fleet_hibernate.fleet_flags);
        smt::CallRedirect made[smt::daily_ship_prefetch_sites];
        check(smt::prepare_daily_ship_prefetch(base, day, made) == smt::daily_ship_prefetch_sites &&
                  smt::apply_call_redirects(made, smt::daily_ship_prefetch_sites),
              "the daily ship prefetch's call is redirected");
        for (const smt::CallRedirect& r : made) on.redirects[on.redirect_count++] = r;
        on.holders.insert(day.day.rva);
        name("daily_ship_prefetch");
    }
    check(on.redirect_count == before_day + smt::daily_ship_prefetch_sites || !day.day.size,
          "the daily ship prefetch's call lies inside the fixture's routines on this build");
    return on;
}

// The CSV's cells by column name, for each day row.
std::vector<std::map<std::string, std::string>> csv_rows() {
    std::vector<std::string> text;
    for (std::size_t at = 0, end; at < csv.size(); at = end + 1) {
        end = csv.find('\n', at);
        if (end == std::string::npos) end = csv.size();
        text.push_back(csv.substr(at, end - at));
    }
    const auto cells = [](const std::string& line) {
        std::vector<std::string> out;
        for (std::size_t at = 0, end;; at = end + 1) {
            end = line.find(',', at);
            out.push_back(line.substr(at, end == std::string::npos ? std::string::npos : end - at));
            if (end == std::string::npos) break;
        }
        return out;
    };
    std::vector<std::map<std::string, std::string>> rows;
    check(text.size() >= 2 && text[0].rfind("# phase_clock 1;", 0) == 0, "the CSV starts with its header");
    const auto names = cells(text[1]);
    for (std::size_t i = 2; i < text.size(); ++i) {
        if (text[i].empty()) continue;
        const auto values = cells(text[i]);
        check(values.size() == names.size(), "every row has a cell per column");
        std::map<std::string, std::string> row;
        for (std::size_t c = 0; c < names.size(); ++c) row[names[c]] = values[c];
        rows.push_back(row);
    }
    return rows;
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: phase_clock_install_test <build-id> <phase_map.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr && build->phase_map.phases && build->phase_map.count, "the build has a phase map");
    const smt::PhaseMapLayout& map = build->phase_map;
    fixture = read_fixture(argv[2]);
    for (const auto& [rva, code] : fixture) image_size = std::max<std::size_t>(image_size, rva + code.size());
    image_size = (image_size + 0xffff) & ~std::size_t{0xffff};
    std::size_t tick = map.count, day = map.count, expected_armed = 0;
    std::string expected_left_out;
    for (std::size_t i = 0; i < map.count; ++i) {
        const smt::PhaseEntry& phase = map.phases[i];
        if (!std::strcmp(phase.name, "tick")) tick = i;
        if (!std::strcmp(phase.name, "tick/day")) day = i;
        check(fixture.count(phase.routine.rva) == 1, std::string("the fixture holds ") + phase.name);
        if (!phase.entry_owner || !*phase.entry_owner || phase.site_count) ++expected_armed;
        else expected_left_out += (expected_left_out.empty() ? "" : ", ") + std::string(phase.name);
    }
    check(tick < map.count && day < map.count, "the map has tick and tick/day");
    check(MH_Initialize() == MH_OK, "the detour library starts");
    smt::PhaseClockInstall result{};

    stage = "tick's routine changed: the clock declines";
    {
        unsigned char* base = make_image();
        base[map.phases[tick].routine.rva + 7] ^= 0xff;
        check(!smt::install_phase_clock(base, map, &read_day, &keep_csv, &keep_line, result), "the install declines");
        check(lines.find("phase_clock: tick left out: its routine is not the reviewed code") != std::string::npos &&
                  lines.find("phase_clock: off: `tick` has no span, so no game day can close") != std::string::npos,
              "it says why:\n" + lines);
        check(MH_ApplyQueued() == MH_OK && smt::apply_phase_clock_sites(), "nothing left to apply fails");
        for (std::size_t i = 0; i < map.count; ++i) {
            const smt::PhaseEntry& phase = map.phases[i];
            if (i == tick || (phase.entry_owner && *phase.entry_owner)) continue;
            check(!std::memcmp(base + phase.routine.rva, fixture[phase.routine.rva].data(), 5),
                  std::string("no entry detour is left on ") + phase.name);
        }
        for (const auto& [rva, code] : fixture)
            if (rva != map.phases[tick].routine.rva)
                check(!std::memcmp(base + rva, code.data(), code.size()), "no site or routine byte is changed");
    }

    stage = "every feature writing inside a phase routine or a caller is on: every phase with a span place is armed";
    std::size_t micro = map.count, year = map.count, parallel = map.count;
    for (std::size_t i = 0; i < map.count; ++i) {
        if (!std::strcmp(map.phases[i].name, "tick/micro")) micro = i;
        if (!std::strcmp(map.phases[i].name, "tick/year")) year = i;
        if (!std::strcmp(map.phases[i].name, "parallel_for")) parallel = i;
    }
    check(micro < map.count && year < map.count && parallel < map.count, "the map has tick/micro, tick/year and parallel_for");
    smt::PhaseClockInstall on{};
    FeaturesOn features;
    {
        lines.clear();
        unsigned char* base = make_image();
        features = turn_on_features(base, *build);
        check(features.holders.count(map.phases[micro].routine.rva) == 1, "a feature writes inside tick/micro's routine");
        check(smt::install_phase_clock(base, map, &read_day, &keep_csv, &keep_line, on),
              "the install arms the clock with " + features.names + " on:\n" + lines);
        check(on.armed == expected_armed && on.sites_left_out == 0,
              "armed " + std::to_string(on.armed) + " of " + std::to_string(on.phases) + ", expected " +
                  std::to_string(expected_armed) + "; sites left out " + std::to_string(on.sites_left_out) + " (" +
                  features.names + " on)\n" + lines);
        check(lines.find("left out: " + (expected_left_out.empty() ? std::string("none") : expected_left_out) + ";") !=
                  std::string::npos && lines.find("not the reviewed code") == std::string::npos,
              "only the phases with no span place are left out:\n" + lines);
        std::size_t routines = 0, callers = 0;
        for (std::size_t i = 0; i < map.count; ++i) {
            const smt::PhaseEntry& phase = map.phases[i];
            if (features.holders.count(phase.routine.rva)) {
                ++routines;
                check(lines.find(std::string("phase_clock: ") + phase.name + ": its routine holds ") != std::string::npos,
                      std::string("the log names ") + phase.name + " as checked beneath our ranges:\n" + lines);
            }
            if (phase.entry_owner && *phase.entry_owner)
                for (std::size_t s = 0; s < phase.site_count; ++s) callers += features.holders.count(phase.sites[s].caller.rva);
        }
        check(on.routines_beneath == routines && on.callers_beneath == callers && routines > 0,
              "routines beneath our ranges " + std::to_string(on.routines_beneath) + " (expected " + std::to_string(routines) +
                  "), callers " + std::to_string(on.callers_beneath) + " (expected " + std::to_string(callers) + ")");
        check(MH_ApplyQueued() == MH_OK && smt::apply_phase_clock_sites(), "the entries and sites are written beside the features");
        check(smt::apply_phase_clock_sites(true), "the sites are restored");
        check(smt::apply_mid_hooks(features.hooks, features.hook_count, true) &&
                  (!features.redirect_count || smt::apply_call_redirects(features.redirects, features.redirect_count, true)) &&
                  (features.patches.empty() || smt::apply_live_patches(features.patches.data(), features.patches.size(), true)),
              "the features' ranges are restored");
        check(smt::our_ranges_in(base, image_size) == 0, "no range of this image stays recorded once restored");
        for (std::size_t h = 0; h < features.hook_count; ++h) {
            const std::uint32_t rva = static_cast<std::uint32_t>(features.hooks[h].site - base), in = holder(rva, features.hooks[h].length);
            check(!std::memcmp(features.hooks[h].site, fixture[in].data() + (rva - in), features.hooks[h].length),
                  "each run holds its reviewed bytes again");
        }
    }

    stage = "a byte that is not ours keeps its phase out; ranges of ours on an entry, a call site or a caller";
    {
        lines.clear();
        unsigned char* base = make_image();
        const FeaturesOn again = turn_on_features(base, *build);
        std::size_t flush = map.count, events = map.count, paths = map.count;
        for (std::size_t i = 0; i < map.count; ++i) {
            if (!std::strcmp(map.phases[i].name, "modifiers/flush")) flush = i;
            if (!std::strcmp(map.phases[i].name, "script/events")) events = i;
            if (!std::strcmp(map.phases[i].name, "fleets/paths")) paths = i;
        }
        check(flush < map.count && events < map.count && paths < map.count, "the map has modifiers/flush, script/events, fleets/paths");
        const auto at_entry = [&](std::size_t i) { return !map.phases[i].entry_owner || !*map.phases[i].entry_owner; };
        check(!at_entry(micro) && !at_entry(flush) && !at_entry(events) && !at_entry(paths) && map.phases[flush].site_count &&
                  map.phases[events].site_count > 1 && map.phases[paths].site_count,
              "modifiers/flush, script/events and fleets/paths are timed at their call sites");
        static const std::uint8_t traps[5] = {0xcc, 0xcc, 0xcc, 0xcc, 0xcc};
        // A range of ours: five int3 bytes at `rva`, written through the patch writer.
        std::vector<smt::LivePatch> ranges;
        const auto ours = [&](std::uint32_t rva) {
            const std::uint32_t in = holder(rva, 5);
            check(in != 0, "a range of ours inside a fixture routine");
            ranges.push_back({base + rva, 5, fixture[in].data() + (rva - in), traps});
            check(smt::apply_live_patches(&ranges.back(), 1), "a range of ours is written");
        };
        // Five bytes of a routine past its prologue that hold no call site of any phase and no range of ours.
        const auto free_spot = [&](std::uint32_t rva) {
            const std::size_t size = fixture[rva].size();
            for (std::uint32_t off = 32; off + 5 <= size; ++off) {
                bool clear = smt::our_ranges_in(base + rva + off, 5) == 0;
                for (std::size_t i = 0; i < map.count && clear; ++i)
                    for (std::size_t s = 0; s < map.phases[i].site_count && clear; ++s)
                        clear = map.phases[i].sites[s].rva + 5 <= rva + off || map.phases[i].sites[s].rva >= rva + off + 5;
                if (clear) return rva + off;
            }
            check(false, "a free spot in a routine");
            return 0u;
        };
        // 1. tick/micro: a byte outside our runs.
        const std::uint32_t micro_rva = map.phases[micro].routine.rva;
        check(smt::our_ranges_in(base + micro_rva + 7, 1) == 0, "tick/micro's byte 7 is not ours");
        base[micro_rva + 7] ^= 0xff;
        // 2. modifiers/flush: a range of ours inside its routine, then a byte of that range changed by someone else.
        const std::uint32_t flush_spot = free_spot(map.phases[flush].routine.rva);
        ours(flush_spot);
        base[flush_spot + 2] ^= 0xff;
        // 3. tick/year (timed at its entry): a range of ours on its first bytes.
        const smt::PhaseEntry& year_phase = map.phases[year];
        check(at_entry(year) && year_phase.site_count > 0 && !again.holders.count(year_phase.routine.rva),
              "tick/year is timed at its entry and has a call site");
        ours(year_phase.routine.rva);
        // 4. script/events: a range of ours over one of its call sites, the call's own bytes.
        const smt::PhaseSite& owned = map.phases[events].sites[0];
        static std::uint8_t call_bytes[5];
        std::memcpy(call_bytes, base + owned.rva, 5);
        ranges.push_back({base + owned.rva, 5, call_bytes, call_bytes});
        check(smt::apply_live_patches(&ranges.back(), 1), "a range of ours on a call site");
        // 5. fleets/paths: a range of ours inside the caller of its first site, the call left alone.
        const std::uint32_t path_caller = map.phases[paths].sites[0].caller.rva;
        check(path_caller != owned.caller.rva, "the two callers differ");
        ours(free_spot(path_caller));
        // What the install should find, from the ranges recorded now.
        std::size_t routines = 0, callers = 0, timed_at_sites = 0;
        for (std::size_t i = 0; i < map.count; ++i) {
            const smt::PhaseEntry& phase = map.phases[i];
            if (i == micro || i == flush) continue;
            routines += smt::our_ranges_in(base + phase.routine.rva, phase.routine.size) != 0;
            if (at_entry(i) && i != year) continue;
            for (std::size_t s = 0; s < phase.site_count; ++s) {
                if (&phase.sites[s] == &owned) continue;
                ++timed_at_sites;
                callers += smt::our_ranges_in(base + phase.sites[s].caller.rva, phase.sites[s].caller.size) != 0;
            }
        }
        smt::PhaseClockInstall off{};
        check(smt::install_phase_clock(base, map, &read_day, &keep_csv, &keep_line, off), "the install arms the clock:\n" + lines);
        check(lines.find("phase_clock: tick/micro left out: its routine is not the reviewed code") != std::string::npos &&
                  lines.find("phase_clock: modifiers/flush left out: its routine is not the reviewed code") != std::string::npos,
              "a byte not ours outside our ranges, and one inside a range of ours, each leave their phase out:\n" + lines);
        check(off.armed == on.armed - 2 && off.entries == on.entries - 1 && off.sites_left_out == 1 && off.sites == timed_at_sites,
              "armed " + std::to_string(off.armed) + " (expected " + std::to_string(on.armed - 2) + "), entries " +
                  std::to_string(off.entries) + " (expected " + std::to_string(on.entries - 1) + "), sites " +
                  std::to_string(off.sites) + " (expected " + std::to_string(timed_at_sites) + "), left out " +
                  std::to_string(off.sites_left_out) + " (expected 1)\n" + lines);
        check(off.routines_beneath == routines && off.callers_beneath == callers && callers > 0,
              "routines beneath our ranges " + std::to_string(off.routines_beneath) + " (expected " + std::to_string(routines) +
                  "), callers " + std::to_string(off.callers_beneath) + " (expected " + std::to_string(callers) + ")");
        check(MH_ApplyQueued() == MH_OK && !std::memcmp(base + year_phase.routine.rva, traps, 5),
              "no entry detour is placed over a range of ours");
        check(smt::apply_phase_clock_sites() && !std::memcmp(base + owned.rva, call_bytes, 5),
              "no call site under a range of ours is redirected");
    }

    stage = "the reviewed code: every phase with a span place is armed";
    lines.clear();
    unsigned char* base = make_image();
    check(smt::install_phase_clock(base, map, &read_day, &keep_csv, &keep_line, result), "the install arms the clock:\n" + lines);
    check(result.armed == expected_armed && result.sites_left_out == 0,
          "armed " + std::to_string(result.armed) + " of " + std::to_string(result.phases) + ", expected " +
              std::to_string(expected_armed) + "; sites left out " + std::to_string(result.sites_left_out) + "\n" + lines);
    check(lines.find("left out: " + (expected_left_out.empty() ? std::string("none") : expected_left_out) + ";") !=
              std::string::npos,
          "the start-up line names the phases left out (" + expected_left_out + "):\n" + lines);
    check(lines.find("left out: its entry cannot be detoured") == std::string::npos, "every entry detour is created:\n" + lines);
    check(MH_ApplyQueued() == MH_OK && smt::apply_phase_clock_sites(), "the entries and sites are written");
    std::size_t entries = 0, sites = 0;
    for (std::size_t i = 0; i < map.count; ++i) {
        const smt::PhaseEntry& phase = map.phases[i];
        unsigned char* routine = base + phase.routine.rva;
        if (!phase.entry_owner || !*phase.entry_owner) {
            check(routine[0] == 0xe9, std::string("the entry detour is in place on ") + phase.name);
            ++entries;
            continue;
        }
        for (std::size_t s = 0; s < phase.site_count; ++s) {
            unsigned char* at = base + phase.sites[s].rva;
            std::int32_t rel = 0;
            std::memcpy(&rel, at + 1, 4);
            MEMORY_BASIC_INFORMATION info{};
            check(at[0] == 0xe8 && at + 5 + rel != routine && VirtualQuery(at + 5 + rel, &info, sizeof info) &&
                      (info.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)),
                  std::string("each site of ") + phase.name + " calls an executable thunk");
            ++sites;
        }
    }
    check(entries == result.entries && sites == result.sites, "the entries and sites in place are the ones counted");

    stage = "game days close through the real tick and tick/day entries";
    for (std::size_t i = 0; i < map.count; ++i)
        for (std::size_t s = 0; s < map.phases[i].site_count; ++s)
            for (const std::size_t driven : {tick, day}) {
                const std::uint32_t from = map.phases[driven].routine.rva + 5, site = map.phases[i].sites[s].rva;
                check(site + 5 <= from || site >= from + 12, "no call site lies under the stand-in jump");
            }
    resume_into(fixture[map.phases[tick].routine.rva], base + map.phases[tick].routine.rva, &tick_body, "tick");
    resume_into(fixture[map.phases[day].routine.rva], base + map.phases[day].routine.rva, &day_body, "tick/day");
    day_entry = reinterpret_cast<Routine>(base + map.phases[day].routine.rva);
    const auto tick_entry = reinterpret_cast<Routine>(base + map.phases[tick].routine.rva);
    constexpr int days = 12;
    for (int d = 0; d < days; ++d) {
        game_day = 1000 + d;
        for (int k = 0; k < 10; ++k) tick_entry(nullptr, nullptr, nullptr, nullptr);
    }
    smt::phase_clock_flush();
    const auto rows = csv_rows();
    const std::string tick_name = map.phases[tick].name, day_name = map.phases[day].name;
    check(rows.size() == days - 1, "a row per closed day: " + std::to_string(rows.size()) + " of " + std::to_string(days - 1));
    for (const auto& row : rows) {
        check(row.at("day") != "" && std::atof(row.at(tick_name + "_us").c_str()) > 0 &&
                  std::atof(row.at(day_name + "_us").c_str()) > 0,
              "each day has tick's and tick/day's time: day " + row.at("day"));
        check(row.at(tick_name + "_calls") == "10" && row.at(day_name + "_calls") == "1",
              "each day counts ten ticks and one daily update: day " + row.at("day"));
    }

    stage = "the sites are restored";
    check(smt::apply_phase_clock_sites(true), "restore");
    for (std::size_t i = 0; i < map.count; ++i)
        for (std::size_t s = 0; s < map.phases[i].site_count; ++s) {
            const std::uint32_t site = map.phases[i].sites[s].rva;
            const std::uint32_t caller = map.phases[i].sites[s].caller.rva;
            check(!std::memcmp(base + site, fixture[caller].data() + (site - caller), 5),
                  std::string("each site of ") + map.phases[i].name + " is back");
        }
    std::printf("PASS: phase clock install on %s through the real detour library: tick changed, the clock declines and "
                "leaves nothing; reviewed code, %zu of %zu phases armed (%zu entry detours, %zu call sites; left out: %s), "
                "%d game days closed through the real tick and tick/day entries, sites restored; with %s on, %zu of %zu "
                "armed and no site left out (%zu routines read beneath our ranges), restored to the reviewed bytes; a "
                "byte not ours and a changed range of ours each leave their phase out, a range of ours moves an entry to "
                "its site and leaves a site out. Game not launched.\n",
                build->id, result.armed, result.phases, result.entries, result.sites,
                expected_left_out.empty() ? "none" : expected_left_out.c_str(), days - 1, features.names.c_str(), on.armed,
                on.phases, on.routines_beneath);
    return 0;
}
