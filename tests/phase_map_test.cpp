// The subsystem clock's phase map (research/Phase Clock.md): the build adapter's phase table against this build's code.
//
//   phase_map_test <build-id> <phase_map.bin>
//
// The fixture is written by tools/phase_map.py --fixture from the reviewed manifest: every phase routine and every
// site's caller, with its bytes. The test fails unless:
//   - the build carries the clock's 21 phases, in order, with unique names (the reader's columns are the same on every
//     build), none of them a column the clock writes for itself (outside, total, cpu, wait, clock, day) or `frame`;
//   - every phase routine and every site's caller is in the fixture and matches its reviewed size and SHA-256;
//   - every site lies inside its caller, and holds `call rel32` (E8) to its phase's routine;
//   - every phase has a subsystem, a positive daily call estimate, and a span place: an entry no feature detours, or at
//     least one site;
//   - the fixture holds nothing the table does not name;
//   - the daily call estimates add up to under 20,000 spans a day (the clock's overhead budget).
#include "build_adapter.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

static void check(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", why);
        std::exit(1);
    }
}

namespace {
const char* const expected_phases[] = {
    "tick", "tick/micro", "tick/ai", "tick/day", "day/countries", "day/country_pulses", "day/jobs", "day/fleets",
    "day/wars", "day/galactic_community", "tick/month", "tick/year", "parallel_for", "modifiers/flush", "script/events",
    "fleets/paths", "textures", "save", "frame/idler", "frame/gui", "frame/draw"};
// The clock's own CSV columns, and `frame`; no phase may take one of these names.
const char* const reserved_names[] = {"outside", "total", "cpu", "wait", "clock", "day", "frame"};
constexpr std::uint64_t span_budget_per_day = 20000;

std::map<std::uintptr_t, std::vector<unsigned char>> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input != nullptr, "open the phase map fixture");
    char magic[8];
    std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTPHM01", 8), "fixture magic");
    check(std::fread(&count, 4, 1, input) == 1 && count > 0 && count < 4096, "fixture routine count");
    std::map<std::uintptr_t, std::vector<unsigned char>> routines;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t rva = 0, size = 0;
        check(std::fread(&rva, 4, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && size > 0 && size < 0x100000,
              "fixture routine header");
        std::vector<unsigned char> code(size);
        check(std::fread(code.data(), 1, size, input) == size, "fixture routine bytes");
        check(routines.emplace(rva, std::move(code)).second, "each fixture routine once");
    }
    check(std::fgetc(input) == EOF, "nothing after the last fixture routine");
    std::fclose(input);
    return routines;
}

const std::vector<unsigned char>& matching(const std::map<std::uintptr_t, std::vector<unsigned char>>& routines,
                                           const smt::Routine& routine, std::set<std::uintptr_t>& used) {
    const auto found = routines.find(routine.rva);
    check(found != routines.end(), "every phase routine and caller is in the fixture");
    check(found->second.size() == routine.size &&
              smt::routine_matches(routine, found->second.data(), found->second.size()),
          "every phase routine and caller matches its reviewed size and SHA-256");
    used.insert(routine.rva);
    return found->second;
}
}  // namespace

int main(int argc, char** argv) {
    check(argc == 3, "usage: phase_map_test <build-id> <phase_map.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "the build id is known");
    const smt::PhaseMapLayout& map = build->phase_map;
    constexpr std::size_t expected_count = sizeof(expected_phases) / sizeof(expected_phases[0]);
    check(map.phases != nullptr && map.count == expected_count, "the build carries the clock's 21 phases");

    const auto routines = read_fixture(argv[2]);
    std::set<std::uintptr_t> used;
    std::set<std::string> names;
    std::uint64_t spans = 0, sites = 0;
    for (std::size_t i = 0; i < map.count; ++i) {
        const smt::PhaseEntry& phase = map.phases[i];
        check(phase.name && !std::strcmp(phase.name, expected_phases[i]), "the phases come in the clock's order");
        check(names.insert(phase.name).second, "phase names are unique");
        for (const char* reserved : reserved_names)
            check(std::strcmp(phase.name, reserved) != 0, "no phase takes a name the clock's CSV writes for itself");
        check(phase.subsystem && *phase.subsystem, "every phase names its subsystem");
        check(phase.entry_owner != nullptr, "entry_owner is a string, empty when nothing hooks the entry");
        check(phase.calls_per_day > 0, "every phase has a daily call estimate");
        check(!*phase.entry_owner || phase.site_count > 0 || !std::strcmp(phase.name, "save"),
              "a phase whose entry a feature owns has sites to time it at (the writer is reached through a pointer)");
        check(phase.site_count == 0 || phase.sites != nullptr, "sites point at their array");
        matching(routines, phase.routine, used);
        std::uintptr_t last = 0;
        for (std::size_t k = 0; k < phase.site_count; ++k) {
            const smt::PhaseSite& site = phase.sites[k];
            check(site.rva > last, "sites rise");
            last = site.rva;
            const auto& caller = matching(routines, site.caller, used);
            check(site.rva >= site.caller.rva && site.rva + 5 <= site.caller.rva + caller.size(), "a site lies inside its caller");
            const std::size_t at = site.rva - site.caller.rva;
            std::int32_t rel = 0;
            std::memcpy(&rel, caller.data() + at + 1, 4);
            check(caller[at] == 0xe8 && site.rva + 5 + static_cast<std::intptr_t>(rel) == phase.routine.rva,
                  "every site is a call rel32 to its phase's routine");
            ++sites;
        }
        spans += phase.calls_per_day;
    }
    check(used.size() == routines.size(), "the fixture holds nothing the table does not name");
    check(spans < span_budget_per_day, "the phases' daily calls stay under the clock's overhead budget");
    std::printf("phase map %s: %zu phases, %llu sites, %zu routines checked; about %llu spans a late-game day\n",
                build->id, map.count, static_cast<unsigned long long>(sites), routines.size(),
                static_cast<unsigned long long>(spans));
    return 0;
}
