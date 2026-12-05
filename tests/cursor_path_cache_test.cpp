// Feature cursor_path_cache (bit 2^40): CFleetMovementManager::CalcCanMoveTo and its two GUI call sites (the cursor
// update and the map's hover indicator), extracted from the installed executable. The fingerprints are checked at the
// routines' own RVAs in a fake image. CalcCanMoveTo itself (a path query over the galaxy's tables) is not run: a
// stand-in with the same contract answers from a reachability table, and the production detour sits on it. The two
// GUI sites are played by call stubs registered as the sites. The policy is checked case by case, then by a
// differential run in which every answer must equal the stand-in's own computation.
// Usage: cursor_path_cache_test.exe <build-id> <cursor_path_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "activity_reading.hpp"
#include "build_adapter.hpp"
#include "cursor_path_cache.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Span { std::uint64_t site, rva; std::vector<unsigned char> code; };

// ---- the stand-in path query: can manager m reach target t? Changes only with the galaxy (a new day) ---------------------
static int reach_calls = 0;
static unsigned galaxy = 1;
struct Manager { unsigned char bytes[0x40]; unsigned id; };
struct Target { unsigned char bytes[0x40]; unsigned id; };
static bool reachable(const Manager* m, const Target* t) { return ((m->id * 2654435761u) ^ (t->id * 40503u) ^ galaxy) % 3 != 0; }
__attribute__((noinline)) static bool stand_in_can_move(const void* manager, const void* target, void* ai_cache, void* reason) {
    ++reach_calls;
    asm volatile("");
    const bool r = reachable(static_cast<const Manager*>(manager), static_cast<const Target*>(target));
    if (ai_cache) *static_cast<int*>(ai_cache) += 1;
    if (reason) *static_cast<char*>(reason) = r ? 'y' : 'n';
    return r;
}

// A site stub: `sub rsp, 0x28 ; mov rax, target ; call rax ; add rsp, 0x28 ; ret`. The return address the detour sees
// is the stub's call + 2, which the test registers as the reviewed site's return.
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

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::cursor_path_cache) && (build->features & smt::weekly_ai), "named build offers the cursor path cache");
    const auto& layout = build->cursor_path_cache;
    check(layout.max_age_ms == 500 && layout.site_count == 2, "reviewed policy and the two GUI sites");
    FILE* input_file = std::fopen(argv[2], "rb");
    check(input_file, "open private cursor path cache fixture");
    char magic[8];
    std::uint32_t size = 0, site_count = 0;
    check(std::fread(magic, 1, 8, input_file) == 8 && !std::memcmp(magic, "SMTCUR01", 8), "fixture header");
    check(std::fread(&size, 4, 1, input_file) == 1 && size == layout.can_move.size, "routine header");
    std::vector<unsigned char> routine(size);
    check(std::fread(routine.data(), 1, size, input_file) == size, "routine bytes");
    check(std::fread(&site_count, 4, 1, input_file) == 1 && site_count == 2, "site count");
    Span spans[2];
    for (auto& span : spans) {
        std::uint32_t length = 0;
        check(std::fread(&span.site, 8, 1, input_file) == 1 && std::fread(&span.rva, 8, 1, input_file) == 1 &&
              std::fread(&length, 4, 1, input_file) == 1 && length < 0x10000, "site header");
        span.code.resize(length);
        check(std::fread(span.code.data(), 1, length, input_file) == length, "site span");
    }
    check(std::fgetc(input_file) == EOF, "fixture end");
    std::fclose(input_file);
    for (int i = 0; i < 2; ++i)
        check(spans[i].site == layout.sites[i].site && spans[i].rva == layout.sites[i].routine.rva, "fixture sites are the build's sites");

    // Fingerprints through the production check, every routine at its own RVA in a fake image.
    std::uint64_t top = layout.can_move.rva + layout.can_move.size;
    for (const auto& span : spans) if (span.rva + span.code.size() > top) top = span.rva + span.code.size();
    const std::size_t image_size = (top + 0xfff) & ~std::uint64_t{0xfff};
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image + layout.can_move.rva, routine.data(), routine.size());
    for (const auto& span : spans) std::memcpy(image + span.rva, span.code.data(), span.code.size());
    check(!smt::cursor_path_cache_routines_match(image, *build), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::cursor_path_cache_routines_match(image, *build), "CalcCanMoveTo and both GUI routines match");
    int mutations = 0;
    for (std::uint64_t at : {layout.can_move.rva + 0x40, spans[0].rva + 0x30, spans[1].rva + 0x30, spans[0].site + 2, spans[1].site + 4}) {
        image[at] ^= 0x01;
        check(!smt::cursor_path_cache_routines_match(image, *build), "a modified routine or call target is refused");
        image[at] ^= 0x01;
        ++mutations;
    }
    {
        smt::BuildAdapter off = *build;
        off.cursor_path_cache.max_age_ms = 0;
        check(!smt::cursor_path_cache_routines_match(image, off), "a layout without an age limit is refused");
        off = *build;
        off.cursor_path_cache.site_count = 0;
        check(!smt::cursor_path_cache_routines_match(image, off), "a layout without sites is refused");
        smt::GuiCallSite moved[2] = {layout.sites[0], layout.sites[1]};
        moved[1].site += 1;
        off = *build;
        off.cursor_path_cache.sites = moved;
        check(!smt::cursor_path_cache_routines_match(image, off), "a site off its call is refused");
        mutations += 3;
    }

    // The date the cache keys on, and a base that maps the layout's RVAs onto this test's objects.
    const auto& weekly = build->weekly_ai;
    static unsigned char state[0x400];
    static unsigned char* state_slot = state;
    auto set_day = [&](std::int32_t d) {
        const std::int32_t hours = weekly.date_epoch + d * weekly.hours_per_day;
        std::memcpy(state + weekly.date_offset, &hours, 4);
    };
    const auto base_address = reinterpret_cast<std::uintptr_t>(&state_slot) - weekly.game_state_global_rva;
    const auto* base = reinterpret_cast<const unsigned char*>(base_address);
    auto* stubs = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(stubs, "site stubs");
    void* target = reinterpret_cast<void*>(&stand_in_can_move);
    using CanMove = bool (*)(const void*, const void*, void*, void*);
    const auto cursor = reinterpret_cast<CanMove>(stubs);
    const unsigned char* cursor_return = make_site(stubs, target);
    const auto hover = reinterpret_cast<CanMove>(stubs + 0x40);
    const unsigned char* hover_return = make_site(stubs + 0x40, target);
    const auto order = reinterpret_cast<CanMove>(stubs + 0x80);       // any other caller: an order, the AI
    make_site(stubs + 0x80, target);
    FlushInstructionCache(GetCurrentProcess(), stubs, 0x1000);
    const smt::GuiCallSite sites[2] = {{reinterpret_cast<std::uintptr_t>(cursor_return) - 5 - base_address, {}},
                                       {reinterpret_cast<std::uintptr_t>(hover_return) - 5 - base_address, {}}};
    smt::CursorPathCacheLayout test_layout = layout;
    test_layout.sites = sites;
    smt::reset_gui_thread();
    smt::configure_cursor_path_cache(base, weekly, test_layout, &fake_clock);
    check(MH_Initialize() == MH_OK && MH_CreateHook(target, reinterpret_cast<void*>(&smt::calc_can_move_to_entry),
                                                     reinterpret_cast<void**>(&smt::original_calc_can_move_to)) == MH_OK &&
          MH_EnableHook(target) == MH_OK, "production detour on the stand-in query");
    auto truth = [&](const Manager& m, const Target& t) { return reachable(&m, &t); };

    static Manager managers[40];
    static Target targets[60];
    for (unsigned i = 0; i < 40; ++i) managers[i].id = i + 1;
    for (unsigned i = 0; i < 60; ++i) targets[i].id = 1000 + i;
    set_day(300);
    now_ms = 50000;
    Manager& m = managers[0];
    Target& t = targets[0];
    // Any other caller: always computed, and so is a GUI call with an AI cache or a reason.
    int before = reach_calls;
    for (int i = 0; i < 3; ++i) order(&m, &t, nullptr, nullptr);
    check(reach_calls - before == 3 && smt::cursor_path_cache_passed() == 3, "other callers always reach the engine");
    {
        const ActivityReading a = activity_reading("cursor_path_cache");
        check(a.registered && a.work == 0 && a.other == 0 && a.declined == 0 && smt::cursor_path_cache_gui_passed() == 0,
              "the AI's and the simulation's path checks are not the feature's chances: its activity line counts none of them");
    }
    int cache_out = 0;
    char reason = 0;
    before = reach_calls;
    cursor(&m, &t, &cache_out, nullptr); cursor(&m, &t, &cache_out, nullptr);
    cursor(&m, &t, nullptr, &reason); cursor(&m, &t, nullptr, &reason);
    check(reach_calls - before == 4 && cache_out == 2 && reason != 0, "a GUI call with an AI cache or a reason computes");
    // Both GUI sites: computed once, then kept; the two sites share answers for the same fleet and target.
    before = reach_calls;
    check(cursor(&m, &t, nullptr, nullptr) == truth(m, t) && reach_calls - before == 1, "the cursor computes once");
    now_ms += 100;
    check(cursor(&m, &t, nullptr, nullptr) == truth(m, t) && reach_calls - before == 1, "then keeps");
    check(hover(&m, &t, nullptr, nullptr) == truth(m, t) && reach_calls - before == 1, "the hover indicator shares the answer");
    // The age limit, then the day (before any other key can share the entry's slot).
    now_ms += 399;
    check(cursor(&m, &t, nullptr, nullptr) == truth(m, t) && reach_calls - before == 1, "kept just under 500 ms");
    now_ms += 1;
    check(cursor(&m, &t, nullptr, nullptr) == truth(m, t) && reach_calls - before == 2, "computed again at 500 ms");
    set_day(301);
    check(cursor(&m, &t, nullptr, nullptr) == truth(m, t) && reach_calls - before == 3, "a new day computes again");
    // Another target, another fleet: their own answers.
    check(cursor(&m, &targets[1], nullptr, nullptr) == truth(m, targets[1]) && reach_calls - before == 4, "another target computes");
    check(cursor(&managers[1], &t, nullptr, nullptr) == truth(managers[1], t) && reach_calls - before == 5, "another fleet computes");
    // The galaxy changing inside a day: the kept answer for under 500 ms, then the new one.
    {
        Target* changed = nullptr;
        for (auto& c : targets) {
            const bool now_answer = truth(m, c);
            ++galaxy;
            const bool next_answer = truth(m, c);
            --galaxy;
            if (now_answer != next_answer) { changed = &c; break; }
        }
        check(changed, "a target whose answer the galaxy change flips");
        const bool old_answer = cursor(&m, changed, nullptr, nullptr);
        ++galaxy;
        now_ms += 200;
        check(cursor(&m, changed, nullptr, nullptr) == old_answer, "within the age limit: the kept answer");
        now_ms += 300;
        check(cursor(&m, changed, nullptr, nullptr) == truth(m, *changed) && truth(m, *changed) != old_answer, "after it: the new answer");
    }
    // No game state: every call computes. Another thread: passed through.
    state_slot = nullptr;
    before = reach_calls;
    cursor(&m, &t, nullptr, nullptr); cursor(&m, &t, nullptr, nullptr);
    check(reach_calls - before == 2, "before a game state exists, every call computes");
    state_slot = state;
    cursor(&m, &t, nullptr, nullptr);
    before = reach_calls;
    cursor(&m, &t, nullptr, nullptr);
    check(reach_calls == before, "kept on the GUI thread");
    struct Ask { CanMove site; Manager* m; Target* t; } other{cursor, &m, &t};
    HANDLE thread = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        auto* a = static_cast<Ask*>(p);
        a->site(a->m, a->t, nullptr, nullptr);
        return 0;
    }, &other, 0, nullptr);
    check(thread && WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0, "second thread");
    CloseHandle(thread);
    check(reach_calls - before == 1, "a second thread is never answered from the cache");
    {
        // The GUI calls the cache could not take: four with an AI cache or a reason, two before a game state, one from
        // another thread.
        const ActivityReading a = activity_reading("cursor_path_cache");
        check(a.declined == 7 && smt::cursor_path_cache_gui_passed() == 7 && smt::cursor_path_cache_passed() == 10,
              "a GUI call the cache could not take is declined in the activity line");
        check(a.work == smt::cursor_path_cache_kept() && a.other == smt::cursor_path_cache_computed() && a.work > 0,
              "the activity line's work is the kept GUI answers, its other the computed ones");
    }
    // More fleets than slots, all asked about the same targets: each keeps its own answer.
    for (int pass = 0; pass < 2; ++pass)
        for (auto& f : managers)
            for (int k = 0; k < 3; ++k)
                check(cursor(&f, &targets[k], nullptr, nullptr) == truth(f, targets[k]), "fleets sharing slots keep their own answers");

    // Configuring again forgets every kept answer.
    cursor(&m, &t, nullptr, nullptr);
    smt::configure_cursor_path_cache(base, weekly, test_layout, &fake_clock);
    before = reach_calls;
    cursor(&m, &t, nullptr, nullptr);
    check(reach_calls - before == 1 && smt::cursor_path_cache_kept() == 0, "a new configuration keeps nothing from before");

    // Differential: 12 selected fleets, the mouse over one of 60 targets, the galaxy changing only on a new day.
    smt::configure_cursor_path_cache(base, weekly, test_layout, &fake_clock);
    std::mt19937 random(4242);
    std::int32_t day = 500;
    set_day(day);
    std::uint64_t calls = 0;
    unsigned hovered = 0;
    for (int frame = 0; frame < 20000; ++frame) {
        now_ms += 5 + random() % 20;
        if (random() % 8 == 0) hovered = random() % 60;
        if (random() % 900 == 0) { ++galaxy; set_day(++day); }
        for (unsigned f = 0; f < 12; ++f) {
            const auto site = (f + static_cast<unsigned>(frame)) % 2 ? cursor : hover;
            const bool got = site(&managers[f], &targets[hovered], nullptr, nullptr);
            ++calls;
            if (got != truth(managers[f], targets[hovered])) { std::fprintf(stderr, "frame %d\n", frame); check(false, "differential: a kept answer differs"); }
        }
    }
    const std::uint64_t kept = smt::cursor_path_cache_kept(), computed = smt::cursor_path_cache_computed();
    check(kept + computed == calls && kept > calls * 3 / 4, "differential: every GUI call accounted, most kept");
    check(MH_DisableHook(target) == MH_OK && MH_RemoveHook(target) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    std::printf("PASS: cursor path cache on %s: CalcCanMoveTo and the cursor and hover routines fingerprinted; other callers, "
                "and GUI calls with an AI cache or a reason, always computed; kept per fleet and target for under 500 ms on one "
                "game day; second thread passed through; differential run %llu calls, %llu kept, all equal; %d mutations "
                "refused; game not launched.\n",
                build->id, static_cast<unsigned long long>(calls), static_cast<unsigned long long>(kept), mutations);
}
