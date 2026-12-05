// Finer claims in the engine's parallel passes, and the main thread's wait timed per pass (feature pass_grain). Usage:
//     pass_grain_test <build-id> <pass_grain.bin>
//
// The fixture (tools/pass_grain.py --fixture) holds the engine's range split and its task wait. They run at their own
// RVAs in a reserved fake image: the split reads the pool global (a model pool with the three groups' counts), and the
// wait's one call, SwitchToThread, reaches a stand-in that finishes the task after a few calls. Both hooks are
// installed with MinHook on the engine's own bytes, as the DLL installs them, and every call reaches the split or the
// wait through a stub whose call instruction lies at a real call site's RVA, so the hooks see that site as the caller.
//
// Cases:
// - The engine alone: the split's descriptor for every mode, group and pool, against the decoded rule (the threads
//   are the group's count plus one; the grain is the items per thread, a third, a seventh, 1 or -1).
// - Behind the hook, from every proven site: the descriptor is the engine's except the grain, which is the policy's
//   (pass_grain_finer), never above the engine's and never below 1, for modes 0 to 2; modes 3 and 4, a site not
//   proven, a direct call and a control day keep the engine's grain; a day before the game (-1) gets the finer one.
// - The claim loop (the engine's: one shared counter, `grain` items per claim, as 0x91e570 and 0xc953c0 run it) over
//   real threads, for the engine's descriptor and for the hook's: the same tasks (the smaller of the claims and the
//   threads), every item run exactly once, every item's result the same.
// - The wait behind its hook: a task a worker still holds is waited for and the time booked to its pass and to the
//   kind of day; a finished task returns at once; a worker's wait and a wait before the game are not booked; two
//   passes are booked apart; the window's days and the report's line; the activity counts.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "feature_activity.hpp"
#include "pass_grain.hpp"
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

std::vector<Block> read_fixture(const char* path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTPGR01", 8) == 0, "fixture header");
    const std::uint32_t count = get<std::uint32_t>(data.data() + 8);
    check(count == 2, "two routines in the fixture");
    std::vector<Block> out;
    std::size_t at = 12;
    for (std::uint32_t i = 0; i < count; ++i) {
        Block b;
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
        out.push_back(std::move(b));
    }
    check(at == data.size(), "nothing after the last routine");
    return out;
}

unsigned char* image = nullptr;
unsigned char* commit(std::uint64_t rva, std::size_t bytes, DWORD protect) {
    const std::uint64_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
    for (std::uint64_t p = low; p < high; p += page) {
        MEMORY_BASIC_INFORMATION info{};
        VirtualQuery(image + p, &info, sizeof info);
        if (info.State != MEM_COMMIT) check(VirtualAlloc(image + p, page, MEM_COMMIT, protect) == image + p, "commit fake pages");
        else { DWORD old = 0; check(VirtualProtect(image + p, page, protect, &old) != 0, "protect fake pages"); }
    }
    return image + rva;
}

// Stand-ins: `mov rax, imm64; jmp rax` in a spare area, reached by a rel32 jump written at the engine routine's RVA.
constexpr std::uint64_t spare_stubs = 0x1000, spare_slots = 0x2000, spare_end = 0x3000;
int stubs_placed = 0, slots_used = 0;
void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_slots, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    unsigned char* at = commit(rva, 5, PAGE_EXECUTE_READWRITE);
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    at[0] = 0xe9;
    std::memcpy(at + 1, &rel, 4);
}

// A caller whose call instruction lies at `site` (an RVA): `pop r11; mov [rip+slot], r11` just before it, `call target`
// at it, `jmp [rip+slot]` right after. Entered with the target's own arguments, it calls the target with exactly the
// stack the caller had, so the target (and a hook on it) sees `site + 5` as its return address. One caller at a time.
unsigned char* place_caller(std::uint64_t site, std::uint64_t target) {
    check(site >= 9 && target, "a caller's site");
    const std::uint64_t slot = spare_slots + 8 * static_cast<std::uint64_t>(slots_used++);
    check(slot + 8 <= spare_end, "room for the callers' slots");
    unsigned char* c = commit(site - 9, 20, PAGE_EXECUTE_READWRITE);
    const auto rel = [](std::uint64_t from_end, std::uint64_t to) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from_end));
    };
    c[0] = 0x41; c[1] = 0x5b;                                        // pop r11
    c[2] = 0x4c; c[3] = 0x89; c[4] = 0x1d;                           // mov [rip + disp], r11
    put<std::int32_t>(c + 5, rel(site, slot));
    c[9] = 0xe8;                                                     // call target (at `site`)
    put<std::int32_t>(c + 10, rel(site + 5, target));
    c[14] = 0xff; c[15] = 0x25;                                      // jmp [rip + disp]
    put<std::int32_t>(c + 16, rel(site + 11, slot));
    return c;
}

// ---- the model pool and the engine's split --------------------------------------------------------------------------
constexpr std::uint32_t above = 0x3c8, normal = 0x6c8, below = 0x9c8;
alignas(64) unsigned char pool[0x1000];
struct PoolRef { void* pool; std::int32_t group; std::int32_t pad; };
using Split = void* (*)(void*, std::int32_t, std::int32_t, std::int32_t, void*, const PoolRef*);
using Wait = void (*)(void*);

struct Descriptor { void* pool; std::int32_t group, begin, end, threads, grain, mode; };
Descriptor read(const unsigned char* d) {
    return {get<void*>(d), get<std::int32_t>(d + 8), get<std::int32_t>(d + smt::split_shape::begin),
            get<std::int32_t>(d + smt::split_shape::end), get<std::int32_t>(d + smt::split_shape::threads),
            get<std::int32_t>(d + smt::split_shape::grain), get<std::int32_t>(d + smt::split_shape::mode)};
}
// The decoded rule the split's instructions implement (research/Offload Framework.md, The passes' tails, decoded).
Descriptor model(void* global, std::int32_t begin, std::int32_t end, std::int32_t mode, const PoolRef& ref) {
    Descriptor d{};
    d.pool = ref.pool ? ref.pool : global;
    d.group = ref.group; d.begin = begin; d.end = end; d.mode = mode;
    const std::uint32_t at = ref.group == 2 ? above : ref.group == 0 ? below : normal;
    d.threads = d.pool ? get<std::int32_t>(static_cast<unsigned char*>(d.pool) + at) + 1 : 1;
    const std::int32_t per = (end - begin) / d.threads;
    d.grain = mode == 0 ? std::max(per, 1) : mode == 1 ? std::max(per / 3, 1) : mode == 2 ? std::max(per / 7, 1)
            : mode == 4 ? -1 : 1;
    return d;
}
bool same(const Descriptor& a, const Descriptor& b) {
    return a.pool == b.pool && a.group == b.group && a.begin == b.begin && a.end == b.end && a.threads == b.threads &&
           a.grain == b.grain && a.mode == b.mode;
}
bool same_but_grain(const Descriptor& a, const Descriptor& b) {
    Descriptor c = b;
    c.grain = a.grain;
    return same(a, c);
}

// ---- the engine's claim loop over real threads ----------------------------------------------------------------------
// The tasks a runner makes (the smaller of the claims and the threads), each running the body's loop: claim `grain`
// items from the shared counter with an atomic add until it passes the end. Returns the tasks; fills `runs` (how many
// times each item ran) and `out` (each item's result).
int run_pass(const Descriptor& d, std::vector<int>& runs, std::vector<std::uint64_t>& out) {
    check(d.grain >= 1, "a grain of at least 1 before the claim loop");
    const std::int32_t n = d.end - d.begin;
    runs.assign(static_cast<std::size_t>(n), 0);
    out.assign(static_cast<std::size_t>(n), 0);
    const int claims = (n + d.grain - 1) / d.grain;
    const int tasks = std::min(claims, d.threads);
    std::atomic<std::int32_t> counter{d.begin};
    std::vector<std::atomic<int>> seen(static_cast<std::size_t>(n));
    auto body = [&]() {
        for (std::int32_t i = counter.fetch_add(d.grain); i < d.end; i = counter.fetch_add(d.grain)) {
            const std::int32_t stop = std::min(i + d.grain, d.end);
            for (std::int32_t k = i; k < stop; ++k) {
                seen[static_cast<std::size_t>(k - d.begin)].fetch_add(1);
                out[static_cast<std::size_t>(k - d.begin)] = static_cast<std::uint64_t>(k) * 2654435761u ^ 0x9e3779b9u;
            }
        }
    };
    std::vector<std::thread> workers;
    for (int t = 1; t < tasks; ++t) workers.emplace_back(body);
    if (tasks > 0) body();
    for (auto& w : workers) w.join();
    for (std::size_t i = 0; i < runs.size(); ++i) runs[i] = seen[i].load();
    return tasks;
}

// ---- the wait's stand-in: SwitchToThread finishes the task after `switches_to_finish` calls ---------------------------
struct Task { unsigned char bytes[0x60]; };
struct Handle { void* a; void* b; Task* task; std::uint64_t flags; };
std::atomic<int> switches{0};
int switches_to_finish = 3;
Task* waited = nullptr;
BOOL stand_switch() {
    if (++switches >= switches_to_finish && waited) waited->bytes[0x4c] = 2;
    return TRUE;
}

std::int32_t game_day = -1;
std::int32_t day_reader() noexcept { return game_day; }

std::uint64_t activity_now(std::size_t slot) {
    for (const smt::ActivityCounter* c = smt::activity_registry.load(); c; c = c->next()) {
        if (std::strcmp(c->name(), "pass_grain")) continue;
        std::uint64_t totals[smt::activity_slots] = {};
        c->totals(totals);
        return totals[slot];
    }
    check(false, "the feature registers its activity counter");
    return 0;
}
bool contains(const char* text, const char* part) { return std::strstr(text, part) != nullptr; }
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: pass_grain_test <build-id> <pass_grain.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const smt::PassGrainLayout& L = build->pass_grain;
    check((build->features2 & smt::bit(smt::Feature2::pass_grain)) && L.split.size && L.wait.size && L.sites &&
          L.site_count >= 30, "the build offers the feature, its routines and its proven sites");
    const auto fixture = read_fixture(argv[2]);
    const Block &split = fixture[0], &wait = fixture[1];
    check(split.rva == L.split.rva && smt::routine_matches(L.split, split.code.data(), split.size), "fixture: the reviewed split");
    check(wait.rva == L.wait.rva && smt::routine_matches(L.wait, wait.code.data(), wait.size), "fixture: the reviewed wait");
    check(split.externals.size() == 1 && split.externals[0].kind == 2, "the split reads one global, the pool");
    check(wait.externals.size() == 1 && wait.externals[0].kind == 0, "the wait calls one routine, SwitchToThread's thunk");
    const std::uint64_t pool_global = split.externals[0].target, thunk = wait.externals[0].target;

    std::uint64_t top = std::max({pool_global + 8, split.rva + split.size, wait.rva + wait.size, thunk + 16});
    for (std::size_t i = 0; i < L.site_count; ++i) top = std::max<std::uint64_t>(top, L.sites[i] + 16);
    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, top + 2 * page, MEM_RESERVE, PAGE_NOACCESS));
    check(image != nullptr, "reserve the fake image");
    for (const Block* b : {&split, &wait}) std::memcpy(commit(b->rva, b->size, PAGE_EXECUTE_READWRITE), b->code.data(), b->size);
    commit(spare_stubs, spare_end - spare_stubs, PAGE_EXECUTE_READWRITE);
    commit(pool_global, 8, PAGE_READWRITE);
    place_stub(thunk, reinterpret_cast<const void*>(&stand_switch));
    auto& global = *reinterpret_cast<unsigned char**>(image + pool_global);
    global = pool;
    put<std::int32_t>(pool + above, 2);
    put<std::int32_t>(pool + normal, 7);
    put<std::int32_t>(pool + below, 4);
    const auto engine_split = reinterpret_cast<Split>(image + L.split.rva);
    alignas(16) unsigned char d[smt::split_shape::size + 16];
    alignas(64) unsigned char other_pool[0x1000] = {};
    put<std::int32_t>(other_pool + normal, 15);
    // The proven sites, and a site that is not one (a call site of the split nobody proved: the first RVA past a proven
    // site that is not in the list).
    std::vector<std::uint32_t> proven(L.sites, L.sites + L.site_count);
    std::sort(proven.begin(), proven.end());
    std::uint32_t unproven = proven[0] + 0x40;
    while (std::binary_search(proven.begin(), proven.end(), unproven)) unproven += 0x40;

    // ---- the engine alone ----------------------------------------------------------------------------------------------
    const PoolRef normal_ref{nullptr, 1, 0}, above_ref{nullptr, 2, 0}, below_ref{nullptr, 0, 0}, own_ref{other_pool, 1, 0};
    const std::int32_t ranges[][2] = {{0, 0}, {0, 1}, {0, 7}, {0, 8}, {0, 23}, {0, 24}, {0, 100}, {5, 1000},
                                      {0, 30000}, {100, 31000}, {0, 1 << 20}};
    for (const PoolRef* ref : {&normal_ref, &above_ref, &below_ref, &own_ref})
        for (const auto& r : ranges)
            for (std::int32_t mode = 0; mode <= 5; ++mode) {
                std::memset(d, 0xcc, sizeof d);
                check(engine_split(d, r[0], r[1], mode, nullptr, ref) == d, "the split returns its descriptor");
                check(same(read(d), model(pool, r[0], r[1], mode, *ref)), "the engine alone: the descriptor follows the decoded rule");
            }
    global = nullptr;
    engine_split(d, 0, 100, 1, nullptr, &normal_ref);
    check(read(d).threads == 1 && read(d).grain == 33, "no pool: one thread, the items per thread a third");
    global = pool;

    // ---- behind the hook ---------------------------------------------------------------------------------------------
    check(MH_Initialize() == MH_OK, "MinHook");
    smt::configure_pass_grain(image, L, &day_reader, GetCurrentThreadId());
    check(MH_CreateHook(image + L.split.rva, reinterpret_cast<void*>(&smt::engine_split_entry),
                        reinterpret_cast<void**>(&smt::original_engine_split)) == MH_OK &&
          MH_EnableHook(image + L.split.rva) == MH_OK, "the hook on the engine's split bytes");
    check(MH_CreateHook(image + L.wait.rva, reinterpret_cast<void*>(&smt::engine_task_wait_entry),
                        reinterpret_cast<void**>(&smt::original_engine_task_wait)) == MH_OK &&
          MH_EnableHook(image + L.wait.rva) == MH_OK, "the hook on the engine's wait bytes");

    // The policy alone.
    check(smt::pass_grain_finer(0, 30000, 8, 1250, 1, 16) == 234 && smt::pass_grain_finer(0, 30000, 4, 2500, 1, 16) == 468,
          "policy: the strike craft pass's 30,000 craft in 16 claims a task");
    check(smt::pass_grain_finer(0, 100, 8, 4, 1, 16) == 1 && smt::pass_grain_finer(0, 100, 8, 12, 0, 16) == 1,
          "policy: at least 1");
    check(smt::pass_grain_finer(0, 30000, 8, 1, 3, 16) == 1 && smt::pass_grain_finer(0, 30000, 8, -1, 4, 16) == -1 &&
          smt::pass_grain_finer(0, 30000, 8, 1, 5, 16) == 1, "policy: modes 3, 4 and others keep the engine's grain");
    check(smt::pass_grain_finer(0, 30000, 1, 30000, 0, 16) == 30000 && smt::pass_grain_finer(9, 9, 8, 1, 1, 16) == 1,
          "policy: one thread, or no items, keeps the engine's grain");
    check(smt::pass_grain_control_day(0, 4) && smt::pass_grain_control_day(852480, 4) && !smt::pass_grain_control_day(852481, 4) &&
          !smt::pass_grain_control_day(-1, 4) && !smt::pass_grain_control_day(8, 0), "control days: one in four, known days only");

    // Every proven site, each mode, each range: the descriptor is the engine's but for the grain.
    int finer_seen = 0;
    game_day = 852481;  // not a control day
    for (std::uint32_t site : proven) {
        const auto caller = reinterpret_cast<Split>(place_caller(site, L.split.rva));
        for (const auto& r : ranges)
            for (std::int32_t mode = 0; mode <= 4; ++mode) {
                std::memset(d, 0xcc, sizeof d);
                check(caller(d, r[0], r[1], mode, nullptr, &normal_ref) == d, "behind the hook the split returns its descriptor");
                const Descriptor engine = model(pool, r[0], r[1], mode, normal_ref), got = read(d);
                check(same_but_grain(engine, got), "behind the hook: everything but the grain is the engine's");
                check(got.grain == smt::pass_grain_finer(r[0], r[1], engine.threads, engine.grain, mode, smt::pass_grain_chunks),
                      "behind the hook: the policy's grain");
                if (mode <= 2 && r[1] > r[0]) check(got.grain >= 1 && got.grain <= engine.grain, "a finer grain is 1 to the engine's");
                else check(got.grain == engine.grain, "modes 3 and 4, and empty ranges, keep the engine's grain");
                finer_seen += got.grain < engine.grain;
            }
        // Restore the bytes the caller used (the next site may be close).
    }
    check(finer_seen > 0, "some splits were made finer");
    {
        // The strike craft pass on the reference machine: 30,000 craft, 8 threads, mode 1.
        const auto caller = reinterpret_cast<Split>(place_caller(proven[0], L.split.rva));
        caller(d, 0, 30000, 1, nullptr, &normal_ref);
        check(read(d).threads == 8 && read(d).grain == 234, "30,000 items over 8 threads: claims of 234 instead of 1,250");
        // Not proven: the engine's grain.
        const auto stranger = reinterpret_cast<Split>(place_caller(unproven, L.split.rva));
        stranger(d, 0, 30000, 1, nullptr, &normal_ref);
        check(read(d).grain == 1250, "a site not proven keeps the engine's grain");
        // A direct call (the return address is the test's own).
        engine_split(d, 0, 30000, 1, nullptr, &normal_ref);
        check(read(d).grain == 1250, "a call from outside the image keeps the engine's grain");
        // A control day keeps the engine's grain; a day before the game gets the finer one.
        game_day = 852480;
        caller(d, 0, 30000, 1, nullptr, &normal_ref);
        check(read(d).grain == 1250, "a control day keeps the engine's grain");
        game_day = -1;
        caller(d, 0, 30000, 1, nullptr, &normal_ref);
        check(read(d).grain == 234, "before the game the grain is finer");
        // Another pool with 16 threads.
        game_day = 852481;
        caller(d, 0, 30000, 1, nullptr, &own_ref);
        check(read(d).threads == 16 && read(d).grain == 117, "16 threads: claims of 117");
    }

    // ---- the claim loop over real threads: the same tasks, every item once, the same results -----------------------
    {
        const auto caller = reinterpret_cast<Split>(place_caller(proven[1], L.split.rva));
        std::vector<int> runs_engine, runs_finer;
        std::vector<std::uint64_t> out_engine, out_finer;
        const std::int32_t sizes[] = {1, 7, 8, 9, 23, 24, 25, 100, 255, 1000, 4097, 30000};
        for (const PoolRef* ref : {&normal_ref, &above_ref, &own_ref})
            for (std::int32_t n : sizes)
                for (std::int32_t mode = 0; mode <= 3; ++mode) {
                    game_day = 852480;  // control: the engine's descriptor through the same site
                    caller(d, 3, 3 + n, mode, nullptr, ref);
                    const Descriptor engine = read(d);
                    game_day = 852481;
                    caller(d, 3, 3 + n, mode, nullptr, ref);
                    const Descriptor finer = read(d);
                    const int tasks_engine = run_pass(engine, runs_engine, out_engine);
                    const int tasks_finer = run_pass(finer, runs_finer, out_finer);
                    check(tasks_engine == tasks_finer, "the claim loop: the same number of tasks");
                    check(std::all_of(runs_engine.begin(), runs_engine.end(), [](int r) { return r == 1; }),
                          "the claim loop: the engine's grain runs every item once");
                    check(std::all_of(runs_finer.begin(), runs_finer.end(), [](int r) { return r == 1; }),
                          "the claim loop: the finer grain runs every item once");
                    check(out_engine == out_finer, "the claim loop: every item's result the same");
                }
    }

    // ---- the wait behind its hook --------------------------------------------------------------------------------------
    smt::reset_pass_grain_for_tests();
    Task task{};
    Handle handle{nullptr, nullptr, &task, 0};
    const std::uint32_t strike_wait = 0x91d94e, flush_wait = 0x1d084e7;  // two passes' wait call sites (4.6.1 RVAs)
    const auto wait_strike = reinterpret_cast<Wait>(place_caller(strike_wait, L.wait.rva));
    const auto wait_flush = reinterpret_cast<Wait>(place_caller(flush_wait, L.wait.rva));
    const auto split_at = reinterpret_cast<Split>(place_caller(proven[2], L.split.rva));
    auto held = [&](Wait w, int switches_needed) {
        task.bytes[0x4c] = 1;
        waited = &task;
        switches = 0;
        switches_to_finish = switches_needed;
        w(&handle);
        check(task.bytes[0x4c] == 2, "the wait returns once the task is done");
        return switches.load();
    };
    // Day 852481 (finer): the main thread splits, then waits for two held tasks of the strike craft pass and one of the
    // flush, and once for a finished task.
    game_day = 852481;
    split_at(d, 0, 1000, 1, nullptr, &normal_ref);
    check(held(wait_strike, 3) >= 3 && held(wait_strike, 2) >= 2 && held(wait_flush, 1) >= 1, "held tasks are waited for");
    task.bytes[0x4c] = 2;
    switches = 0;
    wait_strike(&handle);
    check(switches == 0, "a finished task returns at once");
    // Day 852484 (control): one held task of the strike craft pass.
    game_day = 852484;
    split_at(d, 0, 1000, 1, nullptr, &normal_ref);
    held(wait_strike, 4);
    // A worker's wait and a wait before the game are not booked.
    std::thread worker([&]() {
        const auto w = reinterpret_cast<Wait>(place_caller(0x91d9a0, L.wait.rva));
        task.bytes[0x4c] = 1;
        waited = &task;
        switches = 0;
        switches_to_finish = 1;
        w(&handle);
    });
    worker.join();
    check(task.bytes[0x4c] == 2, "the worker's wait returns once the task is done");
    game_day = -1;
    held(wait_flush, 1);
    const smt::PassGrainWindow w = smt::pass_grain_window();
    check(w.engine_days == 1 && w.finer_days == 1, "the window: one day of each kind");
    check(w.passes == 2 && w.shown == 2, "two passes booked apart");
    const smt::PassGrainPass* strike = w.top[0].routine == strike_wait ? &w.top[0] : &w.top[1];
    const smt::PassGrainPass* flush = w.top[0].routine == flush_wait ? &w.top[0] : &w.top[1];
    check(strike->routine == strike_wait && flush->routine == flush_wait, "each pass named by its wait's call site (no unwind entry)");
    check(strike->finer_waits == 2 && strike->engine_waits == 1 && flush->finer_waits == 1 && flush->engine_waits == 0,
          "each wait booked to its pass and kind of day; a finished task's, the worker's and the pre-game waits are not");
    check(strike->finer_ms > 0 && strike->engine_ms > 0 && flush->finer_ms > 0 && flush->engine_ms == 0, "the waits' times");
    check(w.engine_ms >= strike->engine_ms && w.finer_ms >= strike->finer_ms + flush->finer_ms - 1e-9, "the totals");
    smt::pass_grain_report();
    const char* line = smt::pass_grain_line();
    check(contains(line, "pass_grain: from game day 852481, 1 days with the engine's chunks and 1 with finer ones") &&
          contains(line, "by pass (engine, finer):") && contains(line, "0x91d94e") && contains(line, "0x1d084e7"),
          "the report's line");
    const smt::PassGrainWindow next = smt::pass_grain_window();
    check(next.engine_days == 0 && next.finer_days == 0 && next.passes == 0, "the report starts the next window");

    // ---- the activity summary ----------------------------------------------------------------------------------------------
    check(activity_now(0) > 0 && activity_now(1) > 0 && activity_now(2) >= 2 && activity_now(3) > 0 && activity_now(4) > 0,
          "the activity counts splits made finer, left on control days, not proven, not chunked and already as fine");
    std::printf("pass_grain_test: %zu proven sites, %d splits made finer, waits booked per pass and kind of day\n",
                proven.size(), finer_seen);
    return 0;
}
