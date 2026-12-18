// The AI planner's day counters under the weekly gate (feature weekly_ai) and the unmet-empire cadence (feature
// ai_unmet_monthly, backlog C6). Usage:
//     ai_cadence_test <build-id> <ai_cadence.bin>
//
// The fixture holds the engine's base AI planner, its relation flags routine (the one has_communications calls) and
// the diplomacy store lookup that routine calls on its slow path. They are laid out at their own RVAs in a reserved
// fake image, with the globals they and the gate read at theirs, so the instructions that run are the engine's own.
//
// 1. Counters. Every AI object's virtual updates (daily 0x48, weekly, monthly, yearly) are recorders. 800 days run
//    twice from the same counter phases: once with the engine's planner called directly every day, once through the
//    production gate. Through the gate, every AI's weekly, monthly and yearly updates must fall on exactly the days
//    they fall on plainly, and its counters must end equal; its daily update runs only on its planning days.
// 2. Contact. 40 countries, two of them human; the AIs' relation flags are spread over both paths of the engine's
//    routine (the country's own table and the diplomacy store) and both directions. met_a_human() must equal the
//    test's own reading of the flags for every country; an unmet AI plans on one day of every 30 (index mod 30), a met
//    one on one of every 7, an AI at war and a human every day. The decision is fixed for the day: a first contact
//    made in the evening counts from the next day. With no human (observer play) every AI is unmet, those with
//    communications too, and plans once in 30 days; with the feature off everyone keeps the week.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "parallel_guard.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <thread>
#include <vector>
#include "ported.hpp"
#include "engine_layout.hpp"

static void check(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); } }

namespace {
constexpr std::size_t page = 0x1000;

struct Image {
    unsigned char* base = nullptr;
    explicit Image(std::size_t size) {
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "reserve the fake image");
    }
    unsigned char* commit(std::uintptr_t rva, std::size_t bytes, DWORD protect = PAGE_READWRITE) {
        const std::uintptr_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
        check(VirtualAlloc(base + low, high - low, MEM_COMMIT, protect) == base + low, "commit fake image pages");
        return base + rva;
    }
    template <class T> T& at(std::uintptr_t rva) { return *reinterpret_cast<T*>(base + rva); }
};

struct Routine { std::uint32_t rva, size; std::vector<unsigned char> code; };

std::vector<Routine> read_fixture(const char* path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 8 && std::memcmp(data.data(), "SMTCAD01", 8) == 0, "fixture header");
    std::vector<Routine> out;
    std::size_t at = 8;
    while (at < data.size()) {
        check(at + 12 <= data.size(), "routine record header");
        Routine r{};
        std::memcpy(&r.rva, data.data() + at, 4);
        std::memcpy(&r.size, data.data() + at + 4, 4);
        at += 12;
        check(at + r.size <= data.size(), "routine record bytes");
        r.code.assign(data.begin() + at, data.begin() + at + r.size);
        at += r.size;
        out.push_back(std::move(r));
    }
    check(out.size() == 3, "three routines in the fixture");
    return out;
}

// ---- AI objects with recording virtual updates ---------------------------------------------------------------------

constexpr std::size_t ai_size = 0x400, index_at = 0x3f0, country_size = 0x3800;
enum Update { daily, weekly, monthly, yearly, updates };
std::int32_t today = 0;
std::map<std::pair<std::uint32_t, int>, std::vector<std::int32_t>> events;  // (ai index, update) -> days

template <int U> void recorder(void* ai) {
    const auto index = *reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(ai) + index_at);
    events[{index, U}].push_back(today);
}

std::uint32_t country_id(std::uint32_t index) { return index | ((index * 5u + 1u) << 24); }

struct World {
    std::vector<std::vector<unsigned char>> countries, ais;
    std::vector<unsigned char> entries, registry, state;
};

// ---- relation flags: the country's own table, or the diplomacy store ----------------------------------------------

const std::uint32_t own_table = country_field(0x2c60), own_count = country_field(0x2c6c), store_owner = country_field(0x2f10);
constexpr std::uint32_t relation_value = 0x120;

struct Diplomacy {
    // A store object reached through [country + 0x2f10] (slot 0x88 true) or the global (slot 0x88 false).
    std::vector<unsigned char> holder = std::vector<unsigned char>(0x40), store = std::vector<unsigned char>(0x3100);
    std::vector<std::uint32_t> ids;                 // sorted other-country ids
    std::vector<std::vector<unsigned char>> values; // their relation objects, flags at +0x120
    std::vector<unsigned char*> pointers;
};
bool slot_88_true(void*) { return true; }
bool slot_88_false(void*) { return false; }
void* store_vtable_true[0x20] = {}, *store_vtable_false[0x20] = {};
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: ai_cadence_test <build-id> <ai_cadence.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const auto& w = build->weekly_ai;
    check(w.planner.size && w.relation_flags.size && w.counters[2].reset, "build offers the planner counters and the contact test");
    check((build->features & smt::ai_unmet_monthly) && (build->features & smt::weekly_ai), "both bits are available");
    const auto fixture = read_fixture(argv[2]);
    check(fixture[0].rva == w.planner.rva && smt::routine_matches(w.planner, fixture[0].code.data(), fixture[0].size),
          "fixture: the reviewed planner");
    check(fixture[1].rva == w.relation_flags.rva && smt::routine_matches(w.relation_flags, fixture[1].code.data(), fixture[1].size),
          "fixture: the reviewed relation routine");

    Image image(0x3400000);
    for (const auto& r : fixture) std::memcpy(image.commit(r.rva, r.size, PAGE_EXECUTE_READWRITE), r.code.data(), r.size);
    // The planner's stack probe (__chkstk): with no tasks it asks for nothing, so a plain return serves.
    const std::uintptr_t chkstk = P(0x21dafd0);
    *image.commit(chkstk, 1, PAGE_EXECUTE_READWRITE) = 0xc3;
    // The relation routine's and the lookup's globals: the default diplomacy store and the default relation.
    const std::uintptr_t default_store = P(0x333f1b0), default_relation = P(0x333f780);
    image.commit(default_store, 8);
    image.commit(default_relation, 8);
    image.commit(w.game_state_global_rva, 8);
    image.commit(w.country_registry_global_rva, 8);
    image.commit(build->multiplayer.global_rva, 8);
    auto* vtable = reinterpret_cast<void**>(image.commit(w.country_ai_vtable_rva, 0x100));
    vtable[0x48 / 8] = reinterpret_cast<void*>(&recorder<daily>);
    check(w.counters[0].slot == 0x50 && w.counters[1].slot == 0x58 && w.counters[2].slot == 0x60, "the reviewed update slots");
    vtable[w.counters[0].slot / 8] = reinterpret_cast<void*>(&recorder<weekly>);
    vtable[w.counters[1].slot / 8] = reinterpret_cast<void*>(&recorder<monthly>);
    vtable[w.counters[2].slot / 8] = reinterpret_cast<void*>(&recorder<yearly>);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    const auto engine_planner = reinterpret_cast<smt::AiPlanner>(image.base + w.planner.rva);

    constexpr std::uint32_t count = 40;
    const std::vector<std::uint32_t> humans{0, 13};
    World world;
    world.countries.assign(count, std::vector<unsigned char>(country_size));
    world.ais.assign(count, std::vector<unsigned char>(ai_size));
    world.entries.assign(count * w.registry_entry_stride, 0);
    world.registry.assign(0x40, 0);
    world.state.assign(w.date_offset + 8, 0);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t id = country_id(i);
        auto* c = world.countries[i].data();
        std::memcpy(c + w.country_id_offset, &id, 4);
        std::memcpy(world.entries.data() + i * w.registry_entry_stride + w.registry_entry_object_offset, &c, 8);
        auto* ai = world.ais[i].data();
        auto* vt = image.base + w.country_ai_vtable_rva;
        std::memcpy(ai, &vt, 8);
        std::memcpy(ai + w.ai_country_offset, &id, 4);
        std::memcpy(ai + index_at, &i, 4);
    }
    for (auto h : humans) { const std::int32_t one = 1; std::memcpy(world.countries[h].data() + w.human_players_offset, &one, 4); }
    auto* entries = world.entries.data();
    std::memcpy(world.registry.data() + w.registry_entries_offset, &entries, 8);
    std::memcpy(world.registry.data() + w.registry_count_offset, &count, 4);
    image.at<unsigned char*>(w.country_registry_global_rva) = world.registry.data();
    image.at<unsigned char*>(w.game_state_global_rva) = world.state.data();
    image.at<unsigned char*>(build->multiplayer.global_rva) = nullptr;
    auto set_day = [&](std::int32_t day, std::int32_t hour = 0) {
        today = day;
        const std::int32_t date = w.date_epoch + day * w.hours_per_day + hour;
        std::memcpy(world.state.data() + w.date_offset, &date, 4);
    };
    auto is_human = [&](std::uint32_t i) { for (auto h : humans) if (h == i) return true; return false; };
    auto set_war = [&](std::uint32_t i, std::int32_t wars) { std::memcpy(world.countries[i].data() + w.at_war_offset, &wars, 4); };

    smt::arm_multiplayer_guard(image.base, build->multiplayer);
    smt::configure_weekly_ai(image.base, w);
    smt::enable_unmet_cadence(false);
    check(smt::parallel_work_allowed(), "the guard reads single-player");

    // ---- 1. the counters -------------------------------------------------------------------------------------------
    auto phase = [&] {
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::int32_t start[3] = {static_cast<std::int32_t>(1 + i % 7), static_cast<std::int32_t>(1 + (i * 3) % 30),
                                           static_cast<std::int32_t>(1 + (i * 37) % 360)};
            for (int k = 0; k < 3; ++k) std::memcpy(world.ais[i].data() + w.counters[k].offset, &start[k], 4);
        }
    };
    constexpr std::int32_t first = 2210 * 360 + 3, days = 800;
    set_war(7, 1);  // one AI at war: daily
    phase();
    events.clear();
    for (std::int32_t d = 0; d < days; ++d) {
        set_day(first + d);
        for (std::uint32_t i = 0; i < count; ++i) check((engine_planner(world.ais[i].data()) & 0xff) == 1, "the engine planner returns true");
    }
    const auto plain = events;
    std::vector<std::vector<std::int32_t>> plain_counters(count);
    for (std::uint32_t i = 0; i < count; ++i)
        for (int k = 0; k < 3; ++k) { std::int32_t v; std::memcpy(&v, world.ais[i].data() + w.counters[k].offset, 4); plain_counters[i].push_back(v); }
    for (std::uint32_t i = 0; i < count; ++i) {
        check(plain.at({i, daily}).size() == days, "plainly every AI runs its daily update every day");
        check(plain.at({i, weekly}).size() >= days / 7 && plain.at({i, monthly}).size() >= days / 30 && plain.at({i, yearly}).size() >= 2,
              "plainly the weekly, monthly and yearly updates run");
    }

    smt::original_ai_planner = engine_planner;
    phase();
    events.clear();
    for (std::int32_t d = 0; d < days; ++d) {
        set_day(first + d);
        for (std::uint32_t i = 0; i < count; ++i) smt::ai_planner_entry(world.ais[i].data());
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        for (int u : {weekly, monthly, yearly})
            check(events[{i, u}] == plain.at({i, u}), "gated: the weekly, monthly and yearly updates fall on the engine's own days");
        for (int k = 0; k < 3; ++k) {
            std::int32_t v; std::memcpy(&v, world.ais[i].data() + w.counters[k].offset, 4);
            check(v == plain_counters[i][k], "gated: the counters end where the engine leaves them");
        }
        const auto& daily_days = events[{i, daily}];
        if (is_human(i) || i == 7) check(daily_days.size() == days, "a human and an AI at war run the daily update every day");
        else {
            check(daily_days.size() == days / 7 || daily_days.size() == days / 7 + 1, "an AI at peace runs the daily update once a week");
            for (auto d : daily_days) check((country_id(i) & 0xffffffu) % 7 == static_cast<std::uint32_t>(d) % 7, "on its own weekday");
        }
    }
    set_war(7, 0);

    // ---- 2. contact ------------------------------------------------------------------------------------------------
    // Countries 0..19 keep their own tables covering every index; 20..39 cover only indices below 10, so their flags
    // for human 13 come from the diplomacy store. Each AI is met through exactly one of four ways, or not at all.
    std::mt19937 random(58);
    std::vector<std::vector<std::uint32_t>> tables(count, std::vector<std::uint32_t>(count, 0));
    std::vector<Diplomacy> stores(count);
    std::vector<bool> expected(count, true);
    std::vector<unsigned char> blank_relation(0x200, 0);
    image.at<unsigned char*>(default_relation) = blank_relation.data();
    std::vector<unsigned char> default_holder(0x40, 0);
    image.at<unsigned char*>(default_store) = default_holder.data();
    store_vtable_true[0x88 / 8] = reinterpret_cast<void*>(&slot_88_true);
    store_vtable_false[0x88 / 8] = reinterpret_cast<void*>(&slot_88_false);
    auto noise = [&] { std::uint32_t v = random(); return v & ~(1u << w.communications_bit); };
    for (std::uint32_t i = 0; i < count; ++i) {
        auto* c = world.countries[i].data();
        for (auto& v : tables[i]) v = noise();
        const std::int32_t covered = i < 20 ? static_cast<std::int32_t>(count) : 10;
        auto* table = tables[i].data();
        std::memcpy(c + own_table, &table, 8);
        std::memcpy(c + own_count, &covered, 4);
        // The store behind [country + 0x2f10] (slot 0x88 true) for even countries; odd ones fall back to the global.
        // The lookup reads the store at [holder + 0x10] + 0x3000.
        auto& d = stores[i];
        auto* vt = (i % 2 == 0) ? store_vtable_true : store_vtable_false;
        std::memcpy(d.holder.data(), &vt, 8);
        auto* store_base = d.store.data();
        std::memcpy(d.holder.data() + 0x10, &store_base, 8);
        auto* holder = d.holder.data();
        std::memcpy(c + store_owner, &holder, 8);
    }
    // Each store's lookup sees the store object at [holder + 0x10] + 0x3000; lay its fields out there.
    auto put_store = [&](Diplomacy& d, const std::vector<std::pair<std::uint32_t, std::uint32_t>>& rows) {
        d.ids.clear(); d.values.clear(); d.pointers.clear();
        auto sorted = rows;
        std::sort(sorted.begin(), sorted.end());
        for (auto& [id, flags] : sorted) {
            d.ids.push_back(id);
            d.values.emplace_back(0x200, 0);
            std::memcpy(d.values.back().data() + relation_value, &flags, 4);
        }
        for (auto& v : d.values) d.pointers.push_back(v.data());
        auto* s = d.store.data() + country_field(0x3000);  // a country: its sub-object moved with the country's fields
        void* self_marker = nullptr;
        std::memcpy(s + 8, &self_marker, 8);
        auto* ids = d.ids.data();
        auto* ptrs = d.pointers.data();
        const std::int32_t n = static_cast<std::int32_t>(d.ids.size());
        std::memcpy(s + 0x60, &ids, 8);
        std::memcpy(s + 0x6c, &n, 4);
        std::memcpy(s + 0x18, &ptrs, 8);
    };
    const std::uint32_t bit = 1u << w.communications_bit;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (is_human(i)) continue;
        const int way = static_cast<int>(i % 5);  // 0 unmet; 1 own table to human 0; 2 human 0's table to it;
                                                  // 3 store (to human 13); 4 human 13's table to it
        std::vector<std::pair<std::uint32_t, std::uint32_t>> rows{{country_id(13), noise()}, {country_id(0), noise()}};
        if (way == 1) tables[i][0] |= bit;
        if (way == 2) tables[0][i] |= bit;
        if (way == 3 && i >= 20) rows[0].second |= bit;
        if (way == 3 && i < 20) tables[i][13] |= bit;
        if (way == 4) tables[13][i] |= bit;
        put_store(stores[i], rows);
        expected[i] = way != 0;
    }
    // Odd countries reach the default store (slot 0x88 false). It answers for the other country, not the asking one, so
    // every odd AI past 19 asking about human 13 sees the same flags there: they carry no bit, and those AIs whose only
    // way was the store are unmet.
    static Diplomacy shared_default;
    put_store(shared_default, {{country_id(13), noise()}});
    auto* shared_base = shared_default.store.data();
    std::memcpy(default_holder.data() + 0x10, &shared_base, 8);
    for (std::uint32_t i = 21; i < count; i += 2) if (i % 5 == 3) expected[i] = false;
    smt::enable_unmet_cadence(true);
    set_day(first + days + 1);
    for (std::uint32_t i = 0; i < count; ++i)
        check(smt::met_a_human(world.countries[i].data()) == expected[i], "met_a_human equals the flags, for every way and path");
    {   // A country the day's table does not cover (created after it was built): met, so it keeps the week.
        std::vector<unsigned char> newcomer(country_size, 0);
        const std::uint32_t id = country_id(count + 3);
        std::memcpy(newcomer.data() + w.country_id_offset, &id, 4);
        check(smt::met_a_human(newcomer.data()) && smt::ai_cadence_days(newcomer.data()) == 7, "an uncovered country keeps the week");
    }
    std::uint32_t unmet = 0;
    for (std::uint32_t i = 0; i < count; ++i) unmet += !expected[i];
    check(unmet >= 6 && unmet <= count - humans.size() - 10, "a mix of met and unmet AIs");

    // Cadence over 120 days, through the gate with a counting planner.
    static std::atomic<int> runs[count];
    smt::original_ai_planner = [](void* ai) -> std::uintptr_t {
        runs[*reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(ai) + index_at)].fetch_add(1);
        return 1;
    };
    for (auto& r : runs) r = 0;
    phase();
    set_war(9, 1);
    const std::int32_t start = first + days + 2;
    for (std::int32_t d = 0; d < 120; ++d) {
        set_day(start + d);
        bool morning[count];
        for (std::uint32_t i = 0; i < count; ++i) morning[i] = smt::ai_cadence_skip(world.countries[i].data());
        std::atomic<int> disagreements{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) threads.emplace_back([&] {
            for (std::uint32_t i = 0; i < count; ++i) if (smt::ai_cadence_skip(world.countries[i].data()) != morning[i]) ++disagreements; });
        for (auto& t : threads) t.join();
        check(disagreements == 0, "concurrent callers agree");
        for (std::uint32_t i = 0; i < count; ++i) {
            const int before = runs[i];
            smt::ai_planner_entry(world.ais[i].data());
            const bool ran = runs[i] == before + 1;
            const std::uint32_t index = country_id(i) & 0xffffffu, day = static_cast<std::uint32_t>(start + d);
            bool want;
            if (is_human(i) || i == 9) want = true;
            else if (expected[i]) want = index % 7 == day % 7;
            else want = index % 30 == day % 30;
            check(ran == want, "an unmet AI plans once in 30 days, a met one once in 7, war and humans daily");
            check(smt::ai_cadence_days(world.countries[i].data()) == ((is_human(i) || expected[i]) ? 7u : 30u), "the cadence it reports");
        }
    }
    for (std::uint32_t i = 0; i < count; ++i)
        if (!is_human(i) && i != 9 && !expected[i]) check(runs[i] == 4, "120 days: an unmet AI plans four times");
    set_war(9, 0);

    // First contact in the evening counts from the next day.
    std::uint32_t late = 0;
    for (std::uint32_t i = 1; i < 20; ++i) if (!expected[i] && !is_human(i)) { late = i; break; }
    check(late != 0, "an unmet AI with its own table");
    const std::int32_t contact_day = start + 200;
    set_day(contact_day, 1);
    check(!smt::met_a_human(world.countries[late].data()), "unmet in the morning");
    tables[late][0] |= bit;
    set_day(contact_day, 22);
    check(!smt::met_a_human(world.countries[late].data()), "first contact in the evening: still unmet that day");
    set_day(contact_day + 1, 0);
    check(smt::met_a_human(world.countries[late].data()), "met from the next day");
    tables[late][0] &= ~bit;

    // No human in the game (observer play): nobody to meet, so every AI is unmet, those with communications too.
    for (auto h : humans) { const std::int32_t zero = 0; std::memcpy(world.countries[h].data() + w.human_players_offset, &zero, 4); }
    const std::int32_t observed = contact_day + 3;
    set_day(observed);
    std::uint32_t had_contact = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        check(!smt::met_a_human(world.countries[i].data()) && smt::ai_cadence_days(world.countries[i].data()) == 30,
              "observer play: every AI is unmet");
        had_contact += expected[i];
    }
    check(had_contact >= 10, "observer play: the AIs that had communications with the humans are unmet too");
    for (auto& r : runs) r = 0;
    for (std::int32_t d = 0; d < 30; ++d) {
        set_day(observed + d);
        for (std::uint32_t i = 0; i < count; ++i) smt::ai_planner_entry(world.ais[i].data());
    }
    for (std::uint32_t i = 0; i < count; ++i)
        check(runs[i] == 1, "observer play: every country plans once in 30 days through the gate");
    for (auto h : humans) { const std::int32_t one = 1; std::memcpy(world.countries[h].data() + w.human_players_offset, &one, 4); }

    // The feature off: weekly for everyone.
    smt::enable_unmet_cadence(false);
    set_day(contact_day + 5);
    for (std::uint32_t i = 0; i < count; ++i) check(smt::ai_cadence_days(world.countries[i].data()) == 7, "feature off: weekly");
    std::printf("ai_cadence_test: passed (%d days x %u AIs through the engine planner, %u unmet of %u AIs)\n", days, count,
                unmet, count - static_cast<std::uint32_t>(humans.size()));
    return 0;
}
