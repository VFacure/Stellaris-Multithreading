// Feature daily_ship_prefetch (second word, bit 41): the daily update's ship loop, extracted from the installed executable
// and run for real at its own RVA in a fake image, over a model world: a ship table, the loop's list of ship ids (stale,
// past the table and empty slots now and then, the list ending right before a page that faults), fleets in a fleet
// table (some stale for their ship), combat parts, and countries in a country table. A trampoline enters the loop with
// its registers and frame set and the loop's end jumps back. The ship update is a recording stub at its RVA: it logs the
// four argument registers, xmm0, its return address and its stack pointer, then leaves new values in rdx, r8, r9 and
// xmm0. Some ships are dead (the loop's destroy path runs its stubs), the frame call returns at once.
//
// The same world runs the loop with the engine's own call and through the relay (the call site redirected by the real
// preparation and writer). It fails unless:
//   - both runs log the same calls in the same order, with the same argument registers, xmm0, return address and stack
//     pointer (the observer zeroes every argument register on the relay's C++ side, so a relay that fails to restore one
//     changes the log);
//   - the relay asks for exactly the lines the feature names, in order, for the ships one to six places ahead (computed
//     here from the model on its own), and the counters say the same;
//   - nothing is read past the end of the list, for counts from 0 to past the stages;
//   - a changed routine, call site or target is refused, and the site holds its reviewed bytes again once restored.
// Usage: daily_ship_prefetch_test.exe <build-id> <daily_ship_prefetch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "daily_ship_prefetch.hpp"
#include "engine_layout.hpp"
#include <algorithm>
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
using namespace smt::daily_ship_prefetch_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };

static const smt::DailyShipPrefetchLayout* L = nullptr;
static const smt::ShipDailyLayout* D = nullptr;
static const smt::WeeklyAiLayout* W = nullptr;
static std::size_t fleet_flags = 0;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code day;

// The loop: its entry (esi and rdi from r15, the count in r12), and the instruction after it (also where a count that is
// not positive goes). The null ship's global by the offset of the instruction that reads it (tools/daily_ship_prefetch.py
// pins the lines).
constexpr std::uint32_t loop_entry = 0x292a, loop_after = 0x2a29, null_ship_at = 0x297d;

// ---- the log the recording stub writes, and the trampoline's state ----------------------------------------------------
constexpr std::uint64_t log_capacity = 1u << 15;
extern "C" {
alignas(64) std::uint64_t ds_log[16 * log_capacity];
std::uint64_t ds_log_count = 0;
std::uint64_t ds_log_capacity = log_capacity;
std::uint64_t ds_saved_rsp = 0, ds_loop_rsp = 0, ds_loop_rbp = 0, ds_loop_entry = 0, ds_count = 0, ds_r14 = 0;
std::uint64_t ds_seed[4] = {0x1111, 0x2222, 0x3333, 0x4444};
}
extern "C" __attribute__((naked)) void ds_stub_ship() {
    asm volatile(
        "movq ds_log_count(%rip), %rax\n\t"
        "cmpq ds_log_capacity(%rip), %rax\n\t"
        "jae 1f\n\t"
        "shlq $7, %rax\n\t"
        "leaq ds_log(%rip), %r10\n\t"
        "addq %r10, %rax\n\t"
        "movq %rcx, 0(%rax)\n\t"
        "movq %rdx, 8(%rax)\n\t"
        "movq %r8, 16(%rax)\n\t"
        "movq %r9, 24(%rax)\n\t"
        "movq %xmm0, 32(%rax)\n\t"
        "movq (%rsp), %r10\n\t"
        "movq %r10, 40(%rax)\n\t"
        "movq %rsp, 48(%rax)\n\t"
        "1:\n\t"
        "incq ds_log_count(%rip)\n\t"
        "movabsq $0x9e3779b97f4a7c15, %r10\n\t"
        "movq ds_log_count(%rip), %rdx\n\t"
        "imulq %r10, %rdx\n\t"
        "leaq 1(%rdx), %r8\n\t"
        "leaq 2(%rdx), %r9\n\t"
        "leaq 3(%rdx), %rax\n\t"
        "movq %rax, %xmm0\n\t"
        "ret\n\t");
}
extern "C" __attribute__((naked)) void ds_enter() {
    asm volatile(
        "pushq %rbx\n\tpushq %rbp\n\tpushq %rsi\n\tpushq %rdi\n\tpushq %r12\n\tpushq %r13\n\tpushq %r14\n\tpushq %r15\n\t"
        "subq $0xa8, %rsp\n\t"
        "movups %xmm6, 0(%rsp)\n\tmovups %xmm7, 16(%rsp)\n\tmovups %xmm8, 32(%rsp)\n\tmovups %xmm9, 48(%rsp)\n\t"
        "movups %xmm10, 64(%rsp)\n\tmovups %xmm11, 80(%rsp)\n\tmovups %xmm12, 96(%rsp)\n\tmovups %xmm13, 112(%rsp)\n\t"
        "movups %xmm14, 128(%rsp)\n\tmovups %xmm15, 144(%rsp)\n\t"
        "movq %rsp, ds_saved_rsp(%rip)\n\t"
        "movq ds_loop_rsp(%rip), %rsp\n\t"
        "movq ds_loop_rbp(%rip), %rbp\n\t"
        "xorl %esi, %esi\n\txorl %ebx, %ebx\n\txorl %edi, %edi\n\txorl %r13d, %r13d\n\txorl %r15d, %r15d\n\t"
        "movq ds_r14(%rip), %r14\n\t"
        "movq ds_count(%rip), %r12\n\t"
        "movq ds_seed(%rip), %rdx\n\tmovq ds_seed+8(%rip), %r8\n\tmovq ds_seed+16(%rip), %r9\n\tmovq ds_seed+24(%rip), %xmm0\n\t"
        "jmpq *ds_loop_entry(%rip)\n\t");
}
extern "C" __attribute__((naked)) void ds_leave() {
    asm volatile(
        "movq ds_saved_rsp(%rip), %rsp\n\t"
        "movups 0(%rsp), %xmm6\n\tmovups 16(%rsp), %xmm7\n\tmovups 32(%rsp), %xmm8\n\tmovups 48(%rsp), %xmm9\n\t"
        "movups 64(%rsp), %xmm10\n\tmovups 80(%rsp), %xmm11\n\tmovups 96(%rsp), %xmm12\n\tmovups 112(%rsp), %xmm13\n\t"
        "movups 128(%rsp), %xmm14\n\tmovups 144(%rsp), %xmm15\n\t"
        "addq $0xa8, %rsp\n\t"
        "popq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rdi\n\tpopq %rsi\n\tpopq %rbp\n\tpopq %rbx\n\t"
        "retq\n\t");
}
extern "C" void ds_enter();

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
static std::uint64_t global_at(std::uint32_t begin, std::uint32_t end) {
    for (const auto& e : day.externals)
        if (e.offset >= begin && e.offset < end && e.kind == 2) return e.target;
    check(false, "the daily update reads the global the test names");
    return 0;
}

// ---- the world ----------------------------------------------------------------------------------------------------------
static std::mt19937_64 rng;
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }
static std::vector<unsigned char*> objects;
static unsigned char* zeroed(std::size_t bytes) {
    auto* p = static_cast<unsigned char*>(std::calloc(1, bytes));
    check(p != nullptr, "allocate");
    objects.push_back(p);
    return p;
}
static std::size_t ship_bytes = 0, fleet_bytes = 0, country_bytes = 0;
constexpr std::size_t ship_alive = 0x30, part_dead = 0x48;   // the model's answers to the two virtual questions
static void* ship_vtable[16];
static void* part_vtable[0x320 / 8 + 1];
static bool stub_ship_alive(const unsigned char* ship) { return ship[ship_alive] != 0; }
static bool stub_part_dead(const unsigned char* part) { return part[part_dead - 0x40] != 0; }
static void stub_trap() { check(false, "the loop called an engine function the test did not provide"); }
static void stub_nothing() {}
static std::int32_t scratch_int = 0;
static void* stub_scratch(void*, void*) { return &scratch_int; }
static bool stub_skip(void*, void*) { return true; }   // the destroy path ends at its first test

static unsigned char *ship_table = nullptr, *null_ship = nullptr, *fleet_registry = nullptr, *country_registry = nullptr;
static unsigned char* frame_object = nullptr;

static unsigned char* at_page_end(std::size_t bytes) {
    const std::size_t pages = (bytes + 0xfff) / 0x1000 + 1;
    auto* block = static_cast<unsigned char*>(VirtualAlloc(nullptr, pages * 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(block != nullptr, "allocate a guarded block");
    DWORD old = 0;
    check(VirtualProtect(block + (pages - 1) * 0x1000, 0x1000, PAGE_NOACCESS, &old) != 0, "guard the page after the block");
    return block + (pages - 1) * 0x1000 - bytes;
}
// A registry of `capacity` entries as the engine's object tables are read by the feature's layouts.
static unsigned char* new_registry(std::uint32_t capacity, std::size_t entries_at, std::size_t count_at, std::size_t stride) {
    unsigned char* r = zeroed(0x100);
    put<unsigned char*>(r + entries_at, zeroed(static_cast<std::size_t>(capacity) * stride + 0x10));
    put<std::uint32_t>(r + count_at, capacity);
    return r;
}
static void place(unsigned char* registry, std::uint32_t id, unsigned char* object) {
    unsigned char* entries = get<unsigned char*>(registry + W->registry_entries_offset);
    put<unsigned char*>(entries + (id & slot_mask) * W->registry_entry_stride + W->registry_entry_object_offset, object);
}

struct World { std::uint32_t* ids = nullptr; std::size_t count = 0; };
static World build_world(std::uint64_t seed, std::size_t count) {
    rng.seed(seed);
    for (unsigned char* p : objects) std::free(p);
    objects.clear();
    const std::uint32_t countries = 12, fleets = static_cast<std::uint32_t>(count / 3 + 4);
    country_registry = new_registry(countries + 2, W->registry_entries_offset, W->registry_count_offset, W->registry_entry_stride);
    fleet_registry = new_registry(fleets + 2, W->registry_entries_offset, W->registry_count_offset, W->registry_entry_stride);
    put<unsigned char*>(image + W->country_registry_global_rva, country_registry);
    put<unsigned char*>(image + D->fleet_registry_rva, fleet_registry);
    std::vector<std::uint32_t> country_ids, fleet_ids;
    for (std::uint32_t c = 1; c <= countries; ++c) {
        const std::uint32_t id = (1u << 24) | c;
        unsigned char* country = zeroed(country_bytes);
        put<std::uint32_t>(country + W->country_id_offset, pick(0, 9) ? id : (7u << 24) | c);   // now and then stale
        place(country_registry, id, country);
        country_ids.push_back(pick(0, 15) ? id : (1u << 24) | (countries + 5));               // now and then past the table
    }
    for (std::uint32_t f = 1; f <= fleets; ++f) {
        const std::uint32_t id = (1u << 24) | f;
        unsigned char* fleet = zeroed(fleet_bytes);
        put<std::uint32_t>(fleet + D->fleet_id, id);
        put<std::uint32_t>(fleet + D->fleet_owner_id, country_ids[static_cast<std::size_t>(pick(0, countries - 1))]);
        if (pick(0, 2)) {
            unsigned char* combat = zeroed(D->combat_count + 64);
            put<unsigned char*>(fleet + D->fleet_combat, combat);
        }
        if (f % 9) place(fleet_registry, id, fleet);   // every ninth fleet's slot stays empty
        fleet_ids.push_back(pick(0, 11) ? id : (3u << 24) | f);   // now and then a ship names a stale fleet id
    }
    const std::uint32_t capacity = static_cast<std::uint32_t>(count + 8);
    unsigned char* slots = zeroed(static_cast<std::size_t>(capacity) * slot_size);
    put<unsigned char*>(ship_table + table_slots, slots);
    put<std::uint32_t>(ship_table + table_capacity, capacity);
    World w;
    w.count = count;
    w.ids = reinterpret_cast<std::uint32_t*>(at_page_end(count * 4));
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(i + 1), id = (1u << 24) | index;
        const int kind = static_cast<int>(pick(0, 19));
        if (kind == 1) { w.ids[i] = (1u << 24) | (capacity + 3); continue; }   // past the table
        if (kind == 2) { w.ids[i] = id; continue; }                           // an empty slot
        w.ids[i] = kind == 0 ? (5u << 24) | index : id;                       // stale: the slot holds another generation
        unsigned char* ship = zeroed(ship_bytes);
        put<void*>(ship, ship_vtable);
        put<void*>(ship + 0x40, part_vtable);
        put<std::uint32_t>(ship + ship_id, id);
        ship[ship_alive] = pick(0, 9) != 0;
        ship[part_dead] = pick(0, 14) == 0;
        put<std::uint32_t>(ship + D->ship_fleet_id, fleet_ids[static_cast<std::size_t>(pick(0, fleets - 1))]);
        put<unsigned char*>(slots + index * slot_size + slot_object, ship);
    }
    return w;
}

// ---- running the loop ------------------------------------------------------------------------------------------------------
static unsigned char* loop_stack = nullptr;
static std::vector<const unsigned char*> asked;
static void observe(const unsigned char* address) noexcept {
    try { asked.push_back(address); } catch (...) {}
    asm volatile("xorps %%xmm0, %%xmm0\n\txorps %%xmm1, %%xmm1\n\txorps %%xmm2, %%xmm2\n\txorps %%xmm3, %%xmm3\n\t"
                 "xorl %%ecx, %%ecx\n\txorl %%edx, %%edx\n\txorl %%r8d, %%r8d\n\txorl %%r9d, %%r9d\n\t"
                 ::: "xmm0", "xmm1", "xmm2", "xmm3", "rcx", "rdx", "r8", "r9", "memory");
}
static std::vector<std::uint64_t> run_loop(const World& w, int passes) {
    ds_log_count = 0;
    std::memset(ds_log, 0, sizeof ds_log);
    for (int pass = 0; pass < passes; ++pass) {
        const std::uint64_t rsp = reinterpret_cast<std::uint64_t>(loop_stack) + (1u << 20) - 0x8000;
        std::memset(reinterpret_cast<void*>(rsp), 0, 0x1000);
        ds_loop_rsp = rsp;
        ds_loop_rbp = rsp + 0x100;
        put<std::uint32_t*>(reinterpret_cast<unsigned char*>(ds_loop_rbp + list_in_frame), w.ids);
        ds_count = w.count;
        ds_r14 = reinterpret_cast<std::uint64_t>(frame_object);
        ds_loop_entry = reinterpret_cast<std::uint64_t>(image + L->day.rva + loop_entry);
        ds_enter();
    }
    check(ds_log_count <= log_capacity, "the log holds every call");
    return std::vector<std::uint64_t>(ds_log, ds_log + 16 * ds_log_count);
}

// ---- what the relay must ask for, from the model alone ----------------------------------------------------------------------
static const unsigned char* table_object(const unsigned char* registry, std::uint32_t id) {
    if ((id & slot_mask) >= get<std::uint32_t>(registry + W->registry_count_offset)) return nullptr;
    const unsigned char* entries = get<const unsigned char*>(registry + W->registry_entries_offset);
    return get<const unsigned char*>(entries + (id & slot_mask) * W->registry_entry_stride + W->registry_entry_object_offset);
}
static const unsigned char* table_slot(const unsigned char* registry, std::uint32_t id) {
    if ((id & slot_mask) >= get<std::uint32_t>(registry + W->registry_count_offset)) return nullptr;
    return get<const unsigned char*>(registry + W->registry_entries_offset) + (id & slot_mask) * W->registry_entry_stride +
           W->registry_entry_object_offset;
}
static const unsigned char* ship_slot(std::uint32_t id) {
    const std::uint32_t capacity = get<std::uint32_t>(ship_table + table_capacity);
    return (id & slot_mask) < capacity ? get<const unsigned char*>(ship_table + table_slots) + (id & slot_mask) * slot_size + slot_object : nullptr;
}
static const unsigned char* line(const unsigned char* object, std::size_t offset) {
    return reinterpret_cast<const unsigned char*>((reinterpret_cast<std::uintptr_t>(object) + offset) & ~std::uintptr_t{63});
}
static void add_lines(std::vector<const unsigned char*>& out, const unsigned char* object, std::initializer_list<std::size_t> offsets) {
    std::vector<const unsigned char*> seen;
    for (std::size_t o : offsets) {
        const unsigned char* l = line(object, o);
        if (std::find(seen.begin(), seen.end(), l) == seen.end()) { seen.push_back(l); out.push_back(l); }
    }
}
struct Expected { std::vector<const unsigned char*> asks; std::uint64_t ships = 0, fleets = 0, countries = 0; };
static Expected expected_asks(const World& w, std::size_t calls_per_pass, int passes) {
    Expected out;
    // The relay is called for each listed ship the loop finds alive, at that ship's place: the log names the ship.
    std::vector<std::size_t> places;
    const std::size_t n = w.count;
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char* slot = ship_slot(w.ids[i]);
        const unsigned char* ship = slot ? get<const unsigned char*>(slot) : nullptr;
        const unsigned char* resolved = ship && get<std::uint32_t>(ship + ship_id) == w.ids[i] ? ship : null_ship;
        if (resolved[ship_alive]) places.push_back(i);
    }
    check(places.size() == calls_per_pass, "the loop calls the ship update for each listed ship found alive");
    const auto ship_at = [&](std::size_t k) -> const unsigned char* {
        const unsigned char* slot = ship_slot(w.ids[k]);
        return slot ? get<const unsigned char*>(slot) : nullptr;
    };
    const auto fleet_of = [&](const unsigned char* ship) -> const unsigned char* {
        if (!ship) return nullptr;
        const std::uint32_t fid = get<std::uint32_t>(ship + D->ship_fleet_id);
        const unsigned char* fleet = table_object(fleet_registry, fid);
        return fleet && get<std::uint32_t>(fleet + D->fleet_id) == fid ? fleet : nullptr;
    };
    for (int pass = 0; pass < passes; ++pass)
        for (const std::size_t i : places) {
            const std::size_t left = n - i;
            if (left > 6)
                if (const unsigned char* slot = ship_slot(w.ids[i + 6])) out.asks.push_back(slot);
            if (left > 5)
                if (const unsigned char* ship = ship_at(i + 5)) { add_lines(out.asks, ship, {ship_flags, D->ship_fleet_id}); ++out.ships; }
            if (left > 4)
                if (const unsigned char* ship = ship_at(i + 4))
                    if (const unsigned char* slot = table_slot(fleet_registry, get<std::uint32_t>(ship + D->ship_fleet_id))) out.asks.push_back(slot);
            if (left > 3)
                if (const unsigned char* fleet = fleet_of(ship_at(i + 3))) {
                    add_lines(out.asks, fleet, {D->fleet_id, D->fleet_owner_id, fleet_flags, D->fleet_combat, D->fleet_combat_flag});
                    ++out.fleets;
                }
            if (left > 2)
                if (const unsigned char* fleet = fleet_of(ship_at(i + 2))) {
                    if (const unsigned char* combat = get<const unsigned char*>(fleet + D->fleet_combat)) out.asks.push_back(combat + D->combat_count);
                    if (const unsigned char* slot = table_slot(country_registry, get<std::uint32_t>(fleet + D->fleet_owner_id))) out.asks.push_back(slot);
                }
            if (left > 1)
                if (const unsigned char* fleet = fleet_of(ship_at(i + 1))) {
                    const std::uint32_t owner = get<std::uint32_t>(fleet + D->fleet_owner_id);
                    const unsigned char* country = table_object(country_registry, owner);
                    if (country && get<std::uint32_t>(country + W->country_id_offset) == owner) {
                        out.asks.push_back(country + W->country_id_offset);
                        ++out.countries;
                    }
                }
        }
    return out;
}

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

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: daily_ship_prefetch_test <build-id> <daily_ship_prefetch.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::daily_ship_prefetch)) != 0, "the build offers daily_ship_prefetch");
    L = &build->daily_ship_prefetch;
    D = &build->ship_daily;
    W = &build->weekly_ai;
    fleet_flags = build->fleet_hibernate.fleet_flags;
    image_size = build->image_size;
    ship_bytes = std::max<std::size_t>({ship_flags, D->ship_fleet_id, part_dead}) + 0x80;
    fleet_bytes = std::max<std::size_t>({D->fleet_id, D->fleet_owner_id, fleet_flags, D->fleet_combat, D->fleet_combat_flag}) + 0x80;
    country_bytes = W->country_id_offset + 0x80;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private daily ship prefetch fixture");
    char magic[8];
    std::uint32_t routine_count = 0, size = 0, externals = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTDSP01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == 1, "fixture header");
    check(std::fread(&day.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
    day.bytes.resize(size);
    check(std::fread(day.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
    day.externals.resize(externals);
    for (auto& e : day.externals)
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
              "external");
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(day.rva == L->day.rva && smt::routine_matches(L->day, day.bytes.data(), day.bytes.size()),
          "the fixture's routine is the build's daily update");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    loop_stack = static_cast<unsigned char*>(VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && loop_stack != nullptr, "allocate the fake image and the loop's stack");
    std::memcpy(image + day.rva, day.bytes.data(), day.bytes.size());
    check(smt::daily_ship_prefetch_routines_match(image, *L), "the fake image holds the reviewed routine and call");
    for (const std::uint64_t at : {L->day.rva + 0x500, L->day.rva + loop_entry + 3, L->ship_call + 1}) {
        image[at] ^= 0x5a;
        check(!smt::daily_ship_prefetch_routines_match(image, *L), "a changed routine or call site is refused");
        image[at] ^= 0x5a;
    }
    {
        smt::DailyShipPrefetchLayout wrong = *L;
        wrong.ship_target += 0x10;
        check(!smt::daily_ship_prefetch_routines_match(image, wrong), "a call to another target is refused");
        wrong = *L;
        wrong.ship_call = L->day.rva + L->day.size - 2;
        check(!smt::daily_ship_prefetch_routines_match(image, wrong), "a call site past the routine is refused");
    }
    std::uint8_t site[5];
    std::memcpy(site, image + L->ship_call, 5);

    // The loop's calls: the ship update records; the destroy path's first test ends it; the frame call returns; the
    // ship's and its part's questions answer from the model. Anything else traps. The loop's end goes back to the test.
    std::vector<std::uint64_t> stubbed;
    std::uint64_t first_destroy = 0, second_destroy = 0, test_destroy = 0;
    std::vector<std::pair<std::uint32_t, std::uint64_t>> calls;
    for (const auto& e : day.externals)
        if (e.kind == 0 && e.offset >= loop_entry && e.offset < loop_after) calls.emplace_back(e.offset, e.target);
    std::sort(calls.begin(), calls.end());
    // In order after the ship update: the destroy path's lookup, its key, its test, (its second lookup, its remove, its
    // erase), the frame call.
    std::vector<std::uint64_t> after;
    for (const auto& [offset, target] : calls)
        if (offset > L->ship_call - L->day.rva) after.push_back(target);
    check(after.size() >= 4, "the destroy path's calls and the frame call follow the ship update");
    first_destroy = after[0]; second_destroy = after[1]; test_destroy = after[2];
    const std::uint64_t frame_call = after.back();
    for (const auto& [offset, target] : calls) {
        if (std::find(stubbed.begin(), stubbed.end(), target) != stubbed.end()) continue;
        stubbed.push_back(target);
        const void* function = reinterpret_cast<const void*>(&stub_trap);
        if (target == L->ship_target) function = reinterpret_cast<const void*>(&ds_stub_ship);
        else if (target == first_destroy) function = reinterpret_cast<const void*>(&stub_scratch);
        else if (target == second_destroy) function = reinterpret_cast<const void*>(&stub_scratch);
        else if (target == test_destroy) function = reinterpret_cast<const void*>(&stub_skip);
        else if (target == frame_call) function = reinterpret_cast<const void*>(&stub_nothing);
        place_stub(target, function);
    }
    for (auto& s : ship_vtable) s = reinterpret_cast<void*>(&stub_trap);
    for (auto& s : part_vtable) s = reinterpret_cast<void*>(&stub_trap);
    ship_vtable[0x20 / 8] = reinterpret_cast<void*>(&stub_ship_alive);
    part_vtable[object_slot(0x318) / 8] = reinterpret_cast<void*>(&stub_part_dead);
    ship_table = static_cast<unsigned char*>(std::calloc(1, 0x40));
    null_ship = static_cast<unsigned char*>(std::calloc(1, 0x2000));
    frame_object = static_cast<unsigned char*>(std::calloc(1, 0x1000));
    check(ship_table && null_ship && frame_object, "allocate the ship table and stand-ins");
    put<void*>(null_ship, ship_vtable);
    put<void*>(null_ship + 0x40, part_vtable);
    put<unsigned char*>(image + L->ship_table_global_rva, ship_table);
    put<unsigned char*>(image + global_at(null_ship_at, null_ship_at + 7), null_ship);
    place_stub(L->day.rva + loop_after, reinterpret_cast<const void*>(&ds_leave));
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    smt::configure_daily_ship_prefetch(image, *L, *D, *W, fleet_flags);
    smt::CallRedirect redirect[smt::daily_ship_prefetch_sites];
    check(smt::prepare_daily_ship_prefetch(image, *L, redirect) == smt::daily_ship_prefetch_sites, "the redirect is prepared");
    smt::set_daily_ship_prefetch_observer(&observe);
    asked.reserve(1u << 20);

    const std::size_t sizes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 13, 97, 600};
    std::uint64_t seed = 41, total_asked = 0, total_calls = 0;
    for (const std::size_t n : sizes) {
        const int passes = 2;
        const World w = build_world(++seed, n);
        asked.clear();
        smt::reset_daily_ship_prefetch_for_tests();
        const std::vector<std::uint64_t> engine = run_loop(w, passes);
        check(asked.empty() && smt::daily_ship_prefetch_totals().calls == 0, "the engine's own call asks for nothing");
        check(smt::apply_call_redirects(redirect, smt::daily_ship_prefetch_sites), "the call is redirected");
        const std::vector<std::uint64_t> relayed = run_loop(w, passes);
        check(smt::apply_call_redirects(redirect, smt::daily_ship_prefetch_sites, true), "the call is put back");
        check(!std::memcmp(image + L->ship_call, site, 5), "the site holds its reviewed bytes again");
        check(engine == relayed, "through the relay every call is the engine's: registers, xmm0, return address, stack");
        const std::size_t calls = engine.size() / 16;
        const Expected want = expected_asks(w, calls / passes, passes);
        check(asked == want.asks, "the relay asks for exactly the named lines of the ships ahead, in order");
        const smt::DailyShipPrefetchTotals t = smt::daily_ship_prefetch_totals();
        check(t.calls == calls && t.ships == want.ships && t.fleets == want.fleets && t.countries == want.countries,
              "the counters name what was asked for");
        if (n >= 97) check(t.ships > 0 && t.fleets > 0 && t.countries > 0 && t.missing > 0,
                           "a large world reads ships, fleets and countries ahead and meets missing ones");
        total_asked += asked.size();
        total_calls += calls;
    }
    smt::set_daily_ship_prefetch_observer(nullptr);
    std::printf("daily_ship_prefetch_test on %s: the ship loop through the relay equals the engine's own calls, registers and "
                "stack over %llu calls; %llu lines asked for, exactly the named ones; nothing read past the list\n", argv[1],
                static_cast<unsigned long long>(total_calls), static_cast<unsigned long long>(total_asked));
    return 0;
}
