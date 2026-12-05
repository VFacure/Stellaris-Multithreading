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
//   - the sites go back to their reviewed bytes on restore.
// `tick` and `tick/day` are driven through their real prologues: on both builds each opens with one 5-byte instruction
// that stores a register in its caller's shadow space, so the trampoline resumes at routine+5, where the test writes a
// jump to a stand-in body (the test checks that prologue first). The game is not launched.
#include "build_adapter.hpp"
#include "phase_clock.hpp"
#include "phase_clock_install.hpp"
#include "MinHook.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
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
                "%d game days closed through the real tick and tick/day entries, sites restored. Game not launched.\n",
                build->id, result.armed, result.phases, result.entries, result.sites,
                expected_left_out.empty() ? "none" : expected_left_out.c_str(), days - 1);
    return 0;
}
