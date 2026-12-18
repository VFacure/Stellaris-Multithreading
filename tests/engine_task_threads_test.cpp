// The engine's normal task group grown to the hardware threads (feature engine_task_threads). Usage:
//     engine_task_threads_test <build-id> <engine_task_threads.bin>
//
// The fixture (tools/engine_task_threads.py --fixture) holds the engine's job-system spawn routine, the routine that
// publishes its pool, and the routine that resizes a priority group, with every external each one has. They are laid
// out at their own RVAs in a reserved fake image, with the pool global at its own, so the routines that run are the
// engine's own; the hook is installed with MinHook on the engine's spawn bytes, as the DLL installs it, and the test
// starts the job system through the spawn routine's own address, as the game's start-up does.
//
// What the spawn routine calls is a stand-in at its RVA, over a model pool: the machine's core count (the test's), the
// log (which records the count the engine logs), the allocator, the pool constructor (which seeds each group's count),
// the routine that adds workers to a group (which raises that group's count), the string free; the publish routine's
// pool destructor and delete; the resize routine's add (the same stand-in) and shrink. The resize routine reads the
// group's count in the model pool and adds the difference, as in the game.
//
// Cases: a 4-core, 8-thread machine (the reference) grows from the engine's 3 to 7; machines without spare threads and
// one-thread machines keep the engine's count (never shrunk); a two-core, four-thread machine, kept where the engine
// starts at least 3 workers (4.6.0, 4.6.1) and grown where it starts the cores less one (4.6.2); a launch option's
// count; a 32-core machine capped at 31; a table of seventeen machines from 1 to 64 threads; a second start (the old
// pool destroyed by the engine, the new one grown); an injected start; no pool; a count outside the slots; the activity
// line; the wrong group (the diagnostic line).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "engine_task_threads.hpp"
#include "feature_activity.hpp"
#include "smt_api.hpp"
#include "MinHook.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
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
    check(data.size() > 12 && std::memcmp(data.data(), "SMTETT01", 8) == 0, "fixture header");
    const std::uint32_t count = get<std::uint32_t>(data.data() + 8);
    check(count == 3, "three routines in the fixture");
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
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000;
int stubs_placed = 0;
void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    unsigned char* at = commit(rva, 5, PAGE_EXECUTE_READWRITE);
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    at[0] = 0xe9;
    std::memcpy(at + 1, &rel, 4);
}

// ---- the model pool ---------------------------------------------------------------------------------------------------
const smt::EngineTaskThreadsLayout* L = nullptr;
std::uint32_t cores = 4;                 // what the engine's core count query answers
std::int32_t constructor_normal = 2;     // the normal group's workers once the pool is built (the model's choice)
std::int32_t logged = -1;                // the count the spawn routine logged
int allocations = 0, constructions = 0, destructions = 0, deletions = 0, shrinks = 0;
struct AddCall { std::int32_t count, group; };
std::vector<AddCall> adds;
std::int32_t other_groups[3] = {};       // the above-normal and below-normal groups' counts (not in the pool)
alignas(64) unsigned char pools[4][0x1000];
int next_pool = 0;

std::uint32_t stand_core_count() { return cores; }
void stand_log(void*, const char*, std::int32_t count) { logged = count; }
void* stand_alloc(std::size_t size, std::size_t align) {
    check(size <= sizeof pools[0] && align <= 64, "the spawn routine asks for one pool-sized block");
    ++allocations;
    unsigned char* p = pools[next_pool++ % 4];
    std::memset(p, 0, sizeof pools[0]);
    return p;
}
void stand_constructor(unsigned char* pool, void*) {
    ++constructions;
    put<std::int32_t>(pool + L->count_offset, constructor_normal);
    other_groups[0] = other_groups[2] = 1;
}
std::int32_t stand_add(unsigned char* pool, std::int32_t count, std::int32_t group) {
    adds.push_back({count, group});
    check(group >= 0 && group <= 2 && count >= 0, "workers added to a group");
    if (group == 1) {
        const std::int32_t now = get<std::int32_t>(pool + L->count_offset) + count;
        check(now <= static_cast<std::int32_t>(L->capacity), "never past the group's slots");
        put<std::int32_t>(pool + L->count_offset, now);
    } else {
        other_groups[group] += count;
    }
    return count;
}
void stand_free(void*) {}
void stand_destructor(void*) { ++destructions; }
void stand_delete(void*, std::size_t, std::size_t) { ++deletions; }
std::int32_t stand_shrink(void*, std::int32_t) { ++shrinks; return 0; }

void reset(std::uint32_t machine_cores, std::int32_t seeded) {
    cores = machine_cores;
    constructor_normal = seeded;
    logged = -1;
    adds.clear();
    other_groups[0] = other_groups[1] = other_groups[2] = 0;
}

std::uint64_t added_now() {
    for (const smt::ActivityCounter* c = smt::activity_registry.load(); c; c = c->next()) {
        if (std::strcmp(c->name(), "engine_task_threads")) continue;
        std::uint64_t totals[smt::activity_slots] = {};
        c->totals(totals);
        check(c->slot(0).kind == smt::activity_in_place, "the activity counts workers added, read now");
        return totals[0];
    }
    check(false, "the feature registers its activity counter");
    return 0;
}

bool contains(const char* text, const char* part) { return std::strstr(text, part) != nullptr; }
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: engine_task_threads_test <build-id> <engine_task_threads.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    L = &build->engine_task_threads;
    check((build->features2 & smt::bit(smt::Feature2::engine_task_threads)) && L->spawn.size && L->publish.size &&
          L->resize.size && L->pool_global_rva, "the build offers the feature and its layout");
    check(L->normal_group == 1 && L->count_offset + 4 <= sizeof pools[0] && L->capacity == 64, "the layout the model is built on");
    const auto fixture = read_fixture(argv[2]);
    const Block &spawn = fixture[0], &publish = fixture[1], &resize = fixture[2];
    check(spawn.rva == L->spawn.rva && smt::routine_matches(L->spawn, spawn.code.data(), spawn.size), "fixture: the reviewed spawn routine");
    check(publish.rva == L->publish.rva && smt::routine_matches(L->publish, publish.code.data(), publish.size), "fixture: the reviewed publish routine");
    check(resize.rva == L->resize.rva && smt::routine_matches(L->resize, resize.code.data(), resize.size), "fixture: the reviewed resize routine");

    // The spawn routine's calls, in order: the core count, the log, the allocator, the pool constructor, the add (normal
    // group, then below normal), the string free, the publish. The publish's: the old pool's destructor, then delete.
    // The resize's two tail jumps: the add (the spawn's) and the shrink.
    std::vector<std::uint64_t> calls;
    for (const auto& e : spawn.externals) if (e.kind == 0) calls.push_back(e.target);
    check(calls.size() == 8 && calls[4] == calls[5] && calls[7] == L->publish.rva, "the spawn routine's calls");
    std::vector<std::uint64_t> publish_calls, jumps;
    for (const auto& e : publish.externals) {
        if (e.kind == 0) publish_calls.push_back(e.target);
        check(e.kind != 2 || e.target == L->pool_global_rva, "the publish routine reads and writes only the pool global");
    }
    for (const auto& e : resize.externals) {
        check(e.kind == 1, "the resize routine reaches nothing but its two tail jumps");
        jumps.push_back(e.target);
    }
    check(publish_calls.size() == 2 && jumps.size() == 2 && (jumps[0] == calls[4]) != (jumps[1] == calls[4]),
          "the publish's two calls and the resize's add and shrink");
    const std::uint64_t shrink = jumps[0] == calls[4] ? jumps[1] : jumps[0];
    // The engine's own count with no launch option, from its spawn's bytes after `cmp ebx,-1 ; jne`: the core query less
    // one, raised first to 4 on 4.6.0 and 4.6.1 (mov ebx,4 ; cmp eax,ebx ; cmova ebx,eax ; dec ebx), not on 4.6.2
    // (lea ebx,[rax-1]). The spawn then adds that count less 2 (none below 0) to the constructor's 2.
    int floor_of_four = -1;
    for (std::size_t i = 0; i + 10 <= spawn.code.size() && floor_of_four < 0; ++i) {
        const unsigned char* c = spawn.code.data() + i;
        if (c[0] != 0x83 || c[1] != 0xfb || c[2] != 0xff || c[3] != 0x75) continue;
        if (c[5] == 0xbb && c[6] == 4 && c[7] == 0 && c[8] == 0 && c[9] == 0) floor_of_four = 1;
        else if (c[5] == 0x8d && c[6] == 0x58 && c[7] == 0xff) floor_of_four = 0;
    }
    check(floor_of_four >= 0, "the spawn's default count is one of the two reviewed forms");
    const auto engine_default = [&](std::uint32_t query) {
        return static_cast<std::int32_t>((floor_of_four ? std::max<std::uint32_t>(query, 4) : query) - 1);
    };

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, L->pool_global_rva + 2 * page, MEM_RESERVE, PAGE_NOACCESS));
    check(image != nullptr, "reserve the fake image");
    for (const Block* b : {&spawn, &publish, &resize}) std::memcpy(commit(b->rva, b->size, PAGE_EXECUTE_READWRITE), b->code.data(), b->size);
    commit(spare_stubs, spare_end - spare_stubs, PAGE_EXECUTE_READWRITE);
    commit(L->pool_global_rva, 8, PAGE_READWRITE);
    place_stub(calls[0], reinterpret_cast<const void*>(&stand_core_count));
    place_stub(calls[1], reinterpret_cast<const void*>(&stand_log));
    place_stub(calls[2], reinterpret_cast<const void*>(&stand_alloc));
    place_stub(calls[3], reinterpret_cast<const void*>(&stand_constructor));
    place_stub(calls[4], reinterpret_cast<const void*>(&stand_add));
    place_stub(calls[6], reinterpret_cast<const void*>(&stand_free));
    place_stub(publish_calls[0], reinterpret_cast<const void*>(&stand_destructor));
    place_stub(publish_calls[1], reinterpret_cast<const void*>(&stand_delete));
    place_stub(shrink, reinterpret_cast<const void*>(&stand_shrink));
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    auto& pool_global = *reinterpret_cast<unsigned char**>(image + L->pool_global_rva);
    const auto start_job_system = reinterpret_cast<bool (*)(std::int32_t)>(image + L->spawn.rva);
    const auto normal = [&]() { return get<std::int32_t>(pool_global + L->count_offset); };

    // ---- the target --------------------------------------------------------------------------------------------------
    check(smt::engine_task_threads_target(8, 64) == 7 && smt::engine_task_threads_target(4, 64) == 3, "target: threads less one");
    check(smt::engine_task_threads_target(64, 64) == 31 && smt::engine_task_threads_target(33, 64) == 31, "target: at most 31");
    check(smt::engine_task_threads_target(16, 8) == 7 && smt::engine_task_threads_target(5, 2) == 1, "target: below the slots");
    check(smt::engine_task_threads_target(2, 64) == 1 && smt::engine_task_threads_target(1, 64) == 0 &&
          smt::engine_task_threads_target(0, 64) == 0 && smt::engine_task_threads_target(8, 1) == 0, "target: tiny machines");

    // ---- the engine alone ---------------------------------------------------------------------------------------------
    // Without the hook, the engine's own spawn on the reference machine: 3 workers logged, one more each to the normal
    // and below-normal groups, the pool published, the normal group at the constructor's 2 plus 1.
    reset(4, 2);
    check(start_job_system(-1), "the engine's spawn returns true");
    check(logged == 3 && adds.size() == 2 && adds[0].count == 1 && adds[0].group == 1 && adds[1].count == 1 &&
          adds[1].group == 0, "the engine alone: 3 workers logged, one added to the normal and below-normal groups");
    check(pool_global == pools[0] && normal() == 3 && allocations == 1 && constructions == 1,
          "the engine alone allocates, builds and publishes one pool with 3 normal workers");

    // ---- behind the hook ----------------------------------------------------------------------------------------------
    check(MH_Initialize() == MH_OK, "MinHook");
    smt::configure_engine_task_threads(image, *L, 8);
    check(smt::note_engine_task_threads_running(), "a running pool is noted (an injected start)");
    check(contains(smt::engine_task_threads_line(), "already runs") && contains(smt::engine_task_threads_line(), "keeps its 3"),
          "the injected start's line");
    check(MH_CreateHook(image + L->spawn.rva, reinterpret_cast<void*>(&smt::engine_spawn_entry),
                        reinterpret_cast<void**>(&smt::original_engine_spawn)) == MH_OK &&
          MH_EnableHook(image + L->spawn.rva) == MH_OK, "the hook on the engine's spawn bytes");

    // The reference machine, a second start: the engine destroys its old pool and publishes the new one; the hook grows
    // the new one's normal group from 3 to 7 through the engine's resize, which adds the 4.
    reset(4, 2);
    check(start_job_system(-1), "the spawn returns true behind the hook");
    check(destructions == 1 && deletions == 1 && pool_global == pools[1], "the engine replaced its old pool");
    check(logged == 3 && adds.size() == 3 && adds[2].count == 4 && adds[2].group == 1, "the resize added 4 to the normal group");
    check(normal() == 7 && other_groups[0] == 2, "7 normal workers; the below-normal group keeps the engine's 2");
    auto r = smt::engine_task_threads_last();
    check(r.pool && r.before == 3 && r.target == 7 && r.after == 7 && r.resized, "the result: from 3 to 7");
    check(contains(smt::engine_task_threads_line(), "grew from 3 to 7 workers (8 hardware threads)") &&
          contains(smt::engine_task_threads_line(), "up to 8 tasks") && !contains(smt::engine_task_threads_line(), "short"),
          "the line names both counts and the tasks");
    check(added_now() == 4, "the activity reads 4 workers added");

    // A machine without spare threads (8 cores, 8 threads): the engine already starts 7; nothing to add.
    smt::configure_engine_task_threads(image, *L, 8);
    reset(8, 2);
    check(start_job_system(-1) && logged == 7 && adds.size() == 2 && normal() == 7, "8 cores: the engine's 7 kept");
    r = smt::engine_task_threads_last();
    check(!r.resized && r.before == 7 && r.after == 7 && contains(smt::engine_task_threads_line(), "keeps its 7 workers"),
          "8 cores: no resize, and the line says so");
    check(added_now() == 0, "the activity reads no worker added (NO WORK)");

    // A two-core, four-thread machine. 4.6.0 and 4.6.1 start at least 3, the threads less one: kept, never shrunk. 4.6.2
    // starts 1 (the group keeps the constructor's 2), and the hook grows the group to 3.
    smt::configure_engine_task_threads(image, *L, 4);
    reset(2, 2);
    if (floor_of_four)
        check(start_job_system(-1) && logged == 3 && normal() == 3 && !smt::engine_task_threads_last().resized && shrinks == 0,
              "2 cores, 4 threads: the engine's 3 kept, nothing shrunk");
    else
        check(start_job_system(-1) && logged == 1 && normal() == 3 && smt::engine_task_threads_last().before == 2 &&
              smt::engine_task_threads_last().resized && shrinks == 0, "2 cores, 4 threads: the engine's 2 grown to 3, nothing shrunk");
    smt::configure_engine_task_threads(image, *L, 1);
    reset(4, 2);
    check(start_job_system(-1) && normal() == 3 && !smt::engine_task_threads_last().resized && shrinks == 0,
          "one thread: the engine's count kept");

    // A launch option threads=6 on the reference machine: the engine clamps it to its 4 cores; the hook grows to 7.
    smt::configure_engine_task_threads(image, *L, 8);
    reset(4, 2);
    check(start_job_system(6) && logged == 4 && adds.size() == 3 && adds[0].count == 2 && adds[0].group == 1,
          "threads=6: the engine clamps it to its 4 cores");
    r = smt::engine_task_threads_last();
    check(r.before == 4 && r.after == 7 && adds.back().count == 3, "threads=6: grown from 4 to 7");

    // A 32-core, 64-thread machine: the engine starts 31; the cap is 31; nothing to add. With 64 threads on 4 cores the
    // group grows to the cap.
    smt::configure_engine_task_threads(image, *L, 64);
    reset(32, 2);
    check(start_job_system(-1) && logged == 31 && normal() == 31 && !smt::engine_task_threads_last().resized, "32 cores: 31 kept");
    reset(4, 2);
    check(start_job_system(-1) && normal() == 31 && smt::engine_task_threads_last().before == 3, "64 threads: grown to the cap of 31");

    // Machines small and large. The stand-in answers the engine's core query as the engine computes it (4.6.1
    // 0x1d017e0: the larger of the physical cores and half the hardware threads). The engine's spawn starts that count
    // less one (raised first to 4 on 4.6.0 and 4.6.1, so never fewer than 3 workers there), and the group holds at least
    // the constructor's 2; the hook grows the group to the threads less one, at most 31, and never shrinks it. Where the
    // engine has the floor, every machine of four hardware threads or fewer keeps the engine's own count: it already
    // runs at least as many workers as there are spare threads.
    struct Machine { std::uint32_t cores, threads; };
    const Machine machines[] = {{1, 1}, {1, 2}, {2, 2}, {2, 4}, {3, 3}, {4, 4}, {3, 6}, {6, 6}, {4, 8}, {6, 12},
                                {8, 8}, {8, 16}, {12, 24}, {16, 16}, {16, 32}, {24, 32}, {32, 64}};
    int grown = 0, kept = 0;
    for (const Machine& m : machines) {
        smt::configure_engine_task_threads(image, *L, m.threads);
        const std::uint32_t query = std::max(m.cores, m.threads / 2);
        reset(query, 2);
        const std::int32_t engine = engine_default(query), before = std::max(engine, 2);
        const std::int32_t target = smt::engine_task_threads_target(m.threads, L->capacity);
        char what[160];
        std::snprintf(what, sizeof what, "%u cores, %u threads: the engine's %d, the target %d", m.cores, m.threads, engine, target);
        check(start_job_system(-1) && logged == engine && normal() == std::max(before, target) && shrinks == 0, what);
        const auto got = smt::engine_task_threads_last();
        check(got.before == before && got.resized == (target > before), what);
        if (floor_of_four && m.threads <= 4)
            check(!got.resized && normal() == engine && contains(smt::engine_task_threads_line(), "nothing to add"), what);
        (got.resized ? grown : kept) += 1;
    }
    check(floor_of_four ? grown == 7 && kept == 10 : grown == 8 && kept == 9,
          "the table: seven machines grown and ten kept with the engine's floor, eight and nine without");

    // No pool published, and a count outside the slots: nothing is called.
    pool_global = nullptr;
    adds.clear();
    r = smt::grow_engine_task_threads();
    check(!r.pool && !r.resized && adds.empty() && contains(smt::engine_task_threads_line(), "published no task pool"), "no pool");
    check(!smt::note_engine_task_threads_running(), "no pool: nothing to note");
    unsigned char odd[0x1000] = {};
    pool_global = odd;
    put<std::int32_t>(odd + L->count_offset, static_cast<std::int32_t>(L->capacity));
    r = smt::grow_engine_task_threads();
    check(r.pool && !r.resized && adds.empty() && contains(smt::engine_task_threads_line(), "outside"), "a count outside the slots");
    put<std::int32_t>(odd + L->count_offset, -1);
    r = smt::grow_engine_task_threads();
    check(!r.resized && adds.empty(), "a negative count");

    // The wrong group (a layout that names the below-normal group): the normal count does not move, and the line says
    // the resize stopped short.
    smt::EngineTaskThreadsLayout wrong = *L;
    wrong.normal_group = 0;
    smt::configure_engine_task_threads(image, wrong, 8);
    reset(4, 2);
    check(start_job_system(-1), "the spawn behind a wrong layout");
    r = smt::engine_task_threads_last();
    check(r.resized && r.before == 3 && r.after == 3 && contains(smt::engine_task_threads_line(), "stopped short"),
          "the wrong group: the line says the resize stopped short");

    check(MH_DisableHook(image + L->spawn.rva) == MH_OK && MH_Uninitialize() == MH_OK, "unhook");
    std::printf("engine task threads: the engine's spawn, publish and resize over a model pool; 3 grown to 7 on 4 cores "
                "and 8 threads, kept where nothing is spare, capped at 31, 17 machines from 1 to 64 threads (%d grown, %d "
                "kept; %s), a launch option, a second start, an injected start, no pool, a count outside the slots, the "
                "wrong group; passed\n", grown, kept,
                floor_of_four ? "the engine starts at least 3, every one of 4 threads or fewer kept"
                              : "the engine starts the cores less one, small machines grown too");
    return 0;
}
