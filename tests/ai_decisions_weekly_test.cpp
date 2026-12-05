// The AI decision planner held to the planning days (feature ai_decisions_weekly). Usage:
//     ai_decisions_weekly_test <build-id> <ai_decisions_weekly.bin>
//
// The fixture (tools/ai_decisions_weekly.py --fixture) holds the decision planner, the minister's country getter, the
// interior minister that calls the planner, and the country virtual the getter ends in. They are laid out at their own
// RVAs in a reserved fake image, with the globals the getter and the predicate read at theirs, so the getter that runs
// is the engine's own, and the hook is installed with MinHook on the engine's planner bytes, as the DLL installs it.
//
// A galaxy of 40 countries (two human, ten at war) with their AI objects and interior ministers runs 70 days. Through
// the planner's own address, a human weighs decisions every day, and every AI, at war or at peace, only on its weekday;
// with ai_unmet_monthly in observer play (no human), only on its day of the month. Multiplayer, a minister whose AI
// names a stale id, and the unarmed feature weigh every day. Eight threads asking at once agree with the serial
// answers, and the held and passed counts and the activity line equal the days the test expects.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_decisions_weekly.hpp"
#include "activity_reading.hpp"
#include "build_adapter.hpp"
#include "parallel_guard.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include "MinHook.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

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
        for (std::uintptr_t p = low; p < high; p += page) {
            MEMORY_BASIC_INFORMATION info{};
            VirtualQuery(base + p, &info, sizeof info);
            DWORD old = 0;
            if (info.State == MEM_COMMIT) check(VirtualProtect(base + p, page, protect == PAGE_READWRITE && info.Protect == PAGE_EXECUTE_READWRITE
                                                                                ? PAGE_EXECUTE_READWRITE : protect, &old) != 0, "protect a fake page");
            else check(VirtualAlloc(base + p, page, MEM_COMMIT, protect) == base + p, "commit fake image pages");
        }
        return base + rva;
    }
    template <class T> T& at(std::uintptr_t rva) { return *reinterpret_cast<T*>(base + rva); }
};

struct Block { std::uint32_t rva, size; std::vector<unsigned char> code; };

std::vector<Block> read_fixture(const char* path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTADW01", 8) == 0, "fixture header");
    std::uint32_t count = 0;
    std::memcpy(&count, data.data() + 8, 4);
    check(count == 4, "four routines in the fixture");
    std::vector<Block> out;
    std::size_t at = 12;
    for (std::uint32_t i = 0; i < count; ++i) {
        check(at + 8 <= data.size(), "routine record header");
        Block b{};
        std::memcpy(&b.rva, data.data() + at, 4);
        std::memcpy(&b.size, data.data() + at + 4, 4);
        at += 8;
        check(at + b.size <= data.size(), "routine record bytes");
        b.code.assign(data.begin() + at, data.begin() + at + b.size);
        at += b.size;
        out.push_back(std::move(b));
    }
    check(at == data.size(), "nothing after the last routine");
    return out;
}

// ---- the world ------------------------------------------------------------------------------------------------------
// A minister holds its AI object at +8 (the getter's first load). The AI object's virtual at 0x30 answers the AI core,
// whose +0x3a0 is the country id (the weekly AI layout's ai_country_offset). A country's vtable has, at 0x38, the
// engine's own "return the object itself".
constexpr std::size_t country_size = 0x3800, core_size = 0x400, wrapper_size = 0x40, minister_size = 0x40;
void* ai_core_of(void* wrapper) { return *reinterpret_cast<void**>(static_cast<unsigned char*>(wrapper) + 0x10); }
void* wrapper_vtable[0x20] = {};

std::uint32_t country_id(std::uint32_t index) { return index | ((index * 5u + 1u) << 24); }

std::atomic<std::uint64_t> weighed{0};
std::vector<std::vector<std::int32_t>> weighed_days;
std::int32_t today = 0;
bool recording = true;
std::vector<unsigned char*> ministers;

void recorder(void* minister) {
    weighed.fetch_add(1, std::memory_order_relaxed);
    if (!recording) return;
    for (std::size_t i = 0; i < ministers.size(); ++i)
        if (ministers[i] == minister) { weighed_days[i].push_back(today); return; }
    check(false, "the planner ran for a minister the test did not make");
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: ai_decisions_weekly_test <build-id> <ai_decisions_weekly.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const auto& w = build->weekly_ai;
    const auto& d = build->ai_decisions_weekly;
    check((build->features2 & smt::bit(smt::Feature2::ai_decisions_weekly)) && d.planner.size && d.country_of.size && d.call_site,
          "the build offers the feature and its layout");
    check(w.ai_country_offset == 0x3a0 && w.registry_entry_stride == 16, "the layout the world below is built on");
    const auto fixture = read_fixture(argv[2]);
    const Block &planner = fixture[0], &getter = fixture[1], &caller = fixture[2], &self = fixture[3];
    check(planner.rva == d.planner.rva && smt::routine_matches(d.planner, planner.code.data(), planner.size), "fixture: the reviewed planner");
    check(getter.rva == d.country_of.rva && smt::routine_matches(d.country_of, getter.code.data(), getter.size), "fixture: the reviewed getter");
    check(caller.rva <= d.call_site && d.call_site + 5 <= caller.rva + caller.size, "fixture: the caller holds the call site");
    check(self.size == 4 && std::memcmp(self.code.data(), "\x48\x8b\xc1\xc3", 4) == 0, "fixture: the country virtual returns itself");

    Image image(0x3400000);
    for (const auto& b : fixture) std::memcpy(image.commit(b.rva, b.size, PAGE_EXECUTE_READWRITE), b.code.data(), b.size);
    check(smt::decision_call_matches(image.base, d), "the minister's call instruction calls the planner");
    {   // A moved call site, or a call to anything else, is refused.
        smt::AiDecisionsLayout moved = d;
        moved.call_site += 1;
        check(!smt::decision_call_matches(image.base, moved), "a moved call site is refused");
        moved = d;
        moved.planner.rva += 0x10;
        check(!smt::decision_call_matches(image.base, moved), "a call to another routine is refused");
    }
    // The getter's globals: the country registry and the placeholder; the predicate's: the game state, multiplayer.
    std::uintptr_t placeholder_rva = 0;
    for (std::size_t i = 0; i + 7 <= getter.size; ++i)  // mov rcx, [rip+disp] (48 8b 0d): the placeholder load
        if (getter.code[i] == 0x48 && getter.code[i + 1] == 0x8b && getter.code[i + 2] == 0x0d) {
            std::int32_t disp; std::memcpy(&disp, getter.code.data() + i + 3, 4);
            placeholder_rva = getter.rva + i + 7 + disp;
        }
    check(placeholder_rva != 0, "the getter loads its placeholder");
    image.commit(placeholder_rva, 8);
    image.commit(w.country_registry_global_rva, 8);
    image.commit(w.game_state_global_rva, 8);
    image.commit(build->multiplayer.global_rva, 8);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);

    constexpr std::uint32_t count = 40;
    const std::vector<std::uint32_t> humans{0, 13};
    const auto is_human = [&](std::uint32_t i) { return i == humans[0] || i == humans[1]; };
    std::vector<std::vector<unsigned char>> countries(count, std::vector<unsigned char>(country_size)),
        cores(count + 1, std::vector<unsigned char>(core_size)), wrappers(count + 1, std::vector<unsigned char>(wrapper_size)),
        minister_objects(count + 1, std::vector<unsigned char>(minister_size));
    std::vector<unsigned char> entries(count * w.registry_entry_stride, 0), registry(0x40, 0), state(w.date_offset + 8, 0),
        placeholder(country_size, 0), multiplayer(0x400, 0);
    void* country_vtable[0x10] = {};
    country_vtable[0x38 / 8] = image.base + self.rva;
    wrapper_vtable[0x30 / 8] = reinterpret_cast<void*>(&ai_core_of);
    { void* vt = country_vtable; std::memcpy(placeholder.data(), &vt, 8); }
    const std::uint32_t stale = 0xffffffffu;
    std::memcpy(placeholder.data() + w.country_id_offset, &stale, 4);
    for (std::uint32_t i = 0; i <= count; ++i) {
        // Minister i reaches country i; minister `count` names a stale id (country 5's index, another generation).
        const std::uint32_t id = i < count ? country_id(i) : (5u | (0x7fu << 24));
        if (i < count) {
            auto* c = countries[i].data();
            void* vt = country_vtable;
            std::memcpy(c, &vt, 8);
            std::memcpy(c + w.country_id_offset, &id, 4);
            std::memcpy(entries.data() + i * w.registry_entry_stride + w.registry_entry_object_offset, &c, 8);
        }
        std::memcpy(cores[i].data() + w.ai_country_offset, &id, 4);
        void* vt = wrapper_vtable;
        std::memcpy(wrappers[i].data(), &vt, 8);
        void* core = cores[i].data();
        std::memcpy(wrappers[i].data() + 0x10, &core, 8);
        void* wrapper = wrappers[i].data();
        std::memcpy(minister_objects[i].data() + 8, &wrapper, 8);
        ministers.push_back(minister_objects[i].data());
    }
    for (auto h : humans) { const std::int32_t one = 1; std::memcpy(countries[h].data() + w.human_players_offset, &one, 4); }
    for (std::uint32_t i = 20; i < 30; ++i) { const std::int32_t wars = 1; std::memcpy(countries[i].data() + w.at_war_offset, &wars, 4); }
    auto* entry_data = entries.data();
    std::memcpy(registry.data() + w.registry_entries_offset, &entry_data, 8);
    std::memcpy(registry.data() + w.registry_count_offset, &count, 4);
    image.at<unsigned char*>(w.country_registry_global_rva) = registry.data();
    image.at<unsigned char*>(placeholder_rva) = placeholder.data();
    image.at<unsigned char*>(w.game_state_global_rva) = state.data();
    image.at<unsigned char*>(build->multiplayer.global_rva) = nullptr;
    auto set_day = [&](std::int32_t day) {
        today = day;
        const std::int32_t date = w.date_epoch + day * w.hours_per_day;
        std::memcpy(state.data() + w.date_offset, &date, 4);
    };
    weighed_days.assign(count + 1, {});

    // ---- the engine's getter, as the planner asks it -----------------------------------------------------------------
    using CountryOf = unsigned char* (*)(void*);
    const auto country_of = reinterpret_cast<CountryOf>(image.base + getter.rva);
    for (std::uint32_t i = 0; i < count; ++i) check(country_of(ministers[i]) == countries[i].data(), "the getter answers the minister's country");
    check(country_of(ministers[count]) == placeholder.data(), "a stale id gets the placeholder");

    // ---- unarmed: before the bindings, every weighing runs ---------------------------------------------------------------
    smt::original_decision_planner = &recorder;
    set_day(2210 * 360);
    for (std::uint32_t i = 0; i <= count; ++i) smt::decision_planner_entry(ministers[i]);
    check(weighed.load() == count + 1 && smt::ai_decisions_held() == 0, "unarmed: every minister weighs");
    for (auto& v : weighed_days) v.clear();
    weighed = 0;

    // ---- the production hook on the engine's planner bytes ----------------------------------------------------------
    smt::arm_multiplayer_guard(image.base, build->multiplayer);
    smt::configure_weekly_ai(image.base, w);
    smt::enable_unmet_cadence(false);
    smt::configure_ai_decisions_weekly(image.base, w, d);
    check(smt::parallel_work_allowed(), "the guard reads single-player");
    void* target = image.base + planner.rva;
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(target, reinterpret_cast<void*>(&smt::decision_planner_entry),
                        reinterpret_cast<void**>(&smt::original_decision_planner)) == MH_OK &&
          MH_EnableHook(target) == MH_OK, "MinHook accepts the engine's planner prologue");
    check(smt::original_decision_planner != nullptr && smt::original_decision_planner != &recorder, "MinHook filled the trampoline");
    // The trampoline would run the engine's whole planner; the test records instead.
    smt::original_decision_planner = &recorder;
    const auto engine_planner = reinterpret_cast<smt::DecisionPlanner>(target);

    // ---- 1. the week: humans daily, every AI on its weekday, at war or at peace -----------------------------------------
    constexpr std::int32_t first = 2210 * 360 + 3, days = 70;
    const auto held_before = smt::ai_decisions_held(), passed_before = smt::ai_decisions_passed();
    const auto reading_before = activity_reading("ai_decisions_weekly");
    check(reading_before.registered, "the feature has an activity line");
    std::uint64_t expected_held = 0, expected_passed = 0;
    for (std::int32_t day = 0; day < days; ++day) {
        set_day(first + day);
        for (std::uint32_t i = 0; i <= count; ++i) engine_planner(ministers[i]);
    }
    for (std::uint32_t i = 0; i <= count; ++i) {
        const auto& on = weighed_days[i];
        if (i == count) {
            check(on.size() == days, "a minister whose AI names a stale id weighs every day");
            expected_passed += days;
        } else if (is_human(i)) {
            check(on.size() == days, "a human weighs every day");
            expected_passed += days;
        } else {
            check(on.size() == days / 7, "an AI weighs once a week, at war too");
            for (auto day : on) check((country_id(i) & 0xffffffu) % 7 == static_cast<std::uint32_t>(day) % 7, "on its own weekday");
            expected_passed += on.size();
            expected_held += days - on.size();
        }
    }
    check(smt::ai_decisions_held() - held_before == expected_held && smt::ai_decisions_passed() - passed_before == expected_passed,
          "the held and passed counts are the days above");
    const auto reading = activity_reading("ai_decisions_weekly");
    check(reading.work - reading_before.work == expected_held && reading.declined - reading_before.declined == expected_passed,
          "the activity line counts the held weighings as work and the others as declined");

    // ---- 2. observer play with ai_unmet_monthly: nobody to meet, every AI on its day of the month ----------------------
    for (auto h : humans) { const std::int32_t zero = 0; std::memcpy(countries[h].data() + w.human_players_offset, &zero, 4); }
    smt::enable_unmet_cadence(true);
    check(smt::ai_cadence_days(countries[3].data()) == w.unmet_cadence_days, "in observer play every AI is unmet");
    for (auto& v : weighed_days) v.clear();
    for (std::int32_t day = 0; day < 60; ++day) {
        set_day(first + 100 + day);
        for (std::uint32_t i = 0; i < count; ++i) engine_planner(ministers[i]);
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        check(weighed_days[i].size() == 60 / w.unmet_cadence_days, "an unmet AI weighs once a month, at war too");
        for (auto day : weighed_days[i])
            check((country_id(i) & 0xffffffu) % w.unmet_cadence_days == static_cast<std::uint32_t>(day) % w.unmet_cadence_days,
                  "on its own day of the month");
    }
    smt::enable_unmet_cadence(false);
    for (auto h : humans) { const std::int32_t one = 1; std::memcpy(countries[h].data() + w.human_players_offset, &one, 4); }

    // ---- 3. multiplayer: every weighing runs -----------------------------------------------------------------------------
    multiplayer[build->multiplayer.flag_offset] = 1;
    image.at<unsigned char*>(build->multiplayer.global_rva) = multiplayer.data();
    check(!smt::parallel_work_allowed(), "the guard reads multiplayer");
    for (auto& v : weighed_days) v.clear();
    for (std::int32_t day = 0; day < 14; ++day) {
        set_day(first + 200 + day);
        for (std::uint32_t i = 0; i < count; ++i) engine_planner(ministers[i]);
    }
    for (std::uint32_t i = 0; i < count; ++i) check(weighed_days[i].size() == 14, "multiplayer: everyone weighs every day");
    image.at<unsigned char*>(build->multiplayer.global_rva) = nullptr;

    // ---- 4. eight threads at once agree with the serial answers ------------------------------------------------------------
    recording = false;
    set_day(first + 300);
    weighed = 0;
    for (std::uint32_t i = 0; i < count; ++i) engine_planner(ministers[i]);
    const auto serial = weighed.load();
    check(serial > 2 && serial < count, "the day of the thread check holds some and passes some");
    weighed = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&] { for (int r = 0; r < 50; ++r) for (std::uint32_t i = 0; i < count; ++i) engine_planner(ministers[i]); });
    for (auto& t : threads) t.join();
    check(weighed.load() == serial * 8 * 50, "eight threads weigh exactly the serial set");

    check(MH_DisableHook(target) == MH_OK && MH_Uninitialize() == MH_OK, "unhook");
    std::printf("ai decisions weekly: %s, 41 ministers over 70 days (held %llu, weighed %llu), observer month, multiplayer, "
                "8 threads; passed\n", argv[1], static_cast<unsigned long long>(expected_held),
                static_cast<unsigned long long>(expected_passed));
    return 0;
}
