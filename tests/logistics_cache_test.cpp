// Feature logistics_class_cache (bit 2^43): task 114's logistics class routine, extracted from the installed executable
// and run here for real at its own RVA in a fake image, with the kernel and the pass's driver beside it. The routine's
// callees (the docked test, the modifier value, three relation calls) are stubs at their RVAs; the location and owner
// virtuals are stubs on fake objects; the registries and define globals are the fake image's.
// The kernel's call to the routine is kept and given a frame, so a call through it returns to the reviewed site, as in
// the game; a second call is written at the routine's other caller (the pass's serial path). The driver is replaced by
// a stand-in that runs the pass on persistent worker threads, so each thread's cache lives across runs as it does in
// the game. The production hooks are installed with MinHook.
// Every answer is compared with the engine routine's own answer for the same world, unhooked, run after run, while the
// world changes between runs.
// Usage: logistics_cache_test.exe <build-id> <logistics_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "logistics_cache.hpp"
#include "smt_api.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <set>
#include <thread>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    // _Exit: a failure may come from a worker, or while the pool still runs; nothing is torn down.
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }

struct Code { std::uint64_t rva; std::vector<unsigned char> bytes; std::vector<std::uint64_t> calls, globals; };

// The routine's four results (rip externals of the routine; checked against the fixture in main) and its callees.
const std::uint64_t rva_hostile = P(0x337e8b0), rva_friendly = P(0x337e888), rva_own = P(0x337e8a0);
const std::uint64_t rva_relation[3] = {P(0x7e5a40), P(0x7cfbf0), P(0x7fb540)};
constexpr std::uint64_t factor_docked = 0x1111, factor_hostile = 0x2222, factor_friendly = 0x3333, factor_own = 0x4444;

constexpr int country_count = 24, system_count = 60, fleet_count = 400, workers = 4, runs = 40;
// After the countries and the null country: spare country objects, registered only by the slot case below.
constexpr int spare_count = 512, object_count = country_count + 1 + spare_count;
constexpr std::size_t fleet_size = 0x1200, system_size = 0x1600, country_size = 0x100, location_size = 0x40;
constexpr std::size_t owner_test_offset = 0x18;  // the country's interface the routine tests ([rsi+0x18], slot 1)

static const smt::LogisticsCacheLayout* L = nullptr;
static const smt::WeeklyAiLayout* W = nullptr;
static unsigned char* image = nullptr;

// ---- the world ----------------------------------------------------------------------------------------------------
static std::vector<unsigned char> fleets(fleet_count * fleet_size), systems(system_count * system_size),
    countries(object_count * country_size), locations(fleet_count * location_size);
static unsigned char system_registry[0x40], country_registry[0x40], null_system[system_size];
static std::vector<unsigned char> system_entries(system_count * 16), country_entries(country_count * 16);
static unsigned char* country(int c) { return countries.data() + c * country_size; }  // c == country_count: the null country
static unsigned char* fleet(int f) { return fleets.data() + f * fleet_size; }
static unsigned char* system_at(int s) { return systems.data() + s * system_size; }
// Per fleet: the docked test's answer and the docked modifier's value. Per country: its own test. Per pair: relations.
static unsigned char docked_test[fleet_count];
static std::int64_t docked_value[fleet_count];
static unsigned char owner_valid[object_count];
static unsigned char relation[3][object_count][object_count];
static std::atomic<std::uint64_t> relation_calls{0}, owner_tests{0};

static int fleet_index(const unsigned char* p) {
    const std::ptrdiff_t d = p - fleets.data();
    check(d >= 0 && d < static_cast<std::ptrdiff_t>(fleets.size()) && d % fleet_size == 0, "a stub got a fleet pointer");
    return static_cast<int>(d / fleet_size);
}
static int country_index(const unsigned char* p) {
    const std::ptrdiff_t d = p - countries.data();
    check(d >= 0 && d < static_cast<std::ptrdiff_t>(countries.size()) && d % country_size == 0, "a relation stub got a country");
    return static_cast<int>(d / country_size);
}

// The docked test (rcx = the fleet's movement manager). Only al is the answer; the rest is noise on purpose.
static std::uint64_t stub_docked_test(const unsigned char* manager) {
    return 0xabcdef00ull | docked_test[fleet_index(manager - L->movement_offset)];
}
static std::int64_t* stub_modifier_value(const unsigned char* container, std::int64_t* out, std::uint32_t id) {
    check(id == L->modifier_id, "the docked modifier id");
    *out = docked_value[fleet_index(container - L->modifier_container)];
    return out;
}
static const unsigned char* stub_location(const unsigned char* self) {
    return locations.data() + fleet_index(self - L->location_offset) * location_size;
}
static std::uint64_t stub_owner_test(const unsigned char* self) {
    owner_tests.fetch_add(1, std::memory_order_relaxed);
    return 0x5500ull | owner_valid[country_index(self - owner_test_offset)];
}
template <int K> static std::uint64_t stub_relation(const unsigned char* a, const unsigned char* b) {
    relation_calls.fetch_add(1, std::memory_order_relaxed);
    return 0x7700ull | relation[K][country_index(a)][country_index(b)];
}
[[noreturn]] static void stub_trap() { std::fprintf(stderr, "FAIL: a routine called an engine function the test does not provide\n"); std::exit(1); }
static void* location_vtable[2] = {reinterpret_cast<void*>(&stub_trap), reinterpret_cast<void*>(&stub_location)};
static void* owner_vtable[2] = {reinterpret_cast<void*>(&stub_trap), reinterpret_cast<void*>(&stub_owner_test)};

static void place_stub(std::uint64_t rva, const void* function) {
    unsigned char* p = image + rva;
    p[0] = 0x48; p[1] = 0xb8; std::memcpy(p + 2, &function, 8); p[10] = 0xff; p[11] = 0xe0;
}
// A call to the class routine at `call_rva` with a frame around it: sub rsp,0x28 before, add rsp,0x28 ; ret after. Its
// return address is call_rva + 5. Returns the entry.
using Classify = std::uint64_t* (*)(unsigned char* fleet, std::uint64_t* out);
static Classify place_call(std::uint64_t call_rva) {
    unsigned char* p = image + call_rva;
    const unsigned char pre[4] = {0x48, 0x83, 0xec, 0x28}, post[5] = {0x48, 0x83, 0xc4, 0x28, 0xc3};
    std::memcpy(p - 4, pre, 4);
    p[0] = 0xe8;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(L->class_routine.rva) - static_cast<std::int64_t>(call_rva + 5));
    std::memcpy(p + 1, &rel, 4);
    std::memcpy(p + 5, post, 5);
    return reinterpret_cast<Classify>(p - 4);
}

static std::mt19937_64 rng(0x10915);
static int rnd(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

// Ids: countries 0x3000000 + c, systems 0x5000000 + s. Some references are stale on purpose: a recycled id (right
// slot, other full id) and an id past the registry, which the engine maps to its null objects.
static std::uint32_t country_ref() {
    const int k = rnd(0, 19);
    if (k == 0) return 0xffffffffu;
    if (k == 1) return 0x4000000u + rnd(0, country_count - 1);
    return 0x3000000u + rnd(0, country_count - 1);
}
static std::uint32_t system_ref() {
    const int k = rnd(0, 29);
    if (k == 0) return 0x00ffff00u;
    if (k == 1) return 0x6000000u + rnd(0, system_count - 1);
    return 0x5000000u + rnd(0, system_count - 1);
}
static void build_world() {
    put<void*>(system_registry + W->registry_entries_offset, system_entries.data());
    put<std::uint32_t>(system_registry + W->registry_count_offset, system_count);
    put<void*>(country_registry + W->registry_entries_offset, country_entries.data());
    put<std::uint32_t>(country_registry + W->registry_count_offset, country_count);
    for (int c = 0; c < object_count; ++c) {
        put<void*>(country(c) + owner_test_offset, owner_vtable);
        put<std::uint32_t>(country(c) + W->country_id_offset, c < country_count ? 0x3000000u + c : 0xfffffffeu);
        if (c < country_count) put<void*>(country_entries.data() + c * 16 + W->registry_entry_object_offset, country(c));
    }
    for (int s = 0; s < system_count; ++s) {
        put<std::uint32_t>(system_at(s) + L->system_id, 0x5000000u + s);
        put<void*>(system_entries.data() + s * 16 + W->registry_entry_object_offset, system_at(s));
    }
    put<std::uint32_t>(null_system + L->system_owner_id, 0xffffffffu);
    for (int f = 0; f < fleet_count; ++f) put<void*>(fleet(f) + L->location_offset, location_vtable);
    put<void*>(image + L->system_registry_rva, system_registry);
    put<void*>(image + W->country_registry_global_rva, country_registry);
    put<void*>(image + L->null_system_rva, null_system);
    put<void*>(image + L->null_country_rva, country(country_count));
    put<std::uint64_t>(image + L->docked_global_rva, factor_docked);
    put<std::uint64_t>(image + rva_hostile, factor_hostile);
    put<std::uint64_t>(image + rva_friendly, factor_friendly);
    put<std::uint64_t>(image + rva_own, factor_own);
}
// Everything the answer depends on, drawn again. Most fleets sit in a few systems and belong to a few empires, as
// in a game, so pairs repeat.
// `crowded` spreads fleets over every system and empire instead: far more pairs than a thread's cache has slots, so
// pairs share a slot and the whole key must be compared.
static void shuffle_world(bool first, bool crowded = false) {
    for (int s = 0; s < system_count; ++s)
        if (first || rnd(0, 3) == 0) put<std::uint32_t>(system_at(s) + L->system_owner_id, country_ref());
    for (int c = 0; c <= country_count; ++c)
        if (first || rnd(0, 4) == 0) owner_valid[c] = rnd(0, 5) != 0;
    for (auto& table : relation)
        for (int a = 0; a <= country_count; ++a)
            for (int b = 0; b <= country_count; ++b)
                if (first || rnd(0, 9) == 0) table[a][b] = rnd(0, 3) == 0;
    for (int f = 0; f < fleet_count; ++f) {
        if (!first && rnd(0, 3) != 0) continue;
        unsigned char* p = fleet(f);
        put<std::uint32_t>(p + L->fleet_owner_id, crowded ? country_ref() : rnd(0, 3) ? 0x3000000u + rnd(0, 2) : country_ref());
        put<std::uint32_t>(locations.data() + f * location_size + L->location_system_id,
                           crowded ? system_ref() : rnd(0, 3) ? 0x5000000u + rnd(0, 3) : system_ref());
        docked_test[f] = rnd(0, 3) == 0;
        p[L->dock_state] = static_cast<unsigned char>(rnd(0, 3) ? L->dock_state_value : rnd(0, 255));
        docked_value[f] = rnd(0, 1) ? 0 : rnd(1, 9);
    }
}

// ---- the pass -----------------------------------------------------------------------------------------------------
static Classify at_site = nullptr, at_other = nullptr;
static std::uint64_t answers[fleet_count], truth[fleet_count];
static std::atomic<int> run_id{0}, finished{0};
static std::atomic<bool> stopping{false};
static std::atomic<std::uint64_t> worker_counts[4]{};
static std::uint64_t clustered[4];  // worker_counts at the end of the clustered half

static void add_counts(const smt::LogisticsCounts& c) {
    worker_counts[0] += c.hits; worker_counts[1] += c.misses; worker_counts[2] += c.docked; worker_counts[3] += c.passed;
}
static void worker(int index) {
    int seen = 0;
    while (true) {
        int now;
        while ((now = run_id.load()) == seen && !stopping.load()) std::this_thread::yield();
        if (stopping.load()) return;
        seen = now;
        for (int f = index; f < fleet_count; f += workers) {
            std::uint64_t out = 0;
            std::uint64_t* got = at_site(fleet(f), &out);
            check(got == &out, "the routine returns its out pointer");
            answers[f] = out;
        }
        add_counts(smt::logistics_thread_counts());
        finished.fetch_add(1);
    }
}
// The driver's stand-in: it checks that the driver's entry passed every argument through, then runs one pass.
static std::uint64_t driver_arguments[5];
static std::uint64_t stand_in_driver(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e) {
    check(a == driver_arguments[0] && b == driver_arguments[1] && c == driver_arguments[2] && d == driver_arguments[3] &&
          e == driver_arguments[4], "the driver's entry passes the registers and the stack argument through");
    finished.store(0);
    run_id.fetch_add(1);
    while (finished.load() != workers) std::this_thread::yield();
    return a ^ e;
}
using Driver = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
static Driver driver = nullptr;
static void run_pass() {
    for (auto& v : driver_arguments) v = (static_cast<std::uint64_t>(rnd(1, 1 << 30)) << 20) | rnd(0, 1 << 20);
    const std::uint64_t before = smt::logistics_generation();
    check(driver(driver_arguments[0], driver_arguments[1], driver_arguments[2], driver_arguments[3], driver_arguments[4]) ==
              (driver_arguments[0] ^ driver_arguments[4]), "the driver's result comes back");
    check(smt::logistics_generation() == before + 1, "each entry of the driver starts one generation");
}
// The engine's answers for the current world, through the routine's other caller, which the cache never serves.
static void compute_truth(bool hooked) {
    for (int f = 0; f < fleet_count; ++f) {
        std::uint64_t out = 0;
        check(at_other(fleet(f), &out) == &out, "the routine returns its out pointer");
        truth[f] = out;
    }
    if (hooked) {
        const auto c = smt::logistics_thread_counts();
        check(c.passed == fleet_count && c.hits + c.misses + c.docked == 0, "every call from the other site goes to the engine");
    }
}
static int differences() {
    int n = 0;
    for (int f = 0; f < fleet_count; ++f) n += answers[f] != truth[f];
    return n;
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: logistics_cache_test.exe <build-id> <logistics_cache.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::logistics_class_cache), "the build offers logistics_class_cache");
    L = &build->logistics_class_cache;
    W = &build->weekly_ai;

    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private logistics cache fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTLOG01", 8), "fixture header");
    const smt::Routine* routines[3] = {&L->class_routine, &L->kernel, &L->driver};
    Code code[3];
    for (int i = 0; i < 3; ++i) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&code[i].rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              code[i].rva == routines[i]->rva && size == routines[i]->size, "fixture routine is the build's routine");
        code[i].bytes.resize(size);
        check(std::fread(code[i].bytes.data(), 1, size, input) == size && std::fread(&count, 4, 1, input) == 1, "routine bytes");
        for (std::uint32_t e = 0; e < count; ++e) {
            std::uint32_t kind, offset, disp; std::uint64_t target;
            check(std::fread(&kind, 4, 1, input) == 1 && std::fread(&offset, 4, 1, input) == 1 &&
                  std::fread(&disp, 4, 1, input) == 1 && std::fread(&target, 8, 1, input) == 1, "external");
            (kind <= 1 ? code[i].calls : code[i].globals).push_back(target);
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    {
        const std::set<std::uint64_t> calls(code[0].calls.begin(), code[0].calls.end()),
            globals(code[0].globals.begin(), code[0].globals.end());
        check(calls == std::set<std::uint64_t>{L->docked_test_rva, L->modifier_value_rva, rva_relation[0], rva_relation[1], rva_relation[2]},
              "the routine's callees are the docked test, the modifier value and the three relation calls");
        check(globals == std::set<std::uint64_t>{L->docked_global_rva, L->system_registry_rva, L->null_system_rva,
                                                 W->country_registry_global_rva, L->null_country_rva, rva_hostile, rva_friendly, rva_own},
              "the routine's globals are the registries, the null objects and the four results");
    }

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    for (auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(!smt::logistics_cache_routines_match(image, *L), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, build->image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::logistics_cache_routines_match(image, *L), "the class routine, the kernel and the driver match");
    int refusals = 0;
    for (auto& c : code) {
        unsigned char* at = image + c.rva + c.bytes.size() / 2;
        *at ^= 1;
        check(!smt::logistics_cache_routines_match(image, *L), "a modified routine is refused");
        *at ^= 1; ++refusals;
    }
    {
        smt::LogisticsCacheLayout shifted = *L;
        shifted.site += 1;
        check(!smt::logistics_cache_routines_match(image, shifted), "a site that follows no call is refused");
        shifted = *L; shifted.site = L->kernel.rva + L->kernel.size + 5;
        check(!smt::logistics_cache_routines_match(image, shifted), "a site outside the kernel is refused");
        shifted = *L; shifted.driver.size = 0;
        check(!smt::logistics_cache_routines_match(image, shifted), "an empty routine is refused");
        image[L->site - 5] ^= 1;
        check(!smt::logistics_cache_routines_match(image, *L), "the site must follow a call");
        image[L->site - 5] ^= 1;
        refusals += 4;
    }

    // Stubs, the two calls and the driver's stand-in. The kernel and the serial path keep the bytes up to their call.
    place_stub(L->docked_test_rva, reinterpret_cast<const void*>(&stub_docked_test));
    place_stub(L->modifier_value_rva, reinterpret_cast<const void*>(&stub_modifier_value));
    place_stub(rva_relation[0], reinterpret_cast<const void*>(&stub_relation<0>));
    place_stub(rva_relation[1], reinterpret_cast<const void*>(&stub_relation<1>));
    place_stub(rva_relation[2], reinterpret_cast<const void*>(&stub_relation<2>));
    const std::uint64_t other_site = P(0xdac01d);  // the record routine's call (the pass's serial path; discovery evidence)
    at_site = place_call(L->site - 5);
    at_other = place_call(other_site - 5);
    place_stub(L->driver.rva, reinterpret_cast<const void*>(&stand_in_driver));
    driver = reinterpret_cast<Driver>(image + L->driver.rva);
    FlushInstructionCache(GetCurrentProcess(), image, build->image_size);

    build_world();
    shuffle_world(true);
    // Unhooked: both calls give the engine's answer.
    compute_truth(false);
    for (int f = 0; f < fleet_count; ++f) {
        std::uint64_t out = 0;
        at_site(fleet(f), &out);
        check(out == truth[f], "unhooked, the site and the other caller agree");
    }
    std::set<std::uint64_t> kinds(truth, truth + fleet_count);
    check(kinds == std::set<std::uint64_t>{factor_docked, factor_hostile, factor_friendly, factor_own}, "the world reaches all four results");

    smt::configure_logistics_cache(image, *W, *L);
    check(MH_Initialize() == MH_OK, "MinHook");
    void* classify = image + L->class_routine.rva;
    void* drive = image + L->driver.rva;
    check(MH_CreateHook(classify, reinterpret_cast<void*>(&smt::logistics_class_entry),
                        reinterpret_cast<void**>(&smt::original_logistics_class)) == MH_OK &&
          MH_CreateHook(drive, reinterpret_cast<void*>(&smt_logistics_driver_entry), &smt_logistics_original_driver) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "install the production hooks");

    std::vector<std::thread> pool;
    for (int i = 0; i < workers; ++i) pool.emplace_back(worker, i);
    std::uint64_t relation_plain = 0, relation_hooked = 0, tests_plain = 0, tests_hooked = 0;
    for (int r = 0; r < runs; ++r) {
        // The second half of the runs is crowded, and every fleet is drawn again when it starts.
        if (r == runs / 2) for (int k = 0; k < 4; ++k) clustered[k] = worker_counts[k].load();
        if (r) shuffle_world(r == runs / 2, r >= runs / 2);
        relation_calls = 0; owner_tests = 0;
        compute_truth(true);
        relation_plain += relation_calls.exchange(0); tests_plain += owner_tests.exchange(0);
        run_pass();
        relation_hooked += relation_calls.load(); tests_hooked += owner_tests.load();
        if (differences()) { std::fprintf(stderr, "FAIL: run %d: %d fleets differ from the engine\n", r, differences()); std::fflush(stderr); std::_Exit(1); }
    }
    const std::uint64_t hits = worker_counts[0], misses = worker_counts[1], docked = worker_counts[2], passed = worker_counts[3];
    check(hits + misses + docked == static_cast<std::uint64_t>(runs) * fleet_count && passed == 0, "every pass call is served by the hook");
    // How many repeats hit depends on where the heap put the countries: the slot hash takes their addresses, so which
    // pairs share a slot changes from one process to the next. Only that repeats are answered from memory is asserted
    // here; that every answer is the engine's is checked after each run, and the savings below.
    check(clustered[0] > 0 && docked > 0, "in the clustered runs repeated pairs are answered from memory, and docked fleets occur");
    check(relation_hooked < relation_plain && tests_hooked < tests_plain, "the cache saves relation calls and owner tests");

    // Two pairs in one slot, with different answers, asked for one after the other on one thread in one run. First the
    // fleet owners differ, then the system owners: the whole key must be compared, not only the slot.
    {
        // Three spare countries are registered under the ids of countries 0, 1 and 2 for the case, then put back.
        const auto enlist = [](int id, int object) {
            put<std::uint32_t>(country(object) + W->country_id_offset, 0x3000000u + id);
            put<void*>(country_entries.data() + id * 16 + W->registry_entry_object_offset, country(object));
        };
        const auto place = [](int f, int system_owner, int fleet_owner, int system) {
            put<std::uint32_t>(system_at(system) + L->system_owner_id, 0x3000000u + system_owner);
            put<std::uint32_t>(locations.data() + f * location_size + L->location_system_id, 0x5000000u + system);
            put<std::uint32_t>(fleet(f) + L->fleet_owner_id, 0x3000000u + fleet_owner);
            docked_test[f] = 0;
        };
        for (int side = 0; side < 2; ++side) {
            int a = -1, b = -1, c = -1;
            for (int i = country_count + 1; i < object_count && a < 0; ++i)
                for (int j = country_count + 1; j < object_count && a < 0; ++j)
                    for (int k = country_count + 1; k < object_count && a < 0; ++k) {
                        if (i == j || i == k || j == k) continue;
                        const void* s2 = country(side ? k : i);
                        const void* f2 = country(side ? j : k);
                        if (smt::logistics_slot(country(i), country(j)) == smt::logistics_slot(s2, f2)) { a = i; b = j; c = k; }
                    }
            check(a >= 0, "two pairs that share a slot exist among the spare countries");
            enlist(0, a); enlist(1, b); enlist(2, c);
            const int s2 = side ? c : a, f2 = side ? b : c;
            owner_valid[a] = owner_valid[s2] = 1;
            for (auto& table : relation) { table[a][b] = 0; table[s2][f2] = 0; }
            relation[1][s2][f2] = 1;  // the first pair is hostile, the second friendly (the first relation call means own)
            place(0, 0, 1, 0);
            place(1, side ? 2 : 0, side ? 1 : 2, 1);
            run_pass();
            std::uint64_t first = 0, second = 0, engine_first = 0, engine_second = 0;
            at_site(fleet(0), &first);
            at_site(fleet(1), &second);
            at_other(fleet(0), &engine_first);
            at_other(fleet(1), &engine_second);
            check(engine_first == factor_hostile && engine_second == factor_friendly, "the two pairs have different answers");
            check(first == engine_first && second == engine_second,
                  side ? "pairs with different system owners in one slot keep their own answers"
                       : "pairs with different fleet owners in one slot keep their own answers");
            for (int id = 0; id < 3; ++id) enlist(id, id);
            for (int spare : {a, b, c}) put<std::uint32_t>(country(spare) + W->country_id_offset, 0xfffffffeu);
        }
        smt::logistics_thread_counts();
    }

    // A kept answer is used only in its own run: warm this thread's cache, change every relation and owner test, then
    // ask again. Inside the old generation the answers are stale (the witness that the cache is really used and that
    // the generation is what keeps it right); a new run gives the engine's answers again.
    {
        const std::uint64_t generation = smt::logistics_generation();
        for (int f = 0; f < fleet_count; ++f) at_site(fleet(f), &answers[f]);
        for (auto& table : relation) for (auto& row : table) for (auto& v : row) v ^= 1;
        for (auto& v : owner_valid) v ^= 1;
        smt::logistics_thread_counts();
        compute_truth(true);
        for (int f = 0; f < fleet_count; ++f) at_site(fleet(f), &answers[f]);
        const int stale = differences();
        check(stale > 0, "within one generation, a changed world is not seen (the cache is used)");
        check(smt::logistics_generation() == generation, "no run started");
        // The main thread's next run: the driver's entry starts a generation, and this thread asks again.
        const std::uint64_t args[5] = {1, 2, 3, 4, 5};
        std::memcpy(driver_arguments, args, sizeof args);
        check(driver(1, 2, 3, 4, 5) == (1 ^ 5), "a run");
        for (int f = 0; f < fleet_count; ++f) at_site(fleet(f), &answers[f]);
        check(differences() == 0, "after a new run, the engine's answers");
        std::printf("generation witness: %d of %d answers stale inside the old generation, none after the next run\n", stale, fleet_count);
    }
    stopping = true;
    for (auto& t : pool) t.join();
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "remove the hooks");
    std::printf("logistics class cache: %d runs x %d fleets on %d threads equal to the engine routine; %llu hits, %llu misses, "
                "%llu docked; relation calls %llu -> %llu, owner tests %llu -> %llu; %d refusals checked\n",
                runs, fleet_count, workers, static_cast<unsigned long long>(hits), static_cast<unsigned long long>(misses),
                static_cast<unsigned long long>(docked), static_cast<unsigned long long>(relation_plain),
                static_cast<unsigned long long>(relation_hooked), static_cast<unsigned long long>(tests_plain),
                static_cast<unsigned long long>(tests_hooked), refusals);
    return 0;
}
