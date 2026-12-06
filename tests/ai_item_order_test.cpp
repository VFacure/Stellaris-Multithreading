// The AI dispatcher's items started costliest first, and the AI phase timed per item (feature ai_item_order). Usage:
//     ai_item_order_test <build-id> <ai_item_order.bin>
//
// The fixture (tools/ai_item_order.py --fixture) holds the engine's AI dispatcher. It runs at its own RVA in a reserved
// fake image: its globals are model values (the game state's country count, the job pool's worker count, the AI debug
// flag, the task threads flag, the ticks per turn), and each routine it calls is a stand-in. The frame-smoothing
// runner's and the parallel-for's stand-ins run the engine's claim loop (one shared counter, `grain` items per claim)
// over real threads and call each claimed item's slot +0x40 through the list they were handed, as the tool proves the
// engine's do; they record the list. The items are model AIs whose slot +0x40 is the production update window
// (country_ai_update_entry) in front of a model update that counts its calls and spins for the item's cost. The hook is
// installed with MinHook on the engine's own bytes, as the DLL installs it, with the window's timing set.
//
// Cases:
// - The policy alone: the order is a stable sort, costliest first; control days are the multiples of four.
// - The engine alone, on its three paths (the runner, the parallel-for, the serial loop): every item runs once, on its
//   own object, through the engine's own list.
// - Behind the hook, three weeks of days on one thread (so the claim order is the order handed over): every item runs
//   once on its own object; the engine's list is never written; on an ordered day the runner gets a copy whose order
//   is the stable sort of the hook's predictions, which come from the same weekday of an earlier week (no prediction:
//   the engine's order); the large items of a weekday come first from the second week on; on a control day the runner
//   gets the engine's own list.
// - Eight threads: every item once, the items timed.
// - Left to the engine, each with the engine's own list: the debug flag, another tick rate, the task threads off (the
//   serial loop, in the engine's order), another thread, a multiplayer session, one item, more than the capacity, no
//   game day.
// - The window: its days, its longest item named by country, the report's line, and the activity counts.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_item_order.hpp"
#include "ai_weight_cache.hpp"
#include "build_adapter.hpp"
#include "feature_activity.hpp"
#include "smt_api.hpp"
#include "MinHook.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

static void check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

namespace {
constexpr std::size_t page = 0x1000;
struct External { std::uint32_t kind, offset; std::uint64_t target; };  // kind: 0 call, 1 jump, 2 rip, 3 gs
struct Block { std::uint64_t rva = 0; std::uint32_t size = 0; std::vector<unsigned char> code; std::vector<External> externals; };

Block read_fixture(const char* path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTAIO01", 8) == 0, "fixture header");
    check(get<std::uint32_t>(data.data() + 8) == 1, "one routine in the fixture");
    Block b;
    std::size_t at = 12;
    check(at + 12 <= data.size(), "routine record header");
    b.rva = get<std::uint64_t>(data.data() + at);
    b.size = get<std::uint32_t>(data.data() + at + 8);
    at += 12;
    check(at + b.size + 4 <= data.size(), "routine record bytes");
    b.code.assign(data.begin() + at, data.begin() + at + b.size);
    at += b.size;
    const std::uint32_t n = get<std::uint32_t>(data.data() + at);
    at += 4;
    for (std::uint32_t k = 0; k < n; ++k) {
        check(at + 16 <= data.size(), "external record");
        b.externals.push_back({get<std::uint32_t>(data.data() + at), get<std::uint32_t>(data.data() + at + 4),
                               get<std::uint64_t>(data.data() + at + 8)});
        at += 16;
    }
    check(at == data.size(), "nothing after the routine");
    return b;
}

unsigned char* image = nullptr;
unsigned char* commit(std::uint64_t rva, std::size_t bytes) {
    const std::uint64_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
    for (std::uint64_t p = low; p < high; p += page) {
        MEMORY_BASIC_INFORMATION info{};
        VirtualQuery(image + p, &info, sizeof info);
        if (info.State != MEM_COMMIT)
            check(VirtualAlloc(image + p, page, MEM_COMMIT, PAGE_EXECUTE_READWRITE) == image + p, "commit fake pages");
    }
    return image + rva;
}

// Stand-ins: `mov rax, imm64; jmp rax` in a spare area, reached by a rel32 jump written at the engine routine's RVA.
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x2000;
int stubs_placed = 0;
void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    unsigned char* at = commit(rva, 5);
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    at[0] = 0xe9;
    std::memcpy(at + 1, &rel, 4);
}

// ---- the model AIs --------------------------------------------------------------------------------------------------
constexpr std::size_t ai_bytes = 0x1000, world_size = 600;
constexpr std::size_t index_field = 0x10;  // the model's own field: its index in the world
struct Record { std::atomic<int> calls{0}, seq{-1}, wrong_object{0}; };
unsigned char* world = nullptr;
Record records[world_size];
int cost_us[world_size];
std::atomic<int> seq_counter{0};
void* model_vtable[16];
double ticks_per_us = 0;

unsigned char* ai(std::size_t i) { return world + i * ai_bytes; }

std::uintptr_t model_update(void* object) {
    const auto* self = static_cast<unsigned char*>(object);
    const std::size_t i = get<std::uint32_t>(self + index_field);
    check(i < world_size, "an item of the world");
    Record& r = records[i];
    if (self != ai(i)) r.wrong_object.fetch_add(1);
    r.calls.fetch_add(1);
    r.seq.store(seq_counter.fetch_add(1));
    LARGE_INTEGER start{}, now{};
    QueryPerformanceCounter(&start);
    do QueryPerformanceCounter(&now); while (static_cast<double>(now.QuadPart - start.QuadPart) < cost_us[i] * ticks_per_us);
    return 1;
}

// ---- the stand-ins --------------------------------------------------------------------------------------------------
struct Seen { void** list = nullptr; int calls = 0; };
Seen runner_seen, pfor_seen;
using Update = std::uintptr_t (*)(void*);
void call_item(void* item) { reinterpret_cast<Update>((*static_cast<void* const* const*>(item))[8])(item); }

void claim_loop(void** list, int begin, int end, int grain, int threads) {
    check(grain >= 1, "a grain of at least 1");
    std::atomic<int> counter{begin};
    auto body = [&] {
        for (int i = counter.fetch_add(grain); i < end; i = counter.fetch_add(grain))
            for (int k = i; k < std::min(i + grain, end); ++k) call_item(list[k]);
    };
    threads = std::max(1, std::min(threads, end - begin));
    std::vector<std::thread> workers;
    for (int t = 1; t < threads; ++t) workers.emplace_back(body);
    body();
    for (auto& w : workers) w.join();
}
// The runner: (the descriptor, the list slot's address). Its descriptor: begin +0xc, end +0x10, threads +0x14, grain
// +0x18 (tools/ai_item_order.py; the dispatcher builds it).
void stand_runner(unsigned char* d, void*** slot) {
    runner_seen.list = *slot;
    ++runner_seen.calls;
    check(get<std::int32_t>(d + 0x1c) == 3 && get<std::int32_t>(d + 0x18) == 1, "the runner's descriptor: mode 3, grain 1");
    claim_loop(*slot, get<std::int32_t>(d + 0xc), get<std::int32_t>(d + 0x10), get<std::int32_t>(d + 0x18),
               get<std::int32_t>(d + 0x14));
}
// The parallel-for: (the functor, whose first word is the list, begin, end, mode).
void stand_pfor(void*** functor, std::int32_t begin, std::int32_t end, std::int32_t mode) {
    pfor_seen.list = *functor;
    ++pfor_seen.calls;
    check(mode == 3, "the parallel-for in mode 3");
    claim_loop(*functor, begin, end, 1, 4);
}
void* stand_alloc(std::size_t bytes) { return std::malloc(bytes); }
void stand_fill(std::int32_t* begin, std::int32_t* end, const std::int32_t* value) { for (; begin < end; ++begin) *begin = *value; }
void stand_free(void* p) { std::free(p); }
unsigned char group_object[0x40];
thread_local unsigned char index_record[0x40];
void* stand_group() { return group_object; }
void* stand_getter(void*) { return index_record; }
void stand_never() { check(false, "the dispatcher drew a frame with no frame object"); }

// ---- the switches, the day and the session --------------------------------------------------------------------------
std::int32_t game_day = -1;
bool session_allows = true;
std::int32_t day_reader() noexcept { return game_day; }
bool allowed_reader() noexcept { return session_allows; }

std::uint64_t activity_now(std::size_t slot) {
    for (const smt::ActivityCounter* c = smt::activity_registry.load(); c; c = c->next()) {
        if (std::strcmp(c->name(), "ai_item_order")) continue;
        std::uint64_t totals[smt::activity_slots] = {};
        c->totals(totals);
        return totals[slot];
    }
    check(false, "the feature registers its activity counter");
    return 0;
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: ai_item_order_test <build-id> <ai_item_order.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const smt::AiItemOrderLayout& L = build->ai_item_order;
    check((build->features2 & smt::bit(smt::Feature2::ai_item_order)) && L.dispatcher.size && L.runner.size && L.body.size,
          "the build offers the feature and its routines");
    const std::size_t country_offset = build->weekly_ai.ai_country_offset;
    check(country_offset >= index_field + 8 && country_offset + 4 <= ai_bytes, "the AI's country id fits the model");
    const Block d = read_fixture(argv[2]);
    check(d.rva == L.dispatcher.rva && smt::routine_matches(L.dispatcher, d.code.data(), d.size), "fixture: the reviewed dispatcher");

    // ---- the policy alone ---------------------------------------------------------------------------------------------
    {
        const std::uint64_t cost[] = {5, 9, 5, 0, 9, 1, 0};
        std::int32_t order[7];
        smt::ai_item_order_permutation(cost, 7, order);
        const std::int32_t expected[] = {1, 4, 0, 2, 5, 3, 6};
        check(std::equal(order, order + 7, expected), "the order: costliest first, equal costs in the engine's order");
        check(smt::ai_item_order_control_day(0) && smt::ai_item_order_control_day(8) && !smt::ai_item_order_control_day(9) &&
              !smt::ai_item_order_control_day(-4), "control days: the known multiples of four");
    }

    // ---- the fake image -----------------------------------------------------------------------------------------------
    std::vector<std::uint64_t> calls, rips;
    for (const External& e : d.externals) {
        check(e.kind == 0 || e.kind == 2, "the dispatcher only calls routines and reads globals");
        auto& into = e.kind == 0 ? calls : rips;
        if (std::find(into.begin(), into.end(), e.target) == into.end()) into.push_back(e.target);
    }
    // In decode order (the same on both builds): the allocator, the fill, the parallel-for, the frame's due test, the
    // frame, the group, the index record's getter, the runner, the free; and 13 globals.
    check(calls.size() == 9 && calls[7] == L.runner.rva, "the dispatcher's nine routines, the runner eighth");
    check(std::count_if(d.externals.begin(), d.externals.end(), [&](const External& e) { return e.kind == 0 && e.target == calls[2]; }) == 2,
          "the parallel-for called on two paths");
    check(rips.size() == 13 && rips[4] == L.debug_flag_rva && rips[9] == L.ticks_per_turn_rva && rips[10] == L.task_threads_flag_rva,
          "the dispatcher's globals, the switches where the layout names them");
    const std::uint64_t game_global = rips[2], frame_global = rips[6], pool_global = rips[12];
    std::uint64_t top = d.rva + d.size;
    for (std::uint64_t t : calls) top = std::max(top, t + 16);
    for (std::uint64_t t : rips) top = std::max(top, t + 16);
    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, top + 2 * page, MEM_RESERVE, PAGE_NOACCESS));
    check(image != nullptr, "reserve the fake image");
    std::memcpy(commit(d.rva, d.size), d.code.data(), d.size);
    commit(spare_stubs, spare_end - spare_stubs);
    for (std::uint64_t t : rips) commit(t, 8);
    const void* stands[] = {reinterpret_cast<const void*>(&stand_alloc), reinterpret_cast<const void*>(&stand_fill),
                            reinterpret_cast<const void*>(&stand_pfor), reinterpret_cast<const void*>(&stand_never),
                            reinterpret_cast<const void*>(&stand_never), reinterpret_cast<const void*>(&stand_group),
                            reinterpret_cast<const void*>(&stand_getter), reinterpret_cast<const void*>(&stand_runner),
                            reinterpret_cast<const void*>(&stand_free)};
    for (std::size_t i = 0; i < calls.size(); ++i) place_stub(calls[i], stands[i]);
    alignas(64) static unsigned char countries[0x1000] = {}, game[0x1000] = {}, pool[0x1000] = {};
    put<std::int32_t>(countries + 0xffc, 30);
    put<void*>(game + 0x750, countries);
    put<void*>(image + game_global, game);
    put<void*>(image + frame_global, nullptr);
    put<void*>(image + pool_global, pool);
    auto set_paths = [&](unsigned char debug, unsigned char threads, std::int32_t ticks, std::int32_t workers) {
        put<unsigned char>(image + L.debug_flag_rva, debug);
        put<unsigned char>(image + L.task_threads_flag_rva, threads);
        put<std::int32_t>(image + L.ticks_per_turn_rva, ticks);
        put<std::int32_t>(pool + 0x6c8, workers);
    };

    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    ticks_per_us = static_cast<double>(frequency.QuadPart) / 1e6;
    world = static_cast<unsigned char*>(VirtualAlloc(nullptr, world_size * ai_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    check(world != nullptr, "the model world");
    for (void*& slot : model_vtable) slot = reinterpret_cast<void*>(&stand_never);
    model_vtable[8] = reinterpret_cast<void*>(&smt::country_ai_update_entry);
    smt::original_country_ai_update = &model_update;
    smt::set_ai_update_timing(&smt::ai_item_timed);
    std::vector<void*> list(world_size);
    for (std::size_t i = 0; i < world_size; ++i) {
        put<void* const*>(ai(i), model_vtable);
        put<std::uint32_t>(ai(i) + index_field, static_cast<std::uint32_t>(i));
        put<std::uint32_t>(ai(i) + country_offset, (3u << 24) | static_cast<std::uint32_t>(100 + i));
        list[i] = ai(i);
    }
    using Dispatch = void (*)(void**, std::int32_t);
    const auto engine = reinterpret_cast<Dispatch>(image + L.dispatcher.rva);

    // Runs the dispatcher over the first n items; checks each ran once on its own object and the list was not written.
    // Returns the items in the order they ran (one thread: the order handed over).
    auto run = [&](int n) {
        for (int i = 0; i < n; ++i) { records[i].calls = 0; records[i].seq = -1; records[i].wrong_object = 0; }
        seq_counter = 0;
        runner_seen = {};
        pfor_seen = {};
        const std::vector<void*> before(list.begin(), list.begin() + n);
        engine(list.data(), n);
        check(std::equal(before.begin(), before.end(), list.begin()), "the engine's list is never written");
        std::vector<int> ran(static_cast<std::size_t>(n), -1);
        for (int i = 0; i < n; ++i) {
            check(records[i].calls == 1, "every item runs exactly once");
            check(records[i].wrong_object == 0, "every item runs on its own object");
            ran[static_cast<std::size_t>(records[i].seq)] = i;
        }
        return ran;
    };
    auto identity = [](const std::vector<int>& ran) {
        for (std::size_t k = 0; k < ran.size(); ++k) if (ran[k] != static_cast<int>(k)) return false;
        return true;
    };

    // ---- the engine alone ---------------------------------------------------------------------------------------------
    std::fill(cost_us, cost_us + world_size, 20);
    set_paths(0, 1, 1, 7);
    run(24);
    check(runner_seen.calls == 1 && runner_seen.list == list.data() && !pfor_seen.calls, "engine: the runner gets the engine's list");
    set_paths(1, 1, 1, 7);
    run(24);
    check(pfor_seen.calls == 1 && pfor_seen.list == list.data() && !runner_seen.calls, "engine: the debug flag takes the parallel-for");
    set_paths(0, 1, 2, 7);
    run(24);
    check(pfor_seen.calls == 1 && pfor_seen.list == list.data(), "engine: another tick rate takes the parallel-for");
    set_paths(0, 0, 1, 7);
    check(identity(run(24)) && !runner_seen.calls && !pfor_seen.calls, "engine: the task threads off run the list in order");

    // ---- behind the hook ----------------------------------------------------------------------------------------------
    smt::configure_ai_item_order(image, L, &day_reader, &allowed_reader, country_offset, GetCurrentThreadId());
    void* target = image + L.dispatcher.rva;
    check(MH_Initialize() == MH_OK, "MinHook");
    check(MH_CreateHook(target, reinterpret_cast<void*>(&smt::ai_dispatch_entry),
                        reinterpret_cast<void**>(&smt::original_ai_dispatch)) == MH_OK && MH_EnableHook(target) == MH_OK,
          "the hook on the engine's dispatcher");

    // Three weeks on one thread. Item i is large on weekday i % 7 (the weekly planners), the second of a weekday larger.
    constexpr int n = 12;
    set_paths(0, 1, 1, 0);
    for (std::int32_t day = 1; day <= 22; ++day) {
        game_day = day;
        for (int i = 0; i < n; ++i) cost_us[i] = i % 7 == day % 7 ? 6000 + 6000 * (i / 7) : 40;
        std::uint64_t predicted[n];
        for (int i = 0; i < n; ++i) predicted[i] = smt::ai_item_order_predicted(ai(static_cast<std::size_t>(i)), day);
        const std::vector<int> ran = run(n);
        check(runner_seen.calls == 1, "the runner runs every day");
        if (smt::ai_item_order_control_day(day)) {
            check(runner_seen.list == list.data() && identity(ran), "a control day: the engine's list, in its order");
            continue;
        }
        check(runner_seen.list != list.data(), "an ordered day: the runner gets a copy");
        std::int32_t expected[n];
        smt::ai_item_order_permutation(predicted, n, expected);
        check(std::equal(ran.begin(), ran.end(), expected), "an ordered day: the order is the stable sort of the predictions");
        if (day < 8) {
            check(identity(ran), "the first week: nothing known, the engine's order");
            continue;
        }
        int large = 0;
        for (int i = 0; i < n; ++i)
            if (i % 7 == day % 7) {
                ++large;
                check(predicted[i] >= 5000, "a large item is predicted from the same weekday of a week before");
            }
        for (int k = 0; k < large; ++k) check(ran[static_cast<std::size_t>(k)] % 7 == day % 7, "the large items of the weekday come first");
        if (large == 2) check(ran[0] / 7 == 1, "the larger of two large items first");
    }

    // Eight threads: every item once, the items timed.
    set_paths(0, 1, 1, 7);
    std::fill(cost_us, cost_us + world_size, 200);
    for (std::int32_t day = 23; day <= 25; ++day) {
        game_day = day;
        run(24);
        check(runner_seen.calls == 1, "eight threads: the runner runs");
    }
    check(smt::ai_item_order_predicted(ai(3), 30) >= 100, "eight threads: the items are timed");

    // ---- left to the engine -------------------------------------------------------------------------------------------
    game_day = 25;
    const std::uint64_t declined_path = activity_now(3), declined_caller = activity_now(4), declined_size = activity_now(5);
    set_paths(1, 1, 1, 7);
    run(24);
    check(pfor_seen.list == list.data() && !runner_seen.calls, "hooked: the debug flag keeps the engine's list");
    set_paths(0, 1, 2, 7);
    run(24);
    check(pfor_seen.list == list.data(), "hooked: another tick rate keeps the engine's list");
    set_paths(0, 0, 1, 7);
    check(identity(run(24)) && !runner_seen.calls, "hooked: the task threads off keep the engine's order");
    check(activity_now(3) == declined_path + 3, "the three other paths counted");
    set_paths(0, 1, 1, 7);
    std::thread other([&] { run(24); });
    other.join();
    check(runner_seen.list == list.data(), "hooked: another thread keeps the engine's list");
    session_allows = false;
    run(24);
    check(runner_seen.list == list.data(), "hooked: a multiplayer session keeps the engine's list");
    session_allows = true;
    check(activity_now(4) == declined_caller + 2, "another thread and the session counted");
    run(1);
    check(runner_seen.list == list.data(), "hooked: one item keeps the engine's list");
    run(static_cast<int>(smt::ai_item_capacity) + 1);
    check(runner_seen.list == list.data(), "hooked: more than the capacity keeps the engine's list");
    game_day = -1;
    run(24);
    check(runner_seen.list == list.data(), "hooked: no game day keeps the engine's list");
    check(activity_now(5) == declined_size + 3, "one item, too many and no day counted");
    game_day = 26;
    run(static_cast<int>(smt::ai_item_capacity));
    check(runner_seen.list != list.data(), "hooked: a list of the capacity is ordered");

    // ---- the window and the report ------------------------------------------------------------------------------------
    const smt::AiItemOrderWindow w = smt::ai_item_order_window();
    check(w.days[0] == 6 && w.days[1] == 20, "the window's days: 6 control days and 20 ordered");
    check(w.dispatch_ms[0] > 0 && w.dispatch_ms[1] > 0 && w.items_ms[1] >= w.longest_ms[1] && w.longest_ms[1] > 0,
          "the window times the dispatch and its items");
    // Most days of both kinds hold a large item of 6 or 12 ms, so the longest item averages well above 3 ms a day.
    check(w.longest_ms[0] >= 3.0 && w.longest_ms[1] >= 3.0, "each dispatch's longest item is its largest");
    check(w.shown == smt::ai_item_window_top && w.top[0].ms >= w.top[1].ms && w.top[1].ms >= w.top[2].ms,
          "the window keeps its longest items, longest first");
    check(w.top[0].country >= 100 && w.top[0].country < 100 + n && w.top[0].ms >= 10.0, "the longest item named by its country");
    smt::ai_item_order_report();
    const char* line = smt::ai_item_order_line();
    check(std::strstr(line, "ai_item_order: from game day 1,") && std::strstr(line, "6 days in the engine's order and 20 costliest first") &&
          std::strstr(line, "country 1"), "the report's line");
    check(smt::ai_item_order_window().days[0] == 0 && smt::ai_item_order_window().days[1] == 0, "the report starts a new window");
    check(activity_now(0) == 20 && activity_now(1) == 6 && activity_now(2) > 400, "the activity: ordered, control and timed");

    MH_DisableHook(target);
    MH_RemoveHook(target);
    MH_Uninitialize();
    std::printf("ai_item_order: %s: the engine's dispatcher on its three paths; 22 days behind the hook in the order of the "
                "predictions, the large items first from the second week; eight threads; eight paths left to the engine; "
                "the window and its line\n", argv[1]);
    return 0;
}
