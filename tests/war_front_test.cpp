// Feature war_front_cadence (second mask word, bit 47): an AI empire at war keeps the daily rhythm of the weekly gates
// only while it has a live front (src/war_front.hpp).
// A world of empires, fleets and systems on the build's own layouts lives through 130 days of scripted wars: empires
// that fight every day, empires that border another empire at war, wars with no contact, a contact that ends, a war
// joined in the middle of a day, a second war, a country replaced at its index, and a load. Every day, from eight
// threads at once, the pass must give every empire the reason an independent model gives it, and every weekly gate
// (ai_cadence_skip for the planner, the job pass, the ship regen and the research cadence; ai_week_off_day for the fleet
// hibernation) must follow: an empire that fights is never held to its weekday, an empire at war with no front is.
// Usage: war_front_test.exe <build-id>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "feature_activity.hpp"
#include "game_epoch.hpp"
#include "parallel_guard.hpp"
#include "smt_api.hpp"
#include "war_front.hpp"
#include "weekly_ai.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
static void check_day(bool ok, const char* message, int day, int country) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s (day %d, country %d)\n", message, day, country); std::exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }

constexpr int country_count = 24, fleets_per_country = 3, fleet_count = country_count * fleets_per_country;
constexpr int system_count = 48, owned_systems = 44, days = 130, base_day = 1000, threads = 8;
constexpr int load_day = 110;
constexpr std::size_t country_size = 0x3800, fleet_size = 0x1400, system_size = 0x1800, location_size = 0x40,
                      combat_size = 0x400, registry_size = 0x40, state_size = 0x200;
// The registry holds every fleet, then the null fleet, an empty entry, and an entry whose object is another index's.
constexpr int fleet_entries_count = fleet_count + 3;

static const smt::WeeklyAiLayout* W = nullptr;
static const smt::ShipDailyLayout* D = nullptr;
static const smt::LogisticsCacheLayout* G = nullptr;
static unsigned char* image = nullptr;
static std::vector<unsigned char> countries(country_count * country_size), fleets(fleet_count * fleet_size);
static std::vector<unsigned char> systems(system_count * system_size), locations(fleet_count * location_size);
static std::vector<unsigned char> combats(fleet_count * combat_size);
static std::vector<unsigned char> country_entries(country_count * 16), fleet_entries(fleet_entries_count * 16),
    system_entries(system_count * 16);
static unsigned char country_registry[registry_size], fleet_registry[registry_size], system_registry[registry_size],
    game_state[state_size];
static unsigned char null_fleet[fleet_size], null_system[system_size], null_combat[combat_size];
static void* location_vtable[0x40];
static unsigned char* country(int c) { return countries.data() + c * country_size; }
static unsigned char* fleet(int f) { return fleets.data() + f * fleet_size; }
static unsigned char* system_at(int s) { return systems.data() + s * system_size; }
static const unsigned char* stub_location(const unsigned char* self) {
    const int f = static_cast<int>((self - G->location_offset - fleets.data()) / fleet_size);
    return locations.data() + f * location_size;
}

// The cast. Every other country is an AI at peace.
enum : int { A = 1, B = 2, C = 3, D_ = 4, HUMAN = 5, E = 6, F = 7, G_ = 8, H = 9, I = 10, J = 11, K = 12, L = 13, M = 14 };
constexpr std::uint32_t unowned = 0xffffffffu;

// The scripted world, as the test knows it (the model reads this, never the engine-shaped memory).
struct World {
    std::uint32_t id[country_count];
    std::int32_t wars[country_count];
    int system_of[fleet_count];
    bool combat[fleet_count];
};
static std::uint32_t country_id(int c) { return 0x3000000u + c; }
static int owner_of_fleet(int f) { return f / fleets_per_country; }
static std::uint32_t system_owner(int s) { return s < owned_systems ? country_id(s % country_count) : unowned; }

static World scripted(int day, bool mid_day_war) {
    World w{};
    for (int c = 0; c < country_count; ++c) w.id[c] = country_id(c);
    for (int c : {D_, HUMAN, E, F, G_, H, I, J, L, M}) w.wars[c] = 1;
    if (day >= 10) w.wars[B] = w.wars[C] = 1;              // B and C go to war on day 10, far apart
    if (day >= 50) w.id[J] = 0x5000000u + J;               // the country at J's index is replaced by a new one, at war
    if (day > 70 || (day == 70 && mid_day_war)) w.wars[K] = 1;  // K joins a war after day 70's pass
    if (day >= 80) w.wars[L] = 2;                          // L joins a second war
    for (int f = 0; f < fleet_count; ++f) {
        const int c = owner_of_fleet(f), k = f % fleets_per_country;
        w.system_of[f] = k == 2 && c + country_count < owned_systems ? c + country_count : c;  // home
    }
    if (day >= 60 && day <= 62) w.system_of[B * 3 + 1] = C;  // B's fleet in C's space
    w.system_of[G_ * 3] = F;                                 // G's fleet in F's space, every day
    w.system_of[H * 3] = A;                                  // H's fleet in the space of A, at peace
    w.system_of[I * 3] = owned_systems + 1;                  // I's fleet in an unowned system
    w.system_of[M * 3] = 15;                                 // M's fleet in the space of 15, at peace
    w.combat[E * 3] = true;                                  // E's starbase fights every day
    w.combat[HUMAN * 3] = true;
    if (day == 100 || day == 101) w.combat[B * 3] = true;   // B fights for two days
    return w;
}

static void write_world(const World& w) {
    for (int c = 0; c < country_count; ++c) {
        put<std::uint32_t>(country(c) + W->country_id_offset, w.id[c]);
        put<std::int32_t>(country(c) + W->at_war_offset, w.wars[c]);
    }
    for (int f = 0; f < fleet_count; ++f) {
        put<std::uint32_t>(locations.data() + f * location_size + G->location_system_id, 0x2000000u + w.system_of[f]);
        put<std::int32_t>(combats.data() + f * combat_size + D->combat_count, w.combat[f] ? 2 : 0);
        put<std::int32_t>(fleet(f) + D->fleet_combat_flag, w.combat[f] ? 1 : 0);
    }
}

static void build_world() {
    put<void*>(image + W->country_registry_global_rva, country_registry);
    put<void*>(country_registry + W->registry_entries_offset, country_entries.data());
    put<std::uint32_t>(country_registry + W->registry_count_offset, country_count);
    for (int c = 0; c < country_count; ++c) {
        put<std::int32_t>(country(c) + W->human_players_offset, c == HUMAN ? 1 : 0);
        put<void*>(country_entries.data() + c * 16 + W->registry_entry_object_offset, country(c));
    }
    put<void*>(image + D->fleet_registry_rva, fleet_registry);
    put<void*>(image + D->null_fleet_rva, null_fleet);
    put<void*>(null_fleet + D->fleet_combat, null_combat);
    put<void*>(fleet_registry + W->registry_entries_offset, fleet_entries.data());
    put<std::uint32_t>(fleet_registry + W->registry_count_offset, fleet_entries_count);
    for (int f = 0; f < fleet_count; ++f) {
        put<std::uint32_t>(fleet(f) + D->fleet_id, 0x1000000u + f);
        put<std::uint32_t>(fleet(f) + D->fleet_owner_id, country_id(owner_of_fleet(f)));
        put<void*>(fleet(f) + D->fleet_combat, combats.data() + f * combat_size);
        put<void*>(fleet(f) + G->location_offset, location_vtable);
        put<void*>(fleet_entries.data() + f * 16 + W->registry_entry_object_offset, fleet(f));
    }
    put<void*>(fleet_entries.data() + fleet_count * 16 + W->registry_entry_object_offset, null_fleet);
    put<void*>(fleet_entries.data() + (fleet_count + 1) * 16 + W->registry_entry_object_offset, nullptr);
    put<void*>(fleet_entries.data() + (fleet_count + 2) * 16 + W->registry_entry_object_offset, fleet(E * 3));
    put<void*>(image + G->system_registry_rva, system_registry);
    put<void*>(image + G->null_system_rva, null_system);
    put<void*>(system_registry + W->registry_entries_offset, system_entries.data());
    put<std::uint32_t>(system_registry + W->registry_count_offset, system_count);
    for (int s = 0; s < system_count; ++s) {
        put<std::uint32_t>(system_at(s) + G->system_id, 0x2000000u + s);
        put<std::uint32_t>(system_at(s) + G->system_owner_id, system_owner(s));
        put<void*>(system_entries.data() + s * 16 + W->registry_entry_object_offset, system_at(s));
    }
    location_vtable[G->location_slot / 8] = reinterpret_cast<void*>(&stub_location);
}

// The model: the feature's rule written from its description, on the scripted world.
struct Memory { std::uint32_t id = 0; std::int32_t wars = 0; int war_since = -100000, last_front = -100000; };
static smt::FrontReason model_reason(const World& w, int c, int day, Memory& m) {
    if (m.id != w.id[c]) m = Memory{w.id[c]};
    if (w.wars[c] > m.wars) m.war_since = day;
    m.wars = w.wars[c];
    bool combat = false, border = false;
    for (int f = 0; f < fleet_count; ++f) {
        const int owner = owner_of_fleet(f);
        if (country_id(owner) != w.id[owner] || !w.wars[owner]) continue;  // a replaced country's fleets name no one
        const std::uint32_t host_id = system_owner(w.system_of[f]);
        const int host = static_cast<int>(host_id & 0xffffff);
        const bool host_at_war = host_id != unowned && host != owner && w.id[host] == host_id && w.wars[host];
        if (owner == c && w.combat[f]) combat = true;
        if (host_at_war && (owner == c || host == c)) border = true;
    }
    if (combat || border) m.last_front = day;
    if (combat) return smt::FrontReason::combat;
    if (border) return smt::FrontReason::border;
    if (day - m.last_front < 30) return smt::FrontReason::recent_front;
    if (day - m.war_since < 30) return smt::FrontReason::joined_war;
    return smt::FrontReason::weekly;
}

// The days each named empire keeps the daily rhythm, written out by hand from the script.
static bool expected_daily(int c, int day) {
    const bool loaded = day >= load_day;  // a load starts every war's 30 days again
    switch (c) {
        case B: return day >= 10 && (day <= 39 || (day >= 60 && day <= 91) || day >= 100);
        case C: return day >= 10 && (day <= 39 || (day >= 60 && day <= 91) || loaded);
        case D_: case H: case I: case M: return day <= 29 || loaded;
        case E: case F: case G_: case HUMAN: return true;
        case J: return day <= 29 || (day >= 50 && day <= 79) || loaded;
        case K: return day >= 70 && (day <= 100 || loaded);
        case L: return day <= 29 || day >= 80;
        default: return false;
    }
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    check(argc == 2, "usage: war_front_test <build-id>");
    static_assert(smt::war_front_hold_days == 30, "the activity labels and this test's script name a hold of 30 days");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features2 & smt::bit(smt::Feature2::war_front_cadence)) && (build->features & smt::weekly_ai) &&
          (build->features & smt::logistics_class_cache), "the named build offers war fronts, weekly AI and the system chain");
    W = &build->weekly_ai; D = &build->ship_daily; G = &build->logistics_class_cache;
    check(D->fleet_registry_rva && G->system_registry_rva && G->location_slot < sizeof location_vtable && W->at_war_offset,
          "the build's layouts hold the fleet registry, the system chain and the war count");
    const auto fits = [](std::size_t offset, std::size_t width, std::size_t size) { return offset + width <= size; };
    check(fits(W->country_id_offset, 4, country_size) && fits(W->at_war_offset, 4, country_size) &&
              fits(W->human_players_offset, 4, country_size) && fits(W->date_offset, 4, state_size) &&
              fits(W->registry_entries_offset, 8, registry_size) && fits(W->registry_count_offset, 4, registry_size) &&
              W->registry_entry_stride == 16 && fits(W->registry_entry_object_offset, 8, 16) &&
              fits(D->fleet_id, 4, fleet_size) && fits(D->fleet_owner_id, 4, fleet_size) &&
              fits(D->fleet_combat, 8, fleet_size) && fits(D->fleet_combat_flag, 4, fleet_size) &&
              fits(G->location_offset, 8, fleet_size) && fits(D->combat_count, 4, combat_size) &&
              fits(G->location_system_id, 4, location_size) && fits(G->system_id, 4, system_size) &&
              fits(G->system_owner_id, 4, system_size),
          "every field the test writes lies inside its stand-in object");
    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    put<void*>(image + W->game_state_global_rva, game_state);
    build_world();
    smt::reset_game_epoch_for_tests();
    smt::arm_multiplayer_guard(image, build->multiplayer);
    check(smt::parallel_work_allowed(), "single player");
    smt::configure_weekly_ai(image, *W);
    smt::configure_war_front(image, *W, *D, *G);
    smt::set_war_daily_test(&smt::war_front_keeps_daily);

    std::array<Memory, country_count> memory{};
    std::uint64_t want[smt::front_reason_count]{};
    std::uint64_t war_off_days = 0, war_off_days_held = 0, fighting_off_days = 0, passes_before = 0;
    for (int day = 0; day < days; ++day) {
        put<std::int32_t>(game_state + W->date_offset, W->date_epoch + (base_day + day) * W->hours_per_day);
        if (day == load_day) {
            smt::note_game_replaced();  // a load: the history starts again, every war counts as joined
            memory.fill(Memory{});
        }
        const World world = scripted(day, false);
        write_world(world);
        smt::FrontReason model[country_count];
        for (int c = 0; c < country_count; ++c) {
            model[c] = model_reason(world, c, day, memory[c]);
            if (world.wars[c] && c != HUMAN) ++want[static_cast<int>(model[c])];
        }

        // The day's first asks come from eight threads at once: one pass, the same answers on every thread.
        std::vector<std::array<std::uint8_t, country_count>> seen(threads);
        std::vector<std::array<bool, country_count>> skipped(threads);
        std::atomic<int> ready{0};
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; ++t)
            pool.emplace_back([&, t] {
                ready.fetch_add(1);
                while (ready.load() < threads) {}
                for (int i = 0; i < country_count; ++i) {
                    const int c = (i + t * 5) % country_count;
                    seen[t][c] = static_cast<std::uint8_t>(smt::war_front_reason(country(c)));
                    skipped[t][c] = smt::ai_cadence_skip(country(c));
                }
            });
        for (auto& th : pool) th.join();
        const smt::WarFrontTotals totals = smt::war_front_totals();
        check_day(totals.passes == passes_before + 1, "one pass a day, whichever threads ask", day, -1);
        check_day(totals.fleets == static_cast<std::uint64_t>(fleet_count) * (day + 1),
                  "the pass reads every live fleet, and no null, empty or misplaced entry", day, -1);
        passes_before = totals.passes;

        if (day == 70) write_world(scripted(day, true));  // K's war starts after the day's pass
        const World now = scripted(day, true);
        for (int c = 0; c < country_count; ++c) {
            const unsigned char* k = country(c);
            const bool at_war = now.wars[c] != 0, ai = c != HUMAN;
            for (int t = 0; t < threads; ++t) {
                check_day(seen[t][c] == static_cast<std::uint8_t>(model[c]), "every thread gets the model's reason", day, c);
                check_day(skipped[t][c] == skipped[0][c], "every thread gets one gate answer", day, c);
            }
            const bool daily = at_war && (c == K && day == 70 ? true : model[c] != smt::FrontReason::weekly);
            check_day(daily == (at_war && expected_daily(c, day)), "the empire's daily days are the script's", day, c);
            check_day(smt::war_keeps_daily(k) == daily, "the weekly gates' war test", day, c);
            if (at_war) check_day(smt::war_front_keeps_daily(k) == daily, "the feature's own answer", day, c);
            const bool off_day = !smt::cadence_day(now.id[c], base_day + day, W->cadence_days);
            check_day(smt::ai_cadence_skip(k) == (ai && !daily && off_day),
                      "the planner, job pass, regen and research gate follow the front", day, c);
            check_day(smt::ai_week_off_day(k, false) == (ai && !daily && off_day), "the fleet hibernation gate follows the front", day, c);
            check_day(smt::ai_week_off_day(k, true) == (ai && off_day), "cold regions still ignore every war", day, c);
            if (ai && at_war && off_day) {
                ++war_off_days;
                if (!daily) ++war_off_days_held;
            }
            if (ai && off_day && (model[c] == smt::FrontReason::combat || model[c] == smt::FrontReason::border)) {
                ++fighting_off_days;
                check_day(!smt::ai_cadence_skip(k), "an empire that fights or meets the enemy is never held to its weekday", day, c);
            }
        }
        // Without the feature every war keeps the daily rhythm, as before.
        smt::set_war_daily_test(nullptr);
        for (int c = 0; c < country_count; ++c) {
            const bool off_day = !smt::cadence_day(now.id[c], base_day + day, W->cadence_days);
            check_day(smt::ai_cadence_skip(country(c)) == (c != HUMAN && !now.wars[c] && off_day), "without the feature, every war is daily", day, c);
        }
        smt::set_war_daily_test(&smt::war_front_keeps_daily);
    }

    // The activity line counts exactly the model's AI empire-days at war, by reason, through the summary's own writer.
    const smt::WarFrontTotals totals = smt::war_front_totals();
    for (int r = 0; r < smt::front_reason_count; ++r) check(totals.reasons[r] == want[r], "the counts are the model's");
    const smt::ActivityCounter* counter = smt::activity_registry.load();
    while (counter && std::strcmp(counter->name(), "war_front_cadence") != 0) counter = counter->next();
    check(counter && counter->feature() == smt::FeatureSet(smt::Feature2::war_front_cadence), "the feature's activity counter is registered");
    std::uint64_t base[smt::activity_slots]{}, now[smt::activity_slots]{};
    counter->totals(now);
    char line[1024];
    check(smt::ActivitySummary::counter_line(*counter, base, now, 1, 130, line, sizeof line), "the activity line is written");
    char weekly[64];
    std::snprintf(weekly, sizeof weekly, "kept weekly (no front) %llu", static_cast<unsigned long long>(want[0]));
    check(std::string(line).find(weekly) != std::string::npos && want[0] > 0, "the line reads the weekly empire-days");
    std::printf("  %s\n", line);

    check(war_off_days_held > 0 && war_off_days_held < war_off_days, "some off days of empires at war were held, some not");
    check(fighting_off_days > 0, "fighting empires had off days, all of them planned");
    std::printf("war fronts on %s: %d days, %d empires, %d fleets; AI off days at war %llu, held to the week %llu (%.0f%%); "
                "every fighting or bordering empire planned on all %llu of its off days; one pass a day from %d threads\n",
                argv[1], days, country_count, fleet_count, static_cast<unsigned long long>(war_off_days),
                static_cast<unsigned long long>(war_off_days_held), 100.0 * war_off_days_held / war_off_days,
                static_cast<unsigned long long>(fighting_off_days), threads);
    return 0;
}
