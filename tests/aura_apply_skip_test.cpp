// Feature aura_apply_skip (second word, bit 53): the aura dispatcher, the per-fleet apply, the hash and its inner
// routine, extracted from the installed executable and run for real at their own RVAs in a fake image, over a model
// world: fleets with their stored aura counts, hashes and last value, the dispatcher's slot table with three lists per
// fleet, the loop's fleet list, and ships for the apply's walk. The test enters the dispatcher at its serial loop (a
// trampoline jumps to the prepare run; the loop's end jumps back), so the engine's own loop, apply and hash run, alone
// and behind the feature's two mid-routine hooks. The apply's other callee, the list it adds ships to, is a stub that
// logs; in the sabotage runs only, it also changes the slot of a fleet further down the list, which no rule expects.
//
// The same seeded world runs the same passes with the engine alone and behind the feature. After every pass every
// fleet's stored values and the stub's log must be the same:
//   - skipping on every pass; with every pass engine-checked; with too few fleets for a fork;
//   - under sabotage: checked as in the game, the check sees it and ends the feature, and the passes still equal the
//     engine's; unchecked, the passes differ, which shows the check is what keeps them equal.
// Usage: aura_apply_skip_test.exe <build-id> <aura_apply_skip.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "aura_apply_skip.hpp"
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::aura_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { dispatcher_code, apply_code, hash_code, inner_code, code_count };

static const smt::AuraApplySkipLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000, trampoline = 0x3000, exit_code = 0x3040;
constexpr std::uint32_t loop_end = 0x39e;                     // the dispatcher's instruction after its serial loop
static int stubs_placed = 0;
static void jump(std::uint64_t from, std::uint64_t to) {
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from + 5));
    image[from] = 0xe9;
    std::memcpy(image + from + 1, &rel, 4);
}
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    jump(rva, slot);
}
static std::uint64_t external_at(int routine, std::uint32_t offset, std::uint32_t kind) {
    for (const auto& e : code[routine].externals)
        if (e.offset == offset && (kind == 2 ? e.kind == 2 : e.kind <= 1)) return e.target;
    check(false, "the routine has the external the test names");
    return 0;
}

constexpr std::size_t arena_size = 32u << 20;
static unsigned char* arena = nullptr;
static std::size_t arena_used = 0;
static unsigned char* take(std::size_t size) {
    size = (size + 15) & ~std::size_t{15};
    check(arena_used + size <= arena_size, "room in the arena");
    unsigned char* p = arena + arena_used;
    arena_used += size;
    std::memset(p, 0, size);
    return p;
}

constexpr std::size_t fleet_size = 0x1400, ship_size = 0x600, fleet_ships = 0x320, fleet_ship_count = 0x32c;
constexpr std::size_t ship_id = 0x18, ship_kind = 0x20, ship_flags = 0x510, ship_alive = 0x580, ship_active = 0x581;
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20, slot_object = 8, slot_bytes = 16;
constexpr int max_fleets = 1200, max_ships = 2400;
static std::mt19937_64 rng;
static unsigned char *fleets[max_fleets], *ships[max_ships], *slot_table = nullptr, *fleet_list = nullptr,
                     *ship_table = nullptr, *null_ship = nullptr;
static int fleets_made = 0, ship_count = 0;
static void* ship_vtable[32];
static void* ship_kind_vtable[32];
static bool sabotage = false;
static std::uint64_t log_hash = 0, pushes = 0;
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }
static smt::AuraHash engine_hash() { return reinterpret_cast<smt::AuraHash>(image + L->hash.rva); }
static unsigned char* slot_of(const unsigned char* fleet) {
    return slot_table + static_cast<std::size_t>(get<std::uint32_t>(fleet + 0x30) & slot_mask) * slot_size;
}

// A list of `count` 32-bit values, in its own block so a change to it changes only this list.
static void new_list(unsigned char* slot, int k, int count) {
    unsigned char* data = take(static_cast<std::size_t>(count) * 4 + 16);
    for (int i = 0; i < count; ++i) put<std::uint32_t>(data + i * 4, static_cast<std::uint32_t>(pick(0, 1 << 20)));
    put<unsigned char*>(slot + slot_data[k], data);
    put<std::int32_t>(slot + slot_count[k], count);
}
// The fleet stores what the apply would store for its slot (so the slot matches), with the engine's hash.
static void store_matching(unsigned char* fleet) {
    unsigned char* slot = slot_of(fleet);
    for (int k = 0; k < 3; ++k) {
        const std::uint32_t count = get<std::uint32_t>(slot + slot_count[k]);
        put<std::uint32_t>(fleet + fleet_count[k], count);
        put<std::uint32_t>(fleet + fleet_hash[k], engine_hash()(0, get<const void*>(slot + slot_data[k]), count * 4u));
    }
    put<std::uint32_t>(fleet + fleet_value, get<std::uint32_t>(slot + slot_value));
}
// A change the engine's parallel pass makes between passes: one element of one list, a count, or the last value.
static void change_slot(unsigned char* fleet, std::uint64_t n) {
    unsigned char* slot = slot_of(fleet);
    const int k = static_cast<int>(n % 3);
    switch ((n / 3) % 3) {
    case 0: {
        const std::int32_t count = get<std::int32_t>(slot + slot_count[k]);
        if (count > 0) {
            unsigned char* data = get<unsigned char*>(slot + slot_data[k]);
            put<std::uint32_t>(data + (n % count) * 4, get<std::uint32_t>(data + (n % count) * 4) + 1);
        } else {
            new_list(slot, k, 2);
        }
        break;
    }
    case 1: new_list(slot, k, static_cast<int>(n % 5)); break;
    default: put<std::uint32_t>(slot + slot_value, get<std::uint32_t>(slot + slot_value) + 1); break;
    }
}

static void build_world(std::uint64_t seed, int count) {
    rng.seed(seed);
    arena_used = 0;
    log_hash = 0xcbf29ce484222325ull;
    pushes = 0;
    fleets_made = count;
    ship_count = count * 2;
    check(fleets_made <= max_fleets && ship_count <= max_ships, "the model fits");
    ship_table = take(0x40);
    unsigned char* ship_slots = take(static_cast<std::size_t>(ship_count + 8) * slot_bytes);
    put<unsigned char*>(ship_table + table_slots, ship_slots);
    put<std::uint32_t>(ship_table + table_capacity, static_cast<std::uint32_t>(ship_count + 8));
    for (int s = 0; s < ship_count; ++s) {
        unsigned char* ship = ships[s] = take(ship_size);
        put<void**>(ship, ship_vtable);
        put<void**>(ship + ship_kind, ship_kind_vtable);
        put<std::uint32_t>(ship + ship_id, static_cast<std::uint32_t>(s) | (static_cast<std::uint32_t>(pick(1, 90)) << 24));
        put<std::uint32_t>(ship + ship_flags, pick(0, 7) == 0 ? 0x20u : 0u);
        ship[ship_alive] = pick(0, 9) != 0;
        ship[ship_active] = pick(0, 9) != 0;
        put<unsigned char*>(ship_slots + static_cast<std::size_t>(s) * slot_bytes + slot_object, ship);
    }
    null_ship = take(ship_size);
    put<void**>(null_ship, ship_vtable);
    put<void**>(null_ship + ship_kind, ship_kind_vtable);
    slot_table = take(static_cast<std::size_t>(count + 8) * slot_size);
    fleet_list = take(static_cast<std::size_t>(count) * 8);
    for (int f = 0; f < count; ++f) {
        unsigned char* fleet = fleets[f] = take(fleet_size);
        // The slot index is the id's low bits; ids carry a generation above them.
        put<std::uint32_t>(fleet + 0x30, static_cast<std::uint32_t>(f) | (static_cast<std::uint32_t>(pick(1, 90)) << 24));
        unsigned char* slot = slot_of(fleet);
        for (int k = 0; k < 3; ++k) new_list(slot, k, static_cast<int>(pick(0, 6)));
        put<std::uint32_t>(slot + slot_value, static_cast<std::uint32_t>(pick(0, 3)));
        const int held = static_cast<int>(pick(0, 4));
        unsigned char* ids = take(static_cast<std::size_t>(held) * 4 + 16);
        for (int i = 0; i < held; ++i) {
            const unsigned char* ship = ships[pick(0, ship_count - 1)];
            const std::uint32_t id = get<std::uint32_t>(ship + ship_id);
            put<std::uint32_t>(ids + i * 4, pick(0, 19) == 0 ? id ^ 0x01000000u : id);   // now and then a stale id
        }
        put<unsigned char*>(fleet + fleet_ships, ids);
        put<std::int32_t>(fleet + fleet_ship_count, held);
        if (pick(0, 3) != 0) store_matching(fleet);              // most fleets start unchanged
        put<unsigned char*>(fleet_list + f * 8, fleet);
    }
    put<unsigned char*>(image + L->list_global_rva, fleet_list);
    put<std::int32_t>(image + L->list_count_global_rva, count);
    put<unsigned char*>(image + L->result_table_global_rva, slot_table);
    put<unsigned char*>(image + external_at(apply_code, 0x130, 2), ship_table);
    put<unsigned char*>(image + external_at(apply_code, 0x160, 2), null_ship);
}

// Between passes the engine's parallel pass changes some fleets' auras.
static void between_passes(int pass) {
    for (int k = 0; k < fleets_made / 8; ++k)
        change_slot(fleets[(pass * 29 + k * 13) % fleets_made], static_cast<std::uint64_t>(pass * 7 + k));
}

static bool stub_ship_alive(const unsigned char* ship) { return ship[ship_alive] != 0; }
static bool stub_ship_active(const unsigned char* kind) { return (kind - ship_kind)[ship_active] != 0; }
// The list the apply adds ships to: log the ship. Under sabotage, change the slot of a fleet further down the list.
static void stub_push(unsigned char* list, unsigned char* const* ship) {
    note(reinterpret_cast<std::uintptr_t>(*ship) - reinterpret_cast<std::uintptr_t>(arena));
    note(list == image + external_at(apply_code, 0x19a, 2) ? 1 : 2);
    const std::uint64_t n = ++pushes;
    if (sabotage && n % 5 == 0) {
        const std::size_t later = static_cast<std::size_t>((n * 31 + 7) % static_cast<std::uint64_t>(fleets_made));
        change_slot(fleets[later], n);
    }
}
static void stub_trap() { check(false, "the engine called a function the test did not provide"); }

static std::uint64_t world_hash() {
    std::uint64_t h = log_hash;
    for (int f = 0; f < fleets_made; ++f) {
        const unsigned char* fleet = fleets[f];
        for (int k = 0; k < 3; ++k) {
            h = (h ^ get<std::uint32_t>(fleet + fleet_count[k])) * 0x100000001b3ull;
            h = (h ^ get<std::uint32_t>(fleet + fleet_hash[k])) * 0x100000001b3ull;
        }
        h = (h ^ get<std::uint32_t>(fleet + fleet_value)) * 0x100000001b3ull;
    }
    return h;
}

using Enter = void (*)();
static std::vector<std::uint64_t> run_passes(std::uint64_t seed, int count, int passes) {
    build_world(seed, count);
    const auto enter = reinterpret_cast<Enter>(image + trampoline);
    std::vector<std::uint64_t> trace;
    for (int pass = 0; pass < passes; ++pass) {
        between_passes(pass);
        enter();
        trace.push_back(world_hash());
    }
    return trace;
}
static void same(const std::vector<std::uint64_t>& engine, const std::vector<std::uint64_t>& feature, const char* what) {
    check(engine.size() == feature.size(), "the runs have the same number of passes");
    for (std::size_t pass = 0; pass < engine.size(); ++pass)
        if (engine[pass] != feature[pass]) {
            std::fprintf(stderr, "pass %zu differs from the engine's (%s)\n", pass, what);
            check(false, "a pass behind the hooks ends in another state than the engine's");
        }
}

static std::vector<std::string> lines;
static void keep_line(const char* line) noexcept { try { lines.emplace_back(line); } catch (...) {} }

static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at));
    std::fflush(stderr);
    std::_Exit(1);
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: aura_apply_skip_test <build-id> <aura_apply_skip.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::aura_apply_skip)) != 0, "the build offers aura_apply_skip");
    L = &build->aura_apply_skip;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private aura fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTAAS01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == code_count, "fixture header");
    for (auto& c : code) {
        std::uint32_t size = 0, externals = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
        c.externals.resize(externals);
        for (auto& e : c.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
                  "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[code_count] = {&L->dispatcher, &L->apply, &L->hash, &L->inner};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(smt::aura_apply_skip_routines_match(image, *L), "the fake image holds the reviewed routines and runs");

    // Every direct callee is a trap, except the apply, the hash, its inner routine (the engine's own) and the push.
    const std::uint64_t push = external_at(apply_code, 0x1a1, 0);
    check(external_at(dispatcher_code, 0x389, 0) == L->apply.rva && external_at(apply_code, 0x43, 0) == L->hash.rva &&
          external_at(hash_code, 0x25, 0) == L->inner.rva, "the loop calls the apply, the apply the hash, the hash its inner routine");
    std::vector<std::uint64_t> stubbed;
    for (const auto& c : code)
        for (const auto& e : c.externals) {
            if (e.kind > 1 || e.target == L->apply.rva || e.target == L->hash.rva || e.target == L->inner.rva) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            place_stub(e.target, e.target == push ? reinterpret_cast<const void*>(&stub_push) : reinterpret_cast<const void*>(&stub_trap));
        }
    for (auto& slot : ship_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    ship_vtable[0x20 / 8] = reinterpret_cast<void*>(&stub_ship_alive);
    for (auto& slot : ship_kind_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    ship_kind_vtable[0x70 / 8] = reinterpret_cast<void*>(&stub_ship_active);

    // The way in: save the callee-saved registers and jump to the prepare run; the loop's end jumps to the way out.
    {
        static const unsigned char in[] = {0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
                                           0x48, 0x83, 0xec, 0x28};
        static const unsigned char out[] = {0x48, 0x83, 0xc4, 0x28, 0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c,
                                            0x5f, 0x5e, 0x5d, 0x5b, 0xc3};
        std::memcpy(image + trampoline, in, sizeof in);
        jump(trampoline + sizeof in, L->prepare.site);
        std::memcpy(image + exit_code, out, sizeof out);
        jump(L->dispatcher.rva + loop_end, exit_code);
    }
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    // The comparison itself, on a fleet made by hand: matching, then each kind of change.
    {
        build_world(3, 200);
        unsigned char* fleet = fleets[0];
        store_matching(fleet);
        check(smt::aura_slot_matches(fleet, slot_of(fleet), engine_hash()), "stored values equal to the slot's: matches");
        for (std::uint64_t n = 0; n < 9; ++n) {
            store_matching(fleet);
            change_slot(fleet, n);
            check(!smt::aura_slot_matches(fleet, slot_of(fleet), engine_hash()), "any changed list, count or last value: differs");
        }
        // The apply compares each count on its own, before the hash: a stored count that differs is a change even
        // where the stored hash equals the slot's.
        for (int k = 0; k < 3; ++k) {
            store_matching(fleet);
            put<std::uint32_t>(fleet + fleet_count[k], get<std::uint32_t>(fleet + fleet_count[k]) + 1);
            check(!smt::aura_slot_matches(fleet, slot_of(fleet), engine_hash()), "a stored count that differs, with the same hash: differs");
        }
    }

    constexpr std::uint64_t seed = 0xa0a;
    constexpr int count = 1000, passes = 120;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);

    // 1. The engine alone.
    const std::vector<std::uint64_t> engine = run_passes(seed, count, passes);
    check(pushes > 0, "the engine's applies met changed auras and walked fleets' ships");
    const std::vector<std::uint64_t> engine_small = run_passes(seed + 1, 100, 30);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_passes(seed, count, passes);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own passes");

    // 2. The feature's two runs.
    smt::configure_aura_apply_skip(image, *L);
    smt::MidHookSpec specs[smt::aura_apply_skip_runs];
    smt::MidHook hooks[smt::aura_apply_skip_runs];
    check(smt::aura_apply_skip_specs(image, *L, specs) == smt::aura_apply_skip_runs, "two runs");
    check(smt::prepare_mid_hooks(specs, smt::aura_apply_skip_runs, hooks), "prepare the runs");
    check(smt::apply_mid_hooks(hooks, smt::aura_apply_skip_runs), "write the runs");

    smt::reset_aura_apply_skip_for_tests(0, 0);
    same(engine, run_passes(seed, count, passes), "skipping");
    smt::AuraApplySkipTotals t = smt::aura_apply_skip_totals();
    check(t.passes == passes && t.skipped > static_cast<std::uint64_t>(passes) * 100, "the workers compared every pass and the loop skipped applies");
    check(t.changed > 0, "fleets whose auras changed kept the engine's apply");
    check(t.mismatches == 0 && smt::aura_apply_skip_active(), "nothing differed");
    std::printf("skipping: %llu applies skipped, %llu run for changed auras, %llu without a usable entry\n",
                static_cast<unsigned long long>(t.skipped), static_cast<unsigned long long>(t.changed),
                static_cast<unsigned long long>(t.no_entry));

    smt::reset_aura_apply_skip_for_tests(1u << 30, 0);
    same(engine, run_passes(seed, count, passes), "engine-checked");
    t = smt::aura_apply_skip_totals();
    check(t.skipped == 0 && t.engine_checked > static_cast<std::uint64_t>(passes) * 100, "an engine-checked pass skips nothing and compares every fleet");
    check(t.mismatches == 0 && smt::aura_apply_skip_active(), "the workers' comparisons equal the comparison at the call");

    smt::reset_aura_apply_skip_for_tests(0, 0);
    same(engine_small, run_passes(seed + 1, 100, 30), "too few fleets");
    t = smt::aura_apply_skip_totals();
    check(t.passes == 0 && t.passes_declined == 30 && t.skipped == 0, "a pass below the fork's minimum is handed back");

    sabotage = true;
    smt::reset_aura_apply_skip_for_tests(0, 0);
    check(run_passes(seed, count, passes) != engine_sabotaged, "an unchecked sabotage changes the passes (the test can fail)");
    lines.clear();
    smt::reset_aura_apply_skip_for_tests(smt::aura_check_first, smt::aura_check_every);
    same(engine_sabotaged, run_passes(seed, count, passes), "sabotaged");
    t = smt::aura_apply_skip_totals();
    check(t.mismatches > 0 && !smt::aura_apply_skip_active(), "a write no rule expects is seen by the check and ends the feature");
    bool logged = false;
    for (const std::string& line : lines) logged |= line.find("offload aura_apply_skip: failed") != std::string::npos;
    check(logged, "the end is logged");
    const std::uint64_t skipped_before = t.skipped;
    same(engine_sabotaged, run_passes(seed, count, passes), "after the feature ended");
    check(smt::aura_apply_skip_totals().skipped == skipped_before, "an ended feature skips nothing");
    sabotage = false;

    check(smt::apply_mid_hooks(hooks, smt::aura_apply_skip_runs, true), "restore the runs");
    for (const smt::MidSite* run : {&L->prepare, &L->serve})
        check(std::memcmp(image + run->site, run->original, run->length) == 0, "a run holds its original bytes again");
    same(engine, run_passes(seed, count, passes), "restored");
    std::printf("PASS aura_apply_skip: %d fleets, %d passes; game was not launched\n", count, passes);
    return 0;
}
