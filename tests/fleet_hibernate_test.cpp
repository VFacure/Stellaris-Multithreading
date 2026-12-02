// Feature fleet_hibernate (second mask word, bit 29): idle AI fleets sleep (src/fleet_hibernate.hpp).
// The daily self-update, the serial per-ship update and the repair core, extracted from the installed executable, sit at
// their own RVAs in a fake image, so the byte and call-site checks run on the engine's own code. The engine routines are
// never run: a sleeping ship skips them and an awake one calls the original, so the originals are counting stubs here.
// A world of countries (AI and human, at peace and at war), fleets (in combat or not, moving or not) and ships (full or
// damaged) lives through 42 days. Every ship-day must follow the policy exactly, and an AI ship at peace must still run
// at least once in every seven days.
// Usage: fleet_hibernate_test.exe <build-id> <fleet_hibernate.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "fleet_hibernate.hpp"
#include "parallel_guard.hpp"
#include "ship_daily.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }

constexpr std::int64_t one = 100000;
constexpr int country_count = 21, fleet_count = 84, ships_per_fleet = 6, ship_count = fleet_count * ships_per_fleet, days = 42;
constexpr std::size_t ship_size = 0x1400, fleet_size = 0x1400, country_size = 0x3700;

static const smt::ShipDailyLayout* D = nullptr;
static const smt::FleetHibernateLayout* H = nullptr;
static const smt::WeeklyAiLayout* W = nullptr;
static unsigned char* image = nullptr;

static std::vector<unsigned char> ships(ship_count * ship_size), fleets(fleet_count * fleet_size), countries(country_count * country_size);
static std::vector<unsigned char> combat(fleet_count * 0x400), fleet_entries(fleet_count * 16), country_entries(country_count * 16);
static unsigned char fleet_registry[0x40], country_registry[0x40], null_fleet[fleet_size], null_country[country_size], null_combat[0x400];
static unsigned char game_state[0x200];
static unsigned char* ship(int i) { return ships.data() + i * ship_size; }
static unsigned char* fleet(int i) { return fleets.data() + i * fleet_size; }
static unsigned char* country(int i) { return countries.data() + i * country_size; }

// Cold regions (lod_cold_regions): each fleet's location names a system; the system's owner decides.
constexpr int system_count = 40;
constexpr std::size_t system_size = 0x1800, location_size = 0x40;
static const smt::LogisticsCacheLayout* G = nullptr;
static std::vector<unsigned char> systems(system_count * system_size), locations(fleet_count * location_size);
static std::vector<unsigned char> system_entries(system_count * 16);
static unsigned char system_registry[0x40], null_system[system_size];
static void* location_vtable[0x40];
static unsigned char* system_at(int i) { return systems.data() + i * system_size; }
static const unsigned char* stub_location(const unsigned char* self) {
    const int f = static_cast<int>((self - G->location_offset - fleets.data()) / fleet_size);
    return locations.data() + f * location_size;
}
// The originals: counting stubs, one count per ship and routine.
static std::atomic<int> update_runs[ship_count], repair_runs[ship_count];
static int index_of(const void* s) { return static_cast<int>((static_cast<const unsigned char*>(s) - ships.data()) / ship_size); }
static std::uintptr_t stub_update(void* s) { update_runs[index_of(s)].fetch_add(1); return 7; }
static std::uintptr_t stub_repair(void* s) { repair_runs[index_of(s)].fetch_add(1); return 7; }

// Country c: AI unless c % 7 == 6 (human); at war when c % 5 == 4. Fleet f: owner f % country_count; in combat when
// f % 6 == 5; moving when f % 4 == 3. Ship s: damaged when s % 9 == 8. A day's toggles flip some of these (below).
static void build_world() {
    std::memset(fleet_registry, 0, sizeof fleet_registry); std::memset(country_registry, 0, sizeof country_registry);
    put<void*>(fleet_registry + W->registry_entries_offset, fleet_entries.data());
    put<std::uint32_t>(fleet_registry + W->registry_count_offset, fleet_count);
    put<void*>(country_registry + W->registry_entries_offset, country_entries.data());
    put<std::uint32_t>(country_registry + W->registry_count_offset, country_count);
    put<void*>(null_fleet + D->fleet_combat, null_combat);
    put<void*>(image + D->fleet_registry_rva, fleet_registry);
    put<void*>(image + D->null_fleet_rva, null_fleet);
    put<void*>(image + W->country_registry_global_rva, country_registry);
    for (int c = 0; c < country_count; ++c) {
        unsigned char* k = country(c);
        put<std::uint32_t>(k + W->country_id_offset, 0x3000000u + c);
        put<std::int32_t>(k + W->human_players_offset, c % 7 == 6 ? 1 : 0);
        put<std::int32_t>(k + W->at_war_offset, c % 5 == 4 ? 1 : 0);
        put<void*>(country_entries.data() + c * 16 + W->registry_entry_object_offset, k);
    }
    for (int f = 0; f < fleet_count; ++f) {
        unsigned char* fl = fleet(f);
        put<std::uint32_t>(fl + D->fleet_id, 0x1000000u + f);
        put<std::uint32_t>(fl + D->fleet_owner_id, 0x3000000u + f % country_count);
        put<void*>(fl + D->fleet_combat, combat.data() + f * 0x400);
        put<std::int32_t>(combat.data() + f * 0x400 + D->combat_count, f % 6 == 5 ? 3 : 0);
        put<std::int32_t>(fl + D->fleet_combat_flag, f % 6 == 5 ? 1 : 0);
        put<std::uint32_t>(fl + H->fleet_flags, (f % 4 == 3 ? 1u << H->fleet_moving_bit : 0u) | 0x20u);
        put<void*>(fleet_entries.data() + f * 16 + W->registry_entry_object_offset, fl);
    }
    for (int s = 0; s < ship_count; ++s) {
        unsigned char* sh = ship(s);
        put<std::uint32_t>(sh + D->ship_fleet_id, 0x1000000u + s / ships_per_fleet);
        const std::int64_t hull = s % 9 == 8 ? 40 * one : 100 * one;
        put<std::int64_t>(sh + D->hull, hull); put<std::int64_t>(sh + D->hull_max, 100 * one);
        put<std::int64_t>(sh + D->armor, 50 * one); put<std::int64_t>(sh + D->armor_max, 50 * one);
        put<std::int64_t>(sh + D->armor_ratio, one);
        put<std::int64_t>(sh + D->shield, 30 * one); put<std::int64_t>(sh + D->shield_max, 30 * one);
        put<std::int64_t>(sh + D->shield_ratio, one);
    }
}

// The policy, written out independently of the gate.
static bool should_sleep(int s) {
    const unsigned char* sh = ship(s);
    const std::uint32_t fid = get<std::uint32_t>(sh + D->ship_fleet_id);
    if ((fid & 0xffffff) >= fleet_count || get<std::uint32_t>(fleet((int)(fid & 0xffffff)) + D->fleet_id) != fid) return false;
    const unsigned char* fl = fleet((int)(fid & 0xffffff));
    const unsigned char* cb = get<const unsigned char*>(fl + D->fleet_combat);
    if (get<std::int32_t>(cb + D->combat_count) != 0 && get<std::int32_t>(fl + D->fleet_combat_flag) != 0) return false;
    if ((get<std::uint32_t>(fl + H->fleet_flags) >> H->fleet_moving_bit) & 1u) return false;
    if (get<std::int64_t>(sh + D->hull) < get<std::int64_t>(sh + D->hull_max) || get<std::int64_t>(sh + D->armor) < get<std::int64_t>(sh + D->armor_max) ||
        get<std::int64_t>(sh + D->shield) < get<std::int64_t>(sh + D->shield_max)) return false;
    const int c = static_cast<int>(get<std::uint32_t>(fl + D->fleet_owner_id) & 0xffffff);
    if (c % 7 == 6 || get<std::int32_t>(country(c) + W->at_war_offset) != 0) return false;
    return smt::ai_week_off_day(country(c), false);  // the weekly date rule (tested in weekly_ai_test)
}

// Why the gate should decide what it decides, in its own order: stale fleet, the owner's own day, combat, moving, damage.
static smt::SleepReason expected_reason(int s) {
    using R = smt::SleepReason;
    const unsigned char* sh = ship(s);
    const std::uint32_t fid = get<std::uint32_t>(sh + D->ship_fleet_id);
    if ((fid & 0xffffff) >= fleet_count || get<std::uint32_t>(fleet((int)(fid & 0xffffff)) + D->fleet_id) != fid) return R::stale_fleet;
    const unsigned char* fl = fleet((int)(fid & 0xffffff));
    const int c = static_cast<int>(get<std::uint32_t>(fl + D->fleet_owner_id) & 0xffffff);
    if (c % 7 == 6 || get<std::int32_t>(country(c) + W->at_war_offset) != 0 || !smt::ai_week_off_day(country(c), false)) return R::owner_day;
    const unsigned char* cb = get<const unsigned char*>(fl + D->fleet_combat);
    if (get<std::int32_t>(cb + D->combat_count) != 0 && get<std::int32_t>(fl + D->fleet_combat_flag) != 0) return R::combat;
    if ((get<std::uint32_t>(fl + H->fleet_flags) >> H->fleet_moving_bit) & 1u) return R::moving;
    if (get<std::int64_t>(sh + D->hull) < get<std::int64_t>(sh + D->hull_max) || get<std::int64_t>(sh + D->armor) < get<std::int64_t>(sh + D->armor_max) ||
        get<std::int64_t>(sh + D->shield) < get<std::int64_t>(sh + D->shield_max)) return R::damaged;
    return R::slept;
}

static std::vector<std::string> log_lines;
static void capture_line(const char* line) { log_lines.emplace_back(line); }

// A thunk that enters the repair hook with the engine's own return address (the serial update's repair call), whose
// bytes are replaced, after the byte checks, by `add rsp, 8; ret` so control comes back here.
using Thunk = std::uintptr_t (*)(void* ship);
static Thunk make_engine_call_thunk() {
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 64, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(code, "thunk memory");
    const std::uint64_t ret = reinterpret_cast<std::uint64_t>(image) + H->repair_return;
    const std::uint64_t entry = reinterpret_cast<std::uint64_t>(&smt::sleep_repair_entry);
    unsigned char* p = code;
    *p++ = 0x48; *p++ = 0x83; *p++ = 0xec; *p++ = 0x08;          // sub rsp, 8   (keeps the callee's alignment)
    *p++ = 0x48; *p++ = 0xb8; std::memcpy(p, &ret, 8); p += 8;   // mov rax, image + repair_return
    *p++ = 0x50;                                                 // push rax     (the engine's return address)
    *p++ = 0x48; *p++ = 0xb8; std::memcpy(p, &entry, 8); p += 8; // mov rax, sleep_repair_entry
    *p++ = 0xff; *p++ = 0xe0;                                    // jmp rax
    FlushInstructionCache(GetCurrentProcess(), code, 64);
    return reinterpret_cast<Thunk>(code);
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features2 & smt::bit(smt::Feature2::fleet_hibernate)) && (build->features & smt::weekly_ai),
          "named build offers fleet hibernation and weekly AI");
    D = &build->ship_daily; H = &build->fleet_hibernate; W = &build->weekly_ai;
    check(H->update.rva == D->update.rva, "the hooked update is the ship daily layout's update");

    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private fleet hibernation fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTFHB01", 8), "fixture header");
    const smt::Routine* routines[3] = {&H->update, &H->serial_update, &H->repair};
    std::vector<unsigned char> bytes[3];
    std::uint64_t rvas[3];
    for (int i = 0; i < 3; ++i) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&rvas[i], 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              rvas[i] == routines[i]->rva && size == routines[i]->size, "fixture routine is the build's routine");
        bytes[i].resize(size);
        check(std::fread(bytes[i].data(), 1, size, input) == size && std::fread(&count, 4, 1, input) == 1, "routine bytes");
        for (std::uint32_t e = 0; e < count; ++e) {
            std::uint32_t kind, offset, disp; std::uint64_t target;
            check(std::fread(&kind, 4, 1, input) == 1 && std::fread(&offset, 4, 1, input) == 1 &&
                  std::fread(&disp, 4, 1, input) == 1 && std::fread(&target, 8, 1, input) == 1, "external");
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    for (int i = 0; i < 3; ++i) std::memcpy(image + rvas[i], bytes[i].data(), bytes[i].size());
    check(!smt::fleet_hibernate_routines_match(image, *D, *H), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, build->image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::fleet_hibernate_routines_match(image, *D, *H), "the update, serial update and repair core match");

    // ---- refusals ----------------------------------------------------------------------------------------------
    int refusals = 0;
    for (int i = 0; i < 3; ++i) {
        unsigned char* at = image + rvas[i] + bytes[i].size() / 2;
        *at ^= 1;
        check(!smt::fleet_hibernate_routines_match(image, *D, *H), "a modified routine is refused");
        *at ^= 1; ++refusals;
    }
    {
        image[H->repair_return - 5] ^= 0x01;
        check(!smt::fleet_hibernate_routines_match(image, *D, *H), "the repair return address must follow a call");
        image[H->repair_return - 5] ^= 0x01;
        smt::FleetHibernateLayout shifted = *H;
        shifted.repair_return += 1;
        check(!smt::fleet_hibernate_routines_match(image, *D, shifted), "a return address that follows no call is refused");
        shifted = *H; shifted.repair_return = H->serial_update.rva + H->serial_update.size + 5;
        check(!smt::fleet_hibernate_routines_match(image, *D, shifted), "a return address outside the serial update is refused");
        shifted = *H; shifted.fleet_moving_bit = 32;
        check(!smt::fleet_hibernate_routines_match(image, *D, shifted), "an impossible flag bit is refused");
        smt::ShipDailyLayout other = *D; other.update.rva += 0x10;
        check(!smt::fleet_hibernate_routines_match(image, other, *H), "an update that is not the ship daily layout's is refused");
        shifted = *H; shifted.repair.size = 0;
        check(!smt::fleet_hibernate_routines_match(image, *D, shifted), "an empty routine is refused");
        refusals += 6;
    }

    // ---- the policy over 42 days ---------------------------------------------------------------------------------
    // After the byte checks: the engine's code after the repair call becomes `add rsp, 8; ret` for the thunk.
    const unsigned char back[5] = {0x48, 0x83, 0xc4, 0x08, 0xc3};
    std::memcpy(image + H->repair_return, back, 5);
    FlushInstructionCache(GetCurrentProcess(), image, build->image_size);
    const Thunk engine_call = make_engine_call_thunk();

    put<void*>(image + W->game_state_global_rva, game_state);
    smt::arm_multiplayer_guard(image, build->multiplayer);
    smt::configure_weekly_ai(image, *W);
    smt::configure_ship_daily(image, *W, *D, 0);
    smt::configure_fleet_hibernate(image, *W, *D, *H);
    smt::original_sleep_update = &stub_update;
    smt::original_sleep_repair = &stub_repair;
    smt::set_fleet_hibernate_sink(&capture_line);
    build_world();

    std::vector<int> last_run(ship_count, -1), longest_gap(ship_count, 0);
    std::uint64_t ship_days = 0, slept = 0, toggles = 0;
    std::vector<std::array<std::uint64_t, smt::sleep_reason_count>> day_reasons(days);
    for (int day = 0; day < days; ++day) {
        put<std::int32_t>(game_state + W->date_offset, W->date_epoch + (1000 + day) * W->hours_per_day);
        // The day's events: a fleet starts moving, one enters combat, a ship is damaged, a country goes to war; each
        // must wake what it touches that same day. They are undone the next day.
        const int f_move = (day * 7) % fleet_count, f_fight = (day * 11 + 3) % fleet_count, s_hit = (day * 13 + 5) % ship_count;
        const int c_war = (day * 3 + 1) % country_count;
        put<std::uint32_t>(fleet(f_move) + H->fleet_flags, get<std::uint32_t>(fleet(f_move) + H->fleet_flags) | (1u << H->fleet_moving_bit));
        put<std::int32_t>(combat.data() + f_fight * 0x400 + D->combat_count, 2);
        put<std::int32_t>(fleet(f_fight) + D->fleet_combat_flag, 1);
        const std::int64_t hull_before = get<std::int64_t>(ship(s_hit) + D->hull);
        put<std::int64_t>(ship(s_hit) + D->hull, hull_before - one);
        const std::int32_t war_before = get<std::int32_t>(country(c_war) + W->at_war_offset);
        put<std::int32_t>(country(c_war) + W->at_war_offset, 1);
        toggles += 4;

        std::vector<std::uint8_t> expect(ship_count);
        for (int s = 0; s < ship_count; ++s) {
            expect[s] = should_sleep(s);
            const smt::SleepReason why = expected_reason(s);
            check((why == smt::SleepReason::slept) == (expect[s] != 0), "the reason agrees with the policy");
            check(smt::ship_sleep_reason(ship(s)) == why, "the gate gives each ship's reason");
            ++day_reasons[day][static_cast<int>(why)];
            update_runs[s] = 0; repair_runs[s] = 0;
        }
        // Task 101 runs on the workers: the update hook on four threads.
        std::vector<std::thread> pool;
        for (int t = 0; t < 4; ++t)
            pool.emplace_back([t] { for (int s = t; s < ship_count; s += 4) smt::sleep_update_entry(ship(s)); });
        for (auto& th : pool) th.join();
        // The serial update's repair call, on this thread, with the engine's own return address.
        for (int s = 0; s < ship_count; ++s) check(engine_call(ship(s)) == (expect[s] ? 0u : 7u), "repair hook result");
        // Any other caller of the repair core always runs it.
        for (int s = 0; s < ship_count; ++s) smt::sleep_repair_entry(ship(s));

        for (int s = 0; s < ship_count; ++s) {
            ++ship_days;
            check(update_runs[s] == (expect[s] ? 0 : 1), "the update runs exactly when the ship is awake");
            check(repair_runs[s] == (expect[s] ? 1 : 2), "the repair core sleeps only on the serial update's call");
            if (expect[s]) ++slept; else { longest_gap[s] = std::max(longest_gap[s], day - last_run[s]); last_run[s] = day; }
        }
        check(!expect[f_move * ships_per_fleet] && !expect[f_fight * ships_per_fleet] && !expect[s_hit], "the day's events wake what they touch");

        put<std::uint32_t>(fleet(f_move) + H->fleet_flags, (get<std::uint32_t>(fleet(f_move) + H->fleet_flags) & ~(1u << H->fleet_moving_bit)) |
                                                           (f_move % 4 == 3 ? 1u << H->fleet_moving_bit : 0u));
        put<std::int32_t>(combat.data() + f_fight * 0x400 + D->combat_count, f_fight % 6 == 5 ? 3 : 0);
        put<std::int32_t>(fleet(f_fight) + D->fleet_combat_flag, f_fight % 6 == 5 ? 1 : 0);
        put<std::int64_t>(ship(s_hit) + D->hull, hull_before);
        put<std::int32_t>(country(c_war) + W->at_war_offset, war_before);
    }
    for (int s = 0; s < ship_count; ++s) check(last_run[s] >= 0 && longest_gap[s] <= 7, "every ship runs at least once a week");

    // Human ships and a stale fleet id never sleep.
    for (int s = 0; s < ship_count; ++s) {
        const int c = static_cast<int>(((s / ships_per_fleet) % country_count));
        if (c % 7 == 6) check(!smt::ship_sleeps(ship(s)), "a human empire's ship never sleeps");
    }
    put<std::uint32_t>(ship(0) + D->ship_fleet_id, 0x7000000u + 5);
    check(!smt::ship_sleeps(ship(0)), "a ship with a stale fleet id never sleeps");

    const auto totals = smt::fleet_hibernate_totals();
    check(totals.update_skipped == slept && totals.update_skipped + totals.update_run == ship_days, "update counters");
    for (int r = 0; r < smt::sleep_reason_count; ++r) {
        std::uint64_t want = 0;
        for (int day = 0; day < days; ++day) want += day_reasons[day][r];
        check(totals.reasons[r] == want, "the update hook counts each reason");
    }
    check(totals.reasons[static_cast<int>(smt::SleepReason::slept)] == totals.update_skipped, "slept equals the skipped updates");
    for (int r : {1, 3, 4, 5}) check(totals.reasons[r] > 0, "every awake reason occurred");
    // The 30-day line. The window opens at the first day read on day 0, after day 0's updates, and closes at the first
    // read on day 30, after day 30's updates: it holds days 1 to 30's updates, and it is the only line in 42 days.
    check(log_lines.size() == 1, "one fleet_hibernate line in 42 days");
    {
        std::uint64_t asleep = 0, off = 0;
        for (int day = 1; day <= 30; ++day) {
            asleep += day_reasons[day][0];
            off += day_reasons[day][0] + day_reasons[day][3] + day_reasons[day][4] + day_reasons[day][5];
        }
        char want[64];
        std::snprintf(want, sizeof want, "(%llu of %llu)", (unsigned long long)asleep, (unsigned long long)off);
        const std::string& line = log_lines[0];
        check(line.rfind("fleet_hibernate ", 0) == 0 && line.find(" (30): ") != std::string::npos && line.find(want) != std::string::npos,
              "the line covers 30 days and counts that window's ship-days");
        std::printf("  %s\n", line.c_str());
    }
    {
        smt::FleetHibernateTotals d;
        d.reasons[0] = 600; d.reasons[1] = 900; d.reasons[2] = 1; d.reasons[3] = 10; d.reasons[4] = 140; d.reasons[5] = 50;
        d.repair_skipped = 600; d.repair_run = 1101; d.cold_checks = 7; d.cold_sleeps = 3;
        char line[512];
        check(smt::fleet_hibernate_window_line(d, 819000, 819029, "2026-12-02 07:30:00", true, line, sizeof line) &&
              std::string(line) == "fleet_hibernate 2026-12-02 07:30:00 days 819000-819029 (30): AI ships asleep on 75.0% of "
                                   "ship-days on their empire's off days (600 of 800); awake on an off day: combat 10, moving 140, "
                                   "damaged 50; on the empire's own day (weekday, war, a player's): 900; stale fleet 1; repair core "
                                   "skipped 600, ran 1101; cold regions: 7 checks, 3 slept", "the line's text");
        check(!smt::fleet_hibernate_window_line(smt::FleetHibernateTotals{}, 1, 30, "x", false, line, sizeof line),
              "an empty window writes nothing");
    }
    check(slept > 0 && slept < ship_days, "both sleeping and awake ship-days occurred");
    std::printf("fleet hibernation on %s: %d refusals; %llu ship-days over %d days, %llu asleep (%.0f%%), %llu wake events; "
                "every ship ran at least once a week\n", argv[1], refusals, (unsigned long long)ship_days, days,
                (unsigned long long)slept, 100.0 * slept / ship_days, (unsigned long long)toggles);

    // ---- cold regions (lod_cold_regions) ---------------------------------------------------------------------------
    G = &build->logistics_class_cache;
    check(G->class_routine.size && G->system_registry_rva && G->location_slot < sizeof location_vtable, "the build offers the logistics system chain");
    std::memset(system_registry, 0, sizeof system_registry);
    put<void*>(system_registry + W->registry_entries_offset, system_entries.data());
    put<std::uint32_t>(system_registry + W->registry_count_offset, system_count);
    put<void*>(image + G->system_registry_rva, system_registry);
    put<void*>(image + G->null_system_rva, null_system);
    location_vtable[G->location_slot / 8] = reinterpret_cast<void*>(&stub_location);
    // System s is owned by country s % country_count. Fleet f sits in system f % system_count, so some fleets are home.
    for (int s = 0; s < system_count; ++s) {
        put<std::uint32_t>(system_at(s) + G->system_id, 0x2000000u + s);
        put<std::uint32_t>(system_at(s) + G->system_owner_id, 0x3000000u + s % country_count);
        put<void*>(system_entries.data() + s * 16 + W->registry_entry_object_offset, system_at(s));
    }
    build_world();
    put<std::uint32_t>(ship(0) + D->ship_fleet_id, 0x1000000u);
    for (int f = 0; f < fleet_count; ++f) {
        put<void*>(fleet(f) + G->location_offset, location_vtable);
        put<std::uint32_t>(locations.data() + f * location_size + G->location_system_id, 0x2000000u + f % system_count);
    }
    auto cold_expect = [&](int s, bool cold_on) {
        const unsigned char* fl = fleet(s / ships_per_fleet);
        const unsigned char* cb = get<const unsigned char*>(fl + D->fleet_combat);
        if (get<std::int32_t>(cb + D->combat_count) != 0 && get<std::int32_t>(fl + D->fleet_combat_flag) != 0) return false;
        if ((get<std::uint32_t>(fl + H->fleet_flags) >> H->fleet_moving_bit) & 1u) return false;
        if (s % 9 == 8) return false;  // damaged
        const std::uint32_t owner_id = get<std::uint32_t>(fl + D->fleet_owner_id);
        const unsigned char* owner = country((int)(owner_id & 0xffffff));
        if (smt::ai_week_off_day(owner, false)) return true;
        if (!cold_on || !smt::ai_week_off_day(owner, true)) return false;
        const std::uint32_t sys = get<std::uint32_t>(locations.data() + (s / ships_per_fleet) * location_size + G->location_system_id);
        return get<std::uint32_t>(system_at((int)(sys & 0xffffff)) + G->system_owner_id) == owner_id;
    };
    std::uint64_t cold_slept = 0, war_ships_checked = 0;
    for (int day = 0; day < 14; ++day) {
        put<std::int32_t>(game_state + W->date_offset, W->date_epoch + (2000 + day) * W->hours_per_day);
        for (int pass = 0; pass < 2; ++pass) {
            const bool cold_on = pass == 1;
            smt::configure_fleet_hibernate(image, *W, *D, *H, cold_on ? G : nullptr);
            for (int s = 0; s < ship_count; ++s) {
                const bool want = cold_expect(s, cold_on);
                check(smt::ship_sleeps(ship(s)) == cold_expect(s, false), "the daily update always follows the 1.3 rule");
                check(smt::ship_repair_sleeps(ship(s)) == want, cold_on ? "cold regions: the repair core follows the rule" : "without cold regions, the 1.3 rule holds");
                const int c = static_cast<int>(get<std::uint32_t>(fleet(s / ships_per_fleet) + D->fleet_owner_id) & 0xffffff);
                if (get<std::int32_t>(country(c) + W->at_war_offset) != 0 && c % 7 != 6) {
                    ++war_ships_checked;
                    check(!smt::ship_sleeps(ship(s)), "a ship of a country at war never skips its daily update (cooldowns, timed entries)");
                    if (!cold_on) check(!smt::ship_repair_sleeps(ship(s)), "without cold regions a country at war never sleeps");
                    else if (want) ++cold_slept;
                }
            }
        }
    }
    check(cold_slept > 0, "some idle ships of empires at war slept at home");
    // A home system taken by another empire wakes its fleet at once; a stale system id never sleeps.
    smt::configure_fleet_hibernate(image, *W, *D, *H, G);
    int home = -1;
    for (int s = 0; s < ship_count && home < 0; ++s) {
        const int c = static_cast<int>(get<std::uint32_t>(fleet(s / ships_per_fleet) + D->fleet_owner_id) & 0xffffff);
        if (get<std::int32_t>(country(c) + W->at_war_offset) != 0 && smt::ship_repair_sleeps(ship(s)) && !smt::ai_week_off_day(country(c), false)) home = s;
    }
    check(home >= 0, "a sleeping at-war ship at home was found");
    const int home_fleet = home / ships_per_fleet, home_system = home_fleet % system_count;
    const std::uint32_t was = get<std::uint32_t>(system_at(home_system) + G->system_owner_id);
    put<std::uint32_t>(system_at(home_system) + G->system_owner_id, was ^ 1u);
    check(!smt::ship_repair_sleeps(ship(home)), "a home system taken by another empire wakes its fleet");
    put<std::uint32_t>(system_at(home_system) + G->system_owner_id, was);
    put<std::uint32_t>(locations.data() + home_fleet * location_size + G->location_system_id, 0x2000000u + system_count + 3);
    check(!smt::ship_repair_sleeps(ship(home)), "a stale system id never sleeps");
    // Back home it sleeps again; combat, an order that moves it, or damage wake it the same tick.
    put<std::uint32_t>(locations.data() + home_fleet * location_size + G->location_system_id, 0x2000000u + home_system);
    check(smt::ship_repair_sleeps(ship(home)), "back home, it sleeps again");
    put<std::int32_t>(combat.data() + home_fleet * 0x400 + D->combat_count, 2);
    put<std::int32_t>(fleet(home_fleet) + D->fleet_combat_flag, 1);
    check(!smt::ship_repair_sleeps(ship(home)), "combat at home wakes it");
    put<std::int32_t>(combat.data() + home_fleet * 0x400 + D->combat_count, 0);
    put<std::int32_t>(fleet(home_fleet) + D->fleet_combat_flag, 0);
    put<std::uint32_t>(fleet(home_fleet) + H->fleet_flags, get<std::uint32_t>(fleet(home_fleet) + H->fleet_flags) | (1u << H->fleet_moving_bit));
    check(!smt::ship_repair_sleeps(ship(home)), "an order that moves it wakes it");
    put<std::uint32_t>(fleet(home_fleet) + H->fleet_flags, get<std::uint32_t>(fleet(home_fleet) + H->fleet_flags) & ~(1u << H->fleet_moving_bit));
    put<std::int64_t>(ship(home) + D->hull, get<std::int64_t>(ship(home) + D->hull_max) - one);
    check(!smt::ship_repair_sleeps(ship(home)), "damage wakes it");
    const auto cold_totals = smt::fleet_hibernate_totals();
    check(cold_totals.cold_sleeps > 0 && cold_totals.cold_checks >= cold_totals.cold_sleeps, "cold-region counters");
    std::printf("cold regions on %s: %llu at-war ship checks, %llu slept at home; foreign, stale, combat, moving and damaged never\n",
                argv[1], (unsigned long long)war_ships_checked, (unsigned long long)cold_slept);    return 0;
}
