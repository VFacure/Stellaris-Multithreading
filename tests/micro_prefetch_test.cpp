// Feature micro_prefetch (second word, bit 62): the micro update's engagement loop and its alive ship list loop,
// extracted from the installed executable and run for real at their own RVAs in a fake image, over a model world: fleets
// with flags and ship counts that send some past the call, the fleet table and the ship table with stale, missing and
// empty slots, the engagement loop's fleet id list, and the game state's ship ids. A trampoline enters each loop with its
// registers and frame set and the loop's end jumps back. The engagement update and the push are recording stubs at their
// RVAs: each logs the four argument registers, xmm0, its return address and its stack pointer (the push also the ship it
// is handed), then leaves new values in rdx, r8, r9 and xmm0, so the next call shows whether anything between two calls
// changed them.
//
// The same world runs the same passes with the engine's own calls and through the feature's relays (the call sites
// redirected by the real preparation and writer). It fails unless:
//   - both runs log the same calls in the same order, with the same argument registers, xmm0, return address, stack
//     pointer and pushed ship;
//   - the relays ask for exactly the lines the feature names, in order: the slot of the item twice the distance ahead,
//     and the fleet's or ship's fields of the item the distance ahead when its slot holds one;
//   - the counters say the same;
//   - no relay reads past the end of a loop's list (each ends at a page followed by one that faults), for counts from 0
//     to past twice the distance;
//   - the sites hold their reviewed bytes again once restored.
// Usage: micro_prefetch_test.exe <build-id> <micro_prefetch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "micro_prefetch.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::micro_prefetch_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };

static const smt::MicroPrefetchLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code micro;

// The loops' entries and ends, as offsets in the micro update (tools/micro_prefetch.py pins the instructions).
constexpr std::uint32_t engage_entry = 0x227, engage_end = 0x2d5, alive_entry = 0x8eb, alive_end = 0x96d;
// The micro update's globals the loops read (their names in tools/micro_prefetch.py), and the two stand-in objects.
constexpr std::uint32_t null_fleet_at = 0x27d, null_ship_at = 0x936, list_object_at = 0x958;
constexpr std::size_t state_ids = 0x338, state_count = 0x344;

// ---- the log the recording stubs write, and the trampoline's state (read by the naked code below) ----------------------
constexpr std::uint64_t log_capacity = 1u << 16;
extern "C" {
alignas(64) std::uint64_t mp_log[16 * log_capacity];
std::uint64_t mp_log_count = 0;
std::uint64_t mp_log_capacity = log_capacity;
std::uint64_t mp_saved_rsp = 0;     // the test's own stack while a loop runs
std::uint64_t mp_loop_rsp = 0;      // the loop's frame
std::uint64_t mp_loop_rbp = 0;
std::uint64_t mp_loop_entry = 0;    // where the trampoline goes
std::uint64_t mp_count = 0;         // the engagement loop's count (r15)
std::uint64_t mp_state = 0;         // the game state (r13), for the alive list loop
std::uint64_t mp_seed[4] = {0x1111, 0x2222, 0x3333, 0x4444};   // rdx, r8, r9, xmm0 at the loop's entry
}
// Per call: rcx, rdx, r8, r9, xmm0's low half, the return address, rsp at entry, the kind (1 engage, 2 push), and for a
// push the ship its second argument points at.
#define MP_RECORD(kind, extra)                                                                                             \
    "movq mp_log_count(%rip), %rax\n\t"                                                                                    \
    "cmpq mp_log_capacity(%rip), %rax\n\t"                                                                                 \
    "jae 1f\n\t"                                                                                                           \
    "shlq $7, %rax\n\t"                                                                                                    \
    "leaq mp_log(%rip), %r10\n\t"                                                                                          \
    "addq %r10, %rax\n\t"                                                                                                  \
    "movq %rcx, 0(%rax)\n\t"                                                                                               \
    "movq %rdx, 8(%rax)\n\t"                                                                                               \
    "movq %r8, 16(%rax)\n\t"                                                                                               \
    "movq %r9, 24(%rax)\n\t"                                                                                               \
    "movq %xmm0, 32(%rax)\n\t"                                                                                             \
    "movq (%rsp), %r10\n\t"                                                                                                \
    "movq %r10, 40(%rax)\n\t"                                                                                              \
    "movq %rsp, 48(%rax)\n\t"                                                                                              \
    "movq $" kind ", 56(%rax)\n\t"                                                                                         \
    extra                                                                                                                  \
    "1:\n\t"                                                                                                               \
    "incq mp_log_count(%rip)\n\t"                                                                                          \
    "movabsq $0x9e3779b97f4a7c15, %r10\n\t"                                                                                \
    "movq mp_log_count(%rip), %rdx\n\t"                                                                                    \
    "imulq %r10, %rdx\n\t"                                                                                                 \
    "leaq 1(%rdx), %r8\n\t"                                                                                                \
    "leaq 2(%rdx), %r9\n\t"                                                                                                \
    "leaq 3(%rdx), %rax\n\t"                                                                                               \
    "movq %rax, %xmm0\n\t"                                                                                                 \
    "ret\n\t"
extern "C" __attribute__((naked)) void mp_stub_engage() { asm volatile(MP_RECORD("1", "")); }
extern "C" __attribute__((naked)) void mp_stub_push() {
    asm volatile(MP_RECORD("2", "movq (%rdx), %r10\n\tmovq %r10, 64(%rax)\n\t"));
}
// The way in: save the callee-saved registers and xmm6-xmm15, move to the loop's frame, give the loop its registers and
// jump. The way out (the loop's end jumps there) restores them and returns to the caller of mp_enter.
extern "C" __attribute__((naked)) void mp_enter() {
    asm volatile(
        "pushq %rbx\n\tpushq %rbp\n\tpushq %rsi\n\tpushq %rdi\n\tpushq %r12\n\tpushq %r13\n\tpushq %r14\n\tpushq %r15\n\t"
        "subq $0xa8, %rsp\n\t"
        "movups %xmm6, 0(%rsp)\n\tmovups %xmm7, 16(%rsp)\n\tmovups %xmm8, 32(%rsp)\n\tmovups %xmm9, 48(%rsp)\n\t"
        "movups %xmm10, 64(%rsp)\n\tmovups %xmm11, 80(%rsp)\n\tmovups %xmm12, 96(%rsp)\n\tmovups %xmm13, 112(%rsp)\n\t"
        "movups %xmm14, 128(%rsp)\n\tmovups %xmm15, 144(%rsp)\n\t"
        "movq %rsp, mp_saved_rsp(%rip)\n\t"
        "movq mp_loop_rsp(%rip), %rsp\n\t"
        "movq mp_loop_rbp(%rip), %rbp\n\t"
        "xorl %esi, %esi\n\txorl %ebx, %ebx\n\txorl %edi, %edi\n\txorl %r12d, %r12d\n\txorl %r14d, %r14d\n\t"
        "movq mp_state(%rip), %r13\n\t"
        "movq mp_count(%rip), %r15\n\t"
        "movq mp_seed(%rip), %rdx\n\tmovq mp_seed+8(%rip), %r8\n\tmovq mp_seed+16(%rip), %r9\n\tmovq mp_seed+24(%rip), %xmm0\n\t"
        "jmpq *mp_loop_entry(%rip)\n\t");
}
extern "C" __attribute__((naked)) void mp_leave() {
    asm volatile(
        "movq mp_saved_rsp(%rip), %rsp\n\t"
        "movups 0(%rsp), %xmm6\n\tmovups 16(%rsp), %xmm7\n\tmovups 32(%rsp), %xmm8\n\tmovups 48(%rsp), %xmm9\n\t"
        "movups 64(%rsp), %xmm10\n\tmovups 80(%rsp), %xmm11\n\tmovups 96(%rsp), %xmm12\n\tmovups 112(%rsp), %xmm13\n\t"
        "movups 128(%rsp), %xmm14\n\tmovups 144(%rsp), %xmm15\n\t"
        "addq $0xa8, %rsp\n\t"
        "popq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rdi\n\tpopq %rsi\n\tpopq %rbp\n\tpopq %rbx\n\t"
        "retq\n\t");
}
extern "C" void mp_enter();

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000;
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
// The global a rip-relative instruction of the micro update reads, by the instruction's offset.
static std::uint64_t global_at(std::uint32_t begin, std::uint32_t end) {
    for (const auto& e : micro.externals)
        if (e.offset >= begin && e.offset < end && e.kind == 2) return e.target;
    check(false, "the micro update reads the global the test names");
    return 0;
}

// ---- the world -----------------------------------------------------------------------------------------------------------
constexpr std::size_t fleet_size = 0x1400, ship_size = 0x100, model_alive = 0x13f0, ship_alive = 0xf0;
static std::mt19937_64 rng;
static unsigned char *fleet_table = nullptr, *fleet_slots = nullptr, *null_fleet = nullptr;
static unsigned char *ship_table = nullptr, *ship_slots = nullptr, *null_ship = nullptr;
static std::vector<unsigned char*> objects;
static void* fleet_vtable[16];
static void* ship_vtable[16];
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

// The fleet's alive question is asked of its +0x18 part; the ship's of the ship itself.
static bool stub_fleet_alive(const unsigned char* part) { return part[model_alive - 0x18] != 0; }
static bool stub_ship_alive(const unsigned char* ship) { return ship[ship_alive] != 0; }
static void stub_trap() { check(false, "a loop called an engine function the test did not provide"); }

// A block of `bytes` whose end is the end of a committed page followed by a page that faults on any access.
static unsigned char* at_page_end(std::size_t bytes) {
    const std::size_t pages = (bytes + 0xfff) / 0x1000 + 1;
    auto* block = static_cast<unsigned char*>(VirtualAlloc(nullptr, pages * 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(block != nullptr, "allocate a guarded block");
    DWORD old = 0;
    check(VirtualProtect(block + (pages - 1) * 0x1000, 0x1000, PAGE_NOACCESS, &old) != 0, "guard the page after the block");
    return block + (pages - 1) * 0x1000 - bytes;
}
static unsigned char* zeroed(std::size_t bytes) {
    auto* p = static_cast<unsigned char*>(std::calloc(1, bytes));
    check(p != nullptr, "allocate");
    objects.push_back(p);
    return p;
}

static unsigned char* new_fleet(std::uint32_t id) {
    unsigned char* f = zeroed(fleet_size);
    put<void*>(f + 0x18, fleet_vtable);
    put<std::uint32_t>(f + 0x30, id);
    f[model_alive] = pick(0, 9) != 0;                                     // one in ten is not alive: no call
    put<std::uint32_t>(f + 0x1268, pick(0, 9) ? 0u : 1u << 21);            // bit 21: the fleet is passed by
    const std::int32_t ships = pick(0, 3) ? static_cast<std::int32_t>(pick(1, 40)) : 0;
    put<std::int32_t>(f + 0x32c, ships);
    put<std::int32_t>(f + 0x1340, static_cast<std::int32_t>(pick(0, 10)));
    put<std::int32_t>(f + 0x134c, pick(0, 2) ? 0 : static_cast<std::int32_t>(pick(1, 50)));   // sometimes passed by
    put<unsigned char*>(f + 0x810, f);
    return f;
}
static unsigned char* new_ship(std::uint32_t id) {
    unsigned char* s = zeroed(ship_size);
    put<void*>(s, ship_vtable);
    put<std::uint32_t>(s + 0x18, id);
    s[ship_alive] = pick(0, 7) != 0;                                       // one in eight is dead: not pushed
    return s;
}

// An object table of `capacity` slots and, for `count` ids, the list that names them: some stale (the slot holds another
// generation), some past the table, some naming an empty slot.
struct Ids { std::uint32_t* ids = nullptr; std::size_t count = 0; };
static Ids fill_table(unsigned char* table, unsigned char*& slots, std::size_t count, bool fleets) {
    const std::uint32_t capacity = static_cast<std::uint32_t>(count + 8);
    slots = zeroed(static_cast<std::size_t>(capacity) * slot_size);
    put<unsigned char*>(table + table_slots, slots);
    put<std::uint32_t>(table + table_capacity, capacity);
    Ids out;
    out.count = count;
    out.ids = reinterpret_cast<std::uint32_t*>(at_page_end(count * 4));
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(i + 1), id = (1u << 24) | index;
        const int kind = static_cast<int>(pick(0, 19));
        if (kind == 0) { out.ids[i] = (5u << 24) | index; }                       // stale: the slot holds another generation
        else if (kind == 1) { out.ids[i] = (1u << 24) | (capacity + 3); continue; }   // past the table
        else if (kind == 2) { out.ids[i] = id; continue; }                           // an empty slot
        else out.ids[i] = id;
        put<unsigned char*>(slots + index * slot_size + slot_object, fleets ? new_fleet(id) : new_ship(id));
    }
    return out;
}
struct World { Ids fleets, ships; };
static World build_world(std::uint64_t seed, std::size_t fleet_count, std::size_t ship_count) {
    rng.seed(seed);
    for (unsigned char* p : objects) std::free(p);
    objects.clear();
    World w;
    w.fleets = fill_table(fleet_table, fleet_slots, fleet_count, true);
    w.ships = fill_table(ship_table, ship_slots, ship_count, false);
    put<std::uint32_t*>(image + L->fleet_list_global_rva, w.fleets.ids);
    put<unsigned char*>(image + L->fleet_table_global_rva, fleet_table);
    put<unsigned char*>(image + L->ship_table_global_rva, ship_table);
    return w;
}

// ---- running the loops -----------------------------------------------------------------------------------------------------
static unsigned char* loop_stack = nullptr;
static unsigned char* game_state = nullptr;
static std::vector<const unsigned char*> asked;
// Each ask is logged, then every argument register a relay must give back to the engine's routine is clobbered here,
// on the relay's C++ side: a relay that fails to restore one hands the routine another value, and the log shows it.
static void observe(const unsigned char* address) noexcept {
    try { asked.push_back(address); } catch (...) {}
    asm volatile("xorps %%xmm0, %%xmm0\n\txorps %%xmm1, %%xmm1\n\txorps %%xmm2, %%xmm2\n\txorps %%xmm3, %%xmm3\n\t"
                 "xorl %%ecx, %%ecx\n\txorl %%edx, %%edx\n\txorl %%r8d, %%r8d\n\txorl %%r9d, %%r9d\n\t"
                 ::: "xmm0", "xmm1", "xmm2", "xmm3", "rcx", "rdx", "r8", "r9", "memory");
}

// The log, and where each pass's engagement loop and alive list loop began in it (a loop may make no call).
struct Run { std::vector<std::uint64_t> log, engage_starts, alive_starts; };
static Run run_loops(const World& w, int passes) {
    Run run;
    mp_log_count = 0;
    std::memset(mp_log, 0, sizeof mp_log);
    for (int pass = 0; pass < passes; ++pass) {
        run.engage_starts.push_back(mp_log_count);
        // The engagement loop: rdi from rsi = 0, r15 the count, which the loop also stores at [rsp + 0x40].
        const std::uint64_t rsp = reinterpret_cast<std::uint64_t>(loop_stack) + (1u << 20) - 0x8000;
        std::memset(reinterpret_cast<void*>(rsp), 0, 0x800);
        mp_loop_rsp = rsp;
        mp_loop_rbp = rsp + 0x100;
        mp_count = w.fleets.count;
        mp_state = 0;
        mp_loop_entry = reinterpret_cast<std::uint64_t>(image + L->micro.rva + engage_entry);
        mp_enter();
        // The alive list loop: r13 the game state, whose ids and count it reads; rbp the frame it hands the ship in.
        put<std::uint32_t*>(game_state + state_ids, w.ships.ids);
        put<std::int32_t>(game_state + state_count, static_cast<std::int32_t>(w.ships.count));
        mp_state = reinterpret_cast<std::uint64_t>(game_state);
        mp_count = 0;
        run.alive_starts.push_back(mp_log_count);
        mp_loop_entry = reinterpret_cast<std::uint64_t>(image + L->micro.rva + alive_entry);
        mp_enter();
    }
    check(mp_log_count <= log_capacity, "the log holds every call");
    run.log.assign(mp_log, mp_log + 16 * mp_log_count);
    return run;
}

// A fault inside the fake image names its RVA; code in the fake image has no unwind data, so a vectored handler sees it.
static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx (data %#llx)\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at),
                 static_cast<unsigned long long>(info->ExceptionRecord->NumberParameters > 1 ? info->ExceptionRecord->ExceptionInformation[1] : 0));
    std::fflush(stderr);
    std::_Exit(1);
}

// The slot entry an id names (null past the table), and the object in it.
static const unsigned char* slot_entry(const unsigned char* slots, std::uint32_t capacity, std::uint32_t id) {
    const std::uint32_t index = id & slot_mask;
    return index < capacity ? slots + index * slot_size + slot_object : nullptr;
}
static const unsigned char* looked_up(const unsigned char* slots, std::uint32_t capacity, std::uint32_t id, std::size_t id_at,
                                      const unsigned char* none) {
    const unsigned char* entry = slot_entry(slots, capacity, id);
    const unsigned char* object = entry ? get<const unsigned char*>(entry) : nullptr;
    return object && get<std::uint32_t>(object + id_at) == id ? object : none;
}

// What the relays must have asked for, from the world and the engine's own call log (each call's fleet or ship gives its
// place in its list).
struct Expected { std::vector<const unsigned char*> asks; std::uint64_t engage_ahead = 0, alive_ahead = 0, missing = 0; };
static Expected expected_asks(const World& w, const Run& engine, int passes) {
    Expected out;
    const std::uint32_t fleet_capacity = get<std::uint32_t>(fleet_table + table_capacity);
    const std::uint32_t ship_capacity = get<std::uint32_t>(ship_table + table_capacity);
    std::size_t at = 0;
    const std::size_t calls = engine.log.size() / 16;
    const auto ask_slot = [&](const unsigned char* slots, std::uint32_t capacity, std::uint32_t id) {
        if (const unsigned char* entry = slot_entry(slots, capacity, id)) out.asks.push_back(entry);
    };
    check(engine.engage_starts.size() == static_cast<std::size_t>(passes) && engine.alive_starts.size() == engine.engage_starts.size(),
          "the run marks where each pass's loops began");
    for (int pass = 0; pass < passes; ++pass) {
        const std::size_t n = w.fleets.count;
        const std::size_t engage_end = engine.alive_starts[static_cast<std::size_t>(pass)];
        const std::size_t alive_end = pass + 1 < passes ? engine.engage_starts[static_cast<std::size_t>(pass) + 1] : calls;
        check(at == engine.engage_starts[static_cast<std::size_t>(pass)], "a pass's engagement calls start where its loop began");
        std::size_t index = 0;
        while (at < engage_end) {
            check(engine.log[16 * at + 7] == 1, "the engagement loop calls only the engagement update");
            const auto* fleet = reinterpret_cast<const unsigned char*>(engine.log[16 * at] - 0x798);
            while (index < n && looked_up(fleet_slots, fleet_capacity, w.fleets.ids[index], 0x30, null_fleet) != fleet) ++index;
            check(index < n, "each engagement call's fleet is a fleet of the list, in order");
            if (index + distance < n) {
                if (index == 0)
                    for (std::size_t k = distance; k < 2 * distance && k < n; ++k) ask_slot(fleet_slots, fleet_capacity, w.fleets.ids[k]);
                if (index + 2 * distance < n) ask_slot(fleet_slots, fleet_capacity, w.fleets.ids[index + 2 * distance]);
                const unsigned char* entry = slot_entry(fleet_slots, fleet_capacity, w.fleets.ids[index + distance]);
                const unsigned char* f = entry ? get<const unsigned char*>(entry) : nullptr;
                if (f) {
                    for (const std::size_t field : engage_fleet_fields) out.asks.push_back(f + field);
                    ++out.engage_ahead;
                } else {
                    ++out.missing;
                }
            }
            ++index;
            ++at;
        }
        const std::size_t m = w.ships.count;
        index = 0;
        while (at < alive_end) {
            check(engine.log[16 * at + 7] == 2, "the alive list loop calls only the push");
            const auto* ship = reinterpret_cast<const unsigned char*>(engine.log[16 * at + 8]);
            while (index < m && looked_up(ship_slots, ship_capacity, w.ships.ids[index], 0x18, null_ship) != ship) ++index;
            check(index < m, "each push's ship is a ship of the game state's list, in order");
            const std::size_t left = m - index;
            if (left > distance) {
                if (left > 2 * distance) ask_slot(ship_slots, ship_capacity, w.ships.ids[index + 2 * distance]);
                const unsigned char* entry = slot_entry(ship_slots, ship_capacity, w.ships.ids[index + distance]);
                const unsigned char* s = entry ? get<const unsigned char*>(entry) : nullptr;
                if (s) {
                    for (const std::size_t field : alive_ship_fields) out.asks.push_back(s + field);
                    ++out.alive_ahead;
                } else {
                    ++out.missing;
                }
            }
            ++index;
            ++at;
        }
    }
    check(at == calls, "every logged call is an engagement call or a push of its pass");
    return out;
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: micro_prefetch_test <build-id> <micro_prefetch.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::micro_prefetch)) != 0, "the build offers micro_prefetch");
    L = &build->micro_prefetch;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private micro prefetch fixture");
    char magic[8];
    std::uint32_t routine_count = 0, size = 0, externals = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTMPF01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == 1, "fixture header");
    check(std::fread(&micro.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
    micro.bytes.resize(size);
    check(std::fread(micro.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
    micro.externals.resize(externals);
    for (auto& e : micro.externals)
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
              "external");
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(micro.rva == L->micro.rva && smt::routine_matches(L->micro, micro.bytes.data(), micro.bytes.size()),
          "the fixture's routine is the build's micro update");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    loop_stack = static_cast<unsigned char*>(VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    game_state = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && loop_stack != nullptr && game_state != nullptr, "allocate the fake image and the loop's stack");
    std::memcpy(image + micro.rva, micro.bytes.data(), micro.bytes.size());
    check(smt::micro_prefetch_routines_match(image, *L), "the fake image holds the reviewed routine and calls");
    for (const std::uint64_t at : {L->micro.rva + 0x500, L->micro.rva + engage_entry + 3, L->engage_call + 1, L->alive_call + 2}) {
        image[at] ^= 0x5a;
        check(!smt::micro_prefetch_routines_match(image, *L), "a changed routine or call site is refused");
        image[at] ^= 0x5a;
    }
    {
        smt::MicroPrefetchLayout wrong = *L;
        wrong.alive_target += 0x10;
        check(!smt::micro_prefetch_routines_match(image, wrong), "a call to another target is refused");
        wrong = *L;
        wrong.engage_call = L->micro.rva + L->micro.size - 2;
        check(!smt::micro_prefetch_routines_match(image, wrong), "a call site past the routine is refused");
    }
    std::uint8_t engage_site[5], alive_site[5];
    std::memcpy(engage_site, image + L->engage_call, 5);
    std::memcpy(alive_site, image + L->alive_call, 5);

    // The two callees record; the loops' alive questions answer from the model; the loops' ends go back to the test.
    place_stub(L->engage_target, reinterpret_cast<const void*>(&mp_stub_engage));
    place_stub(L->alive_target, reinterpret_cast<const void*>(&mp_stub_push));
    for (auto& slot : fleet_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    for (auto& slot : ship_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    fleet_vtable[0x20 / 8] = reinterpret_cast<void*>(&stub_fleet_alive);
    ship_vtable[0x20 / 8] = reinterpret_cast<void*>(&stub_ship_alive);
    fleet_table = static_cast<unsigned char*>(std::calloc(1, 0x40));
    ship_table = static_cast<unsigned char*>(std::calloc(1, 0x40));
    null_fleet = static_cast<unsigned char*>(std::calloc(1, fleet_size));
    null_ship = static_cast<unsigned char*>(std::calloc(1, ship_size));
    check(fleet_table && ship_table && null_fleet && null_ship, "allocate the tables and stand-ins");
    put<void*>(null_fleet + 0x18, fleet_vtable);
    put<void*>(null_ship, ship_vtable);
    put<unsigned char*>(image + global_at(null_fleet_at, null_fleet_at + 7), null_fleet);
    put<unsigned char*>(image + global_at(null_ship_at, null_ship_at + 7), null_ship);
    check(global_at(list_object_at, list_object_at + 7) != 0, "the push's list is a global of the micro update");
    place_stub(L->micro.rva + engage_end, reinterpret_cast<const void*>(&mp_leave));
    place_stub(L->micro.rva + alive_end, reinterpret_cast<const void*>(&mp_leave));
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    // The relays, prepared and written as SMT_Initialize does; first the engine's own calls run.
    smt::configure_micro_prefetch(image, *L);
    smt::CallRedirect redirects[smt::micro_prefetch_sites];
    check(smt::prepare_micro_prefetch(image, *L, redirects) == smt::micro_prefetch_sites, "the two redirects are prepared");
    smt::set_micro_prefetch_observer(&observe);
    asked.reserve(1u << 20);

    const std::size_t sizes[] = {0, 1, distance - 1, distance, distance + 1, 2 * distance - 1, 2 * distance, 2 * distance + 1, 97, 600};
    std::uint64_t seed = 31;
    std::uint64_t total_ahead = 0, total_calls = 0;
    for (const std::size_t n : sizes) {
        for (const std::size_t ships : {n, 2 * n + 5}) {
            const int passes = 3;
            const World w = build_world(++seed, n, ships);
            asked.clear();
            smt::reset_micro_prefetch_for_tests();
            const Run engine = run_loops(w, passes);
            check(asked.empty() && smt::micro_prefetch_totals().engage_calls == 0, "the engine's own calls ask for nothing");
            check(smt::apply_call_redirects(redirects, smt::micro_prefetch_sites), "the calls are redirected");
            const Run relayed = run_loops(w, passes);
            check(smt::apply_call_redirects(redirects, smt::micro_prefetch_sites, true), "the calls are put back");
            check(!std::memcmp(image + L->engage_call, engage_site, 5) && !std::memcmp(image + L->alive_call, alive_site, 5),
                  "the sites hold their reviewed bytes again");

            check(engine.log.size() == relayed.log.size(), "the same number of calls through the relays");
            for (std::size_t k = 0; k < engine.log.size(); ++k)
                if (engine.log[k] != relayed.log[k]) {
                    static const char* what[16] = {"rcx", "rdx", "r8", "r9", "xmm0", "return address", "rsp", "routine", "pushed ship"};
                    std::fprintf(stderr, "call %zu: %s differs through the relay (%#llx, engine %#llx)\n", k / 16,
                                 what[k % 16] ? what[k % 16] : "unused", static_cast<unsigned long long>(relayed.log[k]),
                                 static_cast<unsigned long long>(engine.log[k]));
                    check(false, "a relayed call differs from the engine's");
                }
            const Expected want = expected_asks(w, engine, passes);
            check(asked == want.asks, "the relays ask for exactly the lines the feature names, in order");
            const smt::MicroPrefetchTotals t = smt::micro_prefetch_totals();
            std::uint64_t engages = 0, pushes = 0;
            for (std::size_t c = 0; c < engine.log.size() / 16; ++c) (engine.log[16 * c + 7] == 1 ? engages : pushes) += 1;
            check(t.engage_calls == engages && t.alive_calls == pushes, "every call went through its relay");
            check(t.engage_ahead == want.engage_ahead && t.alive_ahead == want.alive_ahead && t.missing == want.missing &&
                  t.ships_ahead == 0, "the counters name what was asked for");
            if (n >= 97) check(engages > 0 && pushes > 0 && t.engage_ahead > 0 && t.alive_ahead > 0 && t.missing > 0,
                               "a large world calls both routines, reads ahead and meets missing slots");
            total_ahead += t.engage_ahead + t.alive_ahead;
            total_calls += engages + pushes;
        }
    }
    smt::set_micro_prefetch_observer(nullptr);
    std::printf("micro_prefetch_test on %s: both loops through the relays equal the engine's own calls, registers, stack "
                "and pushed ships over %llu calls; %llu fleets and ships read ahead, exactly the named lines; nothing read "
                "past the lists\n", argv[1], static_cast<unsigned long long>(total_calls), static_cast<unsigned long long>(total_ahead));
    return 0;
}
