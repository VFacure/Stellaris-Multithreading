// Feature combat_map_lean (second word, bit 40): the micro update's fifth fleet loop and the map's lookup, extracted from
// the installed executable and run for real at their own RVAs in a fake image, over a model world: a fleet table, the
// micro update's fleet list, and the map of fleet id -> combat participants built at the map's own global through the
// real combat_skip_empty hook (its lean path) and a model of the engine's insert (Robin Hood probing on the lookup's own
// FNV-1a hash, slots of 0xc0 bytes). Fleets in combat have participants (seven arrays and a tag), the rest none; ids are
// stale, past the table or of an empty slot now and then. A trampoline enters the loop with its frame and the loop's end
// jumps back. The copies the loop makes are model copies (each array allocated and filled), the frees free them; the
// strike craft update records nothing and clobbers the argument registers; the missile update records its fleet and a
// digest of the participants set it is handed (every array's count and elements, and the tag).
//
// Each world runs the loop three times with the engine's own calls and three times through the feature's redirects
// (prepared and written as SMT_Initialize does). It fails unless:
//   - both runs record the same missile updates, in the same order, with the same digests;
//   - every lookup is counted once: answered "absent" with no probe, handed on without a copy, or engine-checked (the
//     first 64, then one in 64), and fleets with no entry are answered without a probe once past the checked ones;
//   - a record that misses a key (an entry put in the map behind the hook) is caught by an engine-checked lookup and ends
//     the feature, with its line; while the map has not been seen empty since the start, and after an insert on another
//     thread, no lookup is answered from the record, and the loop's results are still the engine's;
//   - the hook's lean path skips an empty set exactly when no id of its index was passed since the map was emptied;
//   - a changed routine, call site or target is refused, and the sites hold their reviewed bytes again once restored.
// Usage: combat_map_lean_test.exe <build-id> <combat_map_lean.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "combat_map_lean.hpp"
#include "combat_skip_empty.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::combat_map_lean_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };

static const smt::CombatMapLeanLayout* L = nullptr;
static const smt::CombatSkipEmptyLayout* S = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code micro, lookup;

// The fifth loop: its entry (r15 from rsi, the count from [rsp + 0x40]), the instruction after it and the exit taken when
// the count is not positive (tools/combat_map_lean.py pins the lines between).
constexpr std::uint32_t loop_entry = 0xa7a, loop_after = 0xfa0, loop_none = 0xfa7;
// Where the empty set's path begins, and the strike craft update's call, as offsets in the micro update.
constexpr std::uint32_t empty_path = 0xca0, strike_at = 0xd83;
// The loop's globals by the offset of the instruction that reads them: the fleet table, the fleet list, the null fleet.
constexpr std::uint32_t fleet_table_at = 0xa92, fleet_list_at = 0xa9e, null_fleet_at = 0xacf;
// The participants set: seven arrays of 0x18 bytes (vtable, data, capacity, count), five of 4-byte and two of 64-byte
// elements, then a 16-bit tag.
constexpr std::size_t value_size = 0xb0, array_stride = 0x18, array_data = 0x8, array_capacity = 0x10, array_count = 0x14;
constexpr std::size_t tag_at = 0xa8;
constexpr std::size_t element_size[7] = {4, 4, 4, 4, 4, 64, 64};

// ---- the trampoline ------------------------------------------------------------------------------------------------------
extern "C" {
std::uint64_t cm_saved_rsp = 0, cm_loop_rsp = 0, cm_loop_rbp = 0, cm_loop_entry = 0;
}
extern "C" __attribute__((naked)) void cm_enter() {
    asm volatile(
        "pushq %rbx\n\tpushq %rbp\n\tpushq %rsi\n\tpushq %rdi\n\tpushq %r12\n\tpushq %r13\n\tpushq %r14\n\tpushq %r15\n\t"
        "subq $0xa8, %rsp\n\t"
        "movups %xmm6, 0(%rsp)\n\tmovups %xmm7, 16(%rsp)\n\tmovups %xmm8, 32(%rsp)\n\tmovups %xmm9, 48(%rsp)\n\t"
        "movups %xmm10, 64(%rsp)\n\tmovups %xmm11, 80(%rsp)\n\tmovups %xmm12, 96(%rsp)\n\tmovups %xmm13, 112(%rsp)\n\t"
        "movups %xmm14, 128(%rsp)\n\tmovups %xmm15, 144(%rsp)\n\t"
        "movq %rsp, cm_saved_rsp(%rip)\n\t"
        "movq cm_loop_rsp(%rip), %rsp\n\t"
        "movq cm_loop_rbp(%rip), %rbp\n\t"
        "xorl %esi, %esi\n\txorl %ebx, %ebx\n\txorl %edi, %edi\n\txorl %r12d, %r12d\n\txorl %r13d, %r13d\n\txorl %r14d, %r14d\n\t"
        "xorl %r15d, %r15d\n\t"
        "jmpq *cm_loop_entry(%rip)\n\t");
}
extern "C" __attribute__((naked)) void cm_leave() {
    asm volatile(
        "movq cm_saved_rsp(%rip), %rsp\n\t"
        "movups 0(%rsp), %xmm6\n\tmovups 16(%rsp), %xmm7\n\tmovups 32(%rsp), %xmm8\n\tmovups 48(%rsp), %xmm9\n\t"
        "movups 64(%rsp), %xmm10\n\tmovups 80(%rsp), %xmm11\n\tmovups 96(%rsp), %xmm12\n\tmovups 112(%rsp), %xmm13\n\t"
        "movups 128(%rsp), %xmm14\n\tmovups 144(%rsp), %xmm15\n\t"
        "addq $0xa8, %rsp\n\t"
        "popq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rdi\n\tpopq %rsi\n\tpopq %rbp\n\tpopq %rbx\n\t"
        "retq\n\t");
}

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
    for (const auto& e : micro.externals)
        if (e.offset >= begin && e.offset < end && e.kind == 2) return e.target;
    check(false, "the micro update reads the global the test names");
    return 0;
}

// ---- the model's callees ---------------------------------------------------------------------------------------------------
// The loop's copy of one array: (this, 0, source data, source count). Allocates and fills it, as the engine's copy does.
static int live_copies = 0;
static void* copy_array(unsigned char* self, std::uint64_t, const unsigned char* data, std::int32_t count, std::size_t element) {
    unsigned char* p = nullptr;
    if (count > 0) {
        p = static_cast<unsigned char*>(std::malloc(static_cast<std::size_t>(count) * element));
        check(p != nullptr, "allocate a copy");
        std::memcpy(p, data, static_cast<std::size_t>(count) * element);
        ++live_copies;
    }
    put<unsigned char*>(self + array_data, p);
    put<std::int32_t>(self + array_capacity, count);
    put<std::int32_t>(self + array_count, count);
    return self;
}
static void* copy_small(unsigned char* self, std::uint64_t z, const unsigned char* d, std::int32_t n) { return copy_array(self, z, d, n, 4); }
static void* copy_large(unsigned char* self, std::uint64_t z, const unsigned char* d, std::int32_t n) { return copy_array(self, z, d, n, 64); }
static void free_copy(void* p) { std::free(p); --live_copies; }
// The strike craft update: nothing, but every argument register comes back changed.
static void strike_update(void*) {
    asm volatile("xorps %%xmm0, %%xmm0\n\txorps %%xmm1, %%xmm1\n\txorl %%ecx, %%ecx\n\tmovl $0x5a5a, %%edx\n\txorl %%r8d, %%r8d\n\t"
                 "xorl %%r9d, %%r9d" ::: "xmm0", "xmm1", "rcx", "rdx", "r8", "r9", "memory");
}
// The missile update: the fleet (its missile list is at +0x910) and a digest of the set.
struct Missile { const unsigned char* fleet; std::uint64_t digest; std::int32_t total; };
static std::vector<Missile> missiles;
static std::uint64_t digest_of(const unsigned char* set, std::int32_t& total) {
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&](const void* p, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) { h ^= static_cast<const unsigned char*>(p)[i]; h *= 1099511628211ull; }
    };
    total = 0;
    for (int a = 0; a < 7; ++a) {
        const unsigned char* array = set + a * array_stride;
        const std::int32_t count = get<std::int32_t>(array + array_count);
        const unsigned char* data = get<const unsigned char*>(array + array_data);
        mix(&count, 4);
        if (count > 0) { check(data != nullptr, "a set's array with a count has data"); mix(data, static_cast<std::size_t>(count) * element_size[a]); }
        total += count;
    }
    mix(set + tag_at, 2);
    return h;
}
static void missile_update(unsigned char* list, const unsigned char* set) {
    std::int32_t total = 0;
    const std::uint64_t d = digest_of(set, total);
    missiles.push_back({list - 0x910, d, total});
}
static void stub_trap() { check(false, "the loop called an engine function the test did not provide"); }

// ---- the world ----------------------------------------------------------------------------------------------------------
constexpr std::size_t fleet_size = 0x1000;
static std::mt19937_64 rng;
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }
static std::vector<unsigned char*> objects;
static unsigned char* zeroed(std::size_t bytes) {
    auto* p = static_cast<unsigned char*>(std::calloc(1, bytes));
    check(p != nullptr, "allocate");
    objects.push_back(p);
    return p;
}
static unsigned char *fleet_table = nullptr, *null_fleet = nullptr;
static unsigned char* map = nullptr;           // the map object, at its global in the image
static std::vector<unsigned char> slots_store;   // the map's slots

static std::uint32_t fnv(std::uint32_t key) {
    std::uint32_t h = 0x811c9dc5u;
    for (int i = 0; i < 4; ++i) { h ^= (key >> (8 * i)) & 0xffu; h *= 0x1000193u; }
    return h;
}
// The model of the engine's insert, behind the hook: Robin Hood probing from the key's home slot, distance 1 at home.
static smt::CombatInsertResult* model_insert(void*, smt::CombatInsertResult* out, std::uint32_t, const std::uint32_t* key,
                                             const unsigned char* value) {
    const std::uint32_t mask = get<std::uint32_t>(map + map_mask);
    unsigned char* slots = get<unsigned char*>(map + map_slots);
    std::uint8_t longest = map[map_longest_probe];
    std::uint32_t k = *key;
    unsigned char carried[value_size];
    std::memcpy(carried, value, value_size);
    std::size_t at = fnv(k) & mask;
    std::uint8_t distance = 1;
    unsigned char* placed = nullptr;
    for (;; ++at, ++distance) {
        unsigned char* slot = slots + at * slot_size;
        check(at < mask + 1u + 30u && distance < 30, "the model map has room");
        if (slot[4] == 0) {
            slot[4] = distance; put<std::uint32_t>(slot + 8, k); std::memcpy(slot + slot_value, carried, value_size);
            if (!placed) placed = slot;
            if (distance > longest) longest = distance;
            break;
        }
        if (get<std::uint32_t>(slot + 8) == k && !placed) { out->entry = slot; out->inserted = false; return out; }
        if (slot[4] < distance) {   // take the slot, carry the richer entry on
            unsigned char held[value_size];
            const std::uint8_t held_distance = slot[4];
            const std::uint32_t held_key = get<std::uint32_t>(slot + 8);
            std::memcpy(held, slot + slot_value, value_size);
            slot[4] = distance; put<std::uint32_t>(slot + 8, k); std::memcpy(slot + slot_value, carried, value_size);
            if (distance > longest) longest = distance;
            if (!placed) placed = slot;
            k = held_key; distance = held_distance; std::memcpy(carried, held, value_size);
        }
    }
    map[map_longest_probe] = longest;
    put<std::int32_t>(map + 0x10, get<std::int32_t>(map + 0x10) + 1);
    out->entry = placed;
    out->inserted = true;
    return out;
}
// The micro update's clear: no entry, the slots sized for the fleets, the end slot marked.
static void clear_map(std::size_t fleets) {
    std::uint32_t mask = 15;
    while (mask + 1 < fleets * 2) mask = mask * 2 + 1;
    slots_store.assign((mask + 1 + 32) * slot_size, 0);
    put<unsigned char*>(map + map_slots, slots_store.data());
    put<std::int32_t>(map + 0x10, 0);
    put<std::uint32_t>(map + map_mask, mask);
    map[map_longest_probe] = 1;
}
static void mark_end() {
    const std::uint32_t mask = get<std::uint32_t>(map + map_mask);
    for (std::size_t at = 4; at < slots_store.size(); at += slot_size)
        if (slots_store[at] == 0xff) slots_store[at] = 0;   // an earlier end mark
    slots_store[(mask + map[map_longest_probe] + 1u) * slot_size + 4] = 0xff;
}
// A participants set: empty, or seven arrays with elements and a tag.
static std::vector<unsigned char*> buffers;
static void fill_set(unsigned char* set, bool in_combat) {
    std::memset(set, 0, value_size);
    if (!in_combat) return;
    for (int a = 0; a < 7; ++a) {
        const auto count = static_cast<std::int32_t>(pick(0, 6));
        unsigned char* data = nullptr;
        if (count) {
            data = zeroed(static_cast<std::size_t>(count) * element_size[a]);
            for (std::size_t i = 0; i < static_cast<std::size_t>(count) * element_size[a]; ++i) data[i] = static_cast<unsigned char>(pick(0, 255));
        }
        put<unsigned char*>(set + a * array_stride + array_data, data);
        put<std::int32_t>(set + a * array_stride + array_capacity, count);
        put<std::int32_t>(set + a * array_stride + array_count, count);
    }
    put<std::uint16_t>(set + tag_at, static_cast<std::uint16_t>(pick(1, 60000)));
}

struct World { std::vector<std::uint32_t> ids; std::vector<unsigned char*> fleets; std::size_t in_combat = 0; };
// A fleet table, the micro update's fleet list, and the map filled through the hook as the third loop fills it.
static World build_world(std::uint64_t seed, std::size_t count, bool through_hook = true) {
    rng.seed(seed);
    for (unsigned char* p : objects) std::free(p);
    objects.clear();
    World w;
    const std::uint32_t capacity = static_cast<std::uint32_t>(count + 8);
    unsigned char* slots = zeroed(static_cast<std::size_t>(capacity) * 0x10);
    put<unsigned char*>(fleet_table + 0x18, slots);
    put<std::uint32_t>(fleet_table + 0x20, capacity);
    clear_map(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(i + 1), id = (1u << 24) | index;
        const int kind = static_cast<int>(pick(0, 19));
        std::uint32_t listed = id;
        if (kind == 0) listed = (5u << 24) | index;                  // stale: the slot holds another generation
        else if (kind == 1) listed = (1u << 24) | (capacity + 3);    // past the table
        w.ids.push_back(listed);
        if (kind == 2) continue;                                       // an empty slot
        unsigned char* f = zeroed(fleet_size);
        put<std::uint32_t>(f + 0x30, id);
        put<unsigned char*>(slots + index * 0x10 + 8, f);
        w.fleets.push_back(f);
        // The third loop: every fleet's set goes to the insert, most of them empty.
        unsigned char set[value_size];
        const bool combat = pick(0, 3) == 0;
        fill_set(set, combat);
        w.in_combat += combat;
        smt::CombatInsertResult r{};
        const std::uint32_t key = id;
        if (through_hook) smt::combat_insert_entry(map, &r, 0, &key, set);
        else if (combat) model_insert(map, &r, 0, &key, set);
        if (r.inserted == false && r.entry) std::memcpy(static_cast<unsigned char*>(r.entry) + slot_value, set, value_size);
    }
    mark_end();
    return w;
}

// ---- running the loop ------------------------------------------------------------------------------------------------------
static unsigned char* loop_stack = nullptr;
static bool resolves(std::uint32_t id) {
    const std::uint32_t index = id & 0xffffffu;
    if (index >= get<std::uint32_t>(fleet_table + 0x20)) return false;
    const unsigned char* f = get<const unsigned char*>(get<const unsigned char*>(fleet_table + 0x18) + index * 0x10 + 8);
    return f && get<std::uint32_t>(f + 0x30) == id;
}
static std::vector<Missile> run_loop(const World& w, int passes) {
    missiles.clear();
    std::vector<std::uint32_t> ids = w.ids;
    put<std::uint32_t*>(image + global_at(fleet_list_at, fleet_list_at + 7), ids.data());
    for (int pass = 0; pass < passes; ++pass) {
        const std::uint64_t rsp = reinterpret_cast<std::uint64_t>(loop_stack) + (1u << 20) - 0x8000;
        std::memset(reinterpret_cast<void*>(rsp), 0, 0x1000);
        put<std::uint64_t>(reinterpret_cast<unsigned char*>(rsp + 0x40), ids.size());
        cm_loop_rsp = rsp;
        cm_loop_rbp = rsp + 0x200;
        cm_loop_entry = reinterpret_cast<std::uint64_t>(image + L->micro.rva + loop_entry);
        cm_enter();
        check(live_copies == 0, "every copy the loop made is freed");
    }
    return missiles;
}
static bool same(const std::vector<Missile>& a, const std::vector<Missile>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].fleet != b[i].fleet || a[i].digest != b[i].digest || a[i].total != b[i].total) return false;
    return true;
}

static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at));
    std::fflush(stderr);
    std::_Exit(1);
}

static bool read_code(FILE* input, Code& c) {
    std::uint32_t size = 0, externals = 0;
    if (std::fread(&c.rva, 8, 1, input) != 1 || std::fread(&size, 4, 1, input) != 1) return false;
    c.bytes.resize(size);
    if (std::fread(c.bytes.data(), 1, size, input) != size || std::fread(&externals, 4, 1, input) != 1) return false;
    c.externals.resize(externals);
    for (auto& e : c.externals)
        if (std::fread(&e.kind, 4, 1, input) != 1 || std::fread(&e.offset, 4, 1, input) != 1 || std::fread(&e.target, 8, 1, input) != 1)
            return false;
    return true;
}
static std::vector<std::string> lines;
static void sink(const char* line) noexcept { try { lines.emplace_back(line); } catch (...) {} }

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: combat_map_lean_test <build-id> <combat_map_lean.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::combat_map_lean)) != 0 && (build->features & smt::combat_skip_empty) != 0,
          "the build offers combat_map_lean and combat_skip_empty");
    L = &build->combat_map_lean;
    S = &build->combat_skip_empty;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private combat map lean fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTCML01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == 2 && read_code(input, micro) && read_code(input, lookup) && std::fgetc(input) == EOF, "the fixture");
    std::fclose(input);
    check(micro.rva == L->micro.rva && smt::routine_matches(L->micro, micro.bytes.data(), micro.bytes.size()) &&
              lookup.rva == L->lookup.rva && smt::routine_matches(L->lookup, lookup.bytes.data(), lookup.bytes.size()),
          "the fixture's routines are the build's micro update and lookup");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    loop_stack = static_cast<unsigned char*>(VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && loop_stack != nullptr, "allocate the fake image and the loop's stack");
    std::memcpy(image + micro.rva, micro.bytes.data(), micro.bytes.size());
    std::memcpy(image + lookup.rva, lookup.bytes.data(), lookup.bytes.size());
    check(smt::combat_map_lean_routines_match(image, *L), "the fake image holds the reviewed routines and calls");
    for (const std::uint64_t at : {L->micro.rva + 0x500, L->lookup.rva + 0x30, L->lookup_call + 1, L->missile_call + 2}) {
        image[at] ^= 0x5a;
        check(!smt::combat_map_lean_routines_match(image, *L), "a changed routine or call site is refused");
        image[at] ^= 0x5a;
    }
    {
        smt::CombatMapLeanLayout wrong = *L;
        wrong.missile_target += 0x10;
        check(!smt::combat_map_lean_routines_match(image, wrong), "a call to another target is refused");
        wrong = *L;
        wrong.lookup_call = L->micro.rva + L->micro.size - 2;
        check(!smt::combat_map_lean_routines_match(image, wrong), "a call site past the routine is refused");
    }
    std::uint8_t lookup_site[5], missile_site[5];
    std::memcpy(lookup_site, image + L->lookup_call, 5);
    std::memcpy(missile_site, image + L->missile_call, 5);

    // Every call inside the loop gets its model, by its place in the loop (tools/combat_map_lean.py pins the lines around
    // them): the copies between the lookup and the empty set's path, the strike craft update right before the missile
    // update, the free after it. Anything else traps. The loop's ends go back to the test.
    std::vector<std::pair<std::uint32_t, std::uint64_t>> calls;
    for (const auto& e : micro.externals)
        if (e.kind == 0 && e.offset >= loop_entry && e.offset < loop_after && e.target != L->lookup_target)
            calls.emplace_back(e.offset, e.target);
    const std::uint32_t lookup_at = static_cast<std::uint32_t>(L->lookup_call - L->micro.rva);
    const std::uint32_t missile_at = static_cast<std::uint32_t>(L->missile_call - L->micro.rva);
    std::uint64_t small = 0, large1 = 0, large2 = 0, strike = 0, release = 0;
    for (const auto& [offset, target] : calls) {
        if (offset > lookup_at && offset < empty_path) {
            if (!small) small = target;
            else if (target != small && !large1) large1 = target;
            else if (target != small && target != large1 && !large2) large2 = target;
        } else if (offset == strike_at) {
            strike = target;
        } else if (offset > missile_at && !release) {
            release = target;
        }
    }
    check(small && large1 && large2 && strike && release, "the loop's copies, strike craft update and free");
    std::vector<std::uint64_t> stubbed;
    for (const auto& [offset, target] : calls) {
        bool seen = false;
        for (std::uint64_t s : stubbed) seen = seen || s == target;
        if (seen) continue;
        stubbed.push_back(target);
        const void* function = reinterpret_cast<const void*>(&stub_trap);
        if (target == L->missile_target) function = reinterpret_cast<const void*>(&missile_update);
        else if (target == small) function = reinterpret_cast<const void*>(&copy_small);
        else if (target == large1 || target == large2) function = reinterpret_cast<const void*>(&copy_large);
        else if (target == strike) function = reinterpret_cast<const void*>(&strike_update);
        else if (target == release) function = reinterpret_cast<const void*>(&free_copy);
        place_stub(target, function);
    }
    place_stub(L->micro.rva + loop_after, reinterpret_cast<const void*>(&cm_leave));
    place_stub(L->micro.rva + loop_none, reinterpret_cast<const void*>(&cm_leave));
    fleet_table = static_cast<unsigned char*>(std::calloc(1, 0x40));
    null_fleet = static_cast<unsigned char*>(std::calloc(1, fleet_size));
    check(fleet_table && null_fleet, "allocate the table and the null fleet");
    put<unsigned char*>(image + global_at(fleet_table_at, fleet_table_at + 7), fleet_table);
    put<unsigned char*>(image + global_at(null_fleet_at, null_fleet_at + 7), null_fleet);
    map = image + L->map_global_rva;
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    // combat_skip_empty's hook on its lean path, behind it the model insert; the map's count is the hook's to read.
    smt::original_combat_insert = &model_insert;
    smt::configure_combat_skip_empty(reinterpret_cast<const std::int32_t*>(map + 0x10), *S);
    smt::set_combat_insert_lean(true);
    smt::configure_combat_map_lean(image, *L);
    smt::set_combat_map_lean_sink(&sink);
    smt::CallRedirect redirects[smt::combat_map_lean_sites];
    check(smt::prepare_combat_map_lean(image, *L, redirects) == smt::combat_map_lean_sites, "the two redirects are prepared");

    // 1. The hook's lean path: an empty set is skipped exactly when no id of its index was passed since the map emptied.
    {
        clear_map(64);
        unsigned char full[value_size], empty[value_size];
        rng.seed(7);
        fill_set(full, true);
        fill_set(empty, false);
        smt::CombatInsertResult r{};
        const std::uint32_t a = (1u << 24) | 5, a_again = (2u << 24) | 5, b = (1u << 24) | 9;
        const std::uint64_t skipped0 = smt::combat_inserts_skipped();
        smt::combat_insert_entry(map, &r, 0, &b, empty);
        check(r.inserted && r.entry == nullptr && smt::combat_inserts_skipped() == skipped0 + 1, "an empty set never passed is skipped");
        smt::combat_insert_entry(map, &r, 0, &a, full);
        check(r.entry != nullptr && get<std::int32_t>(map + 0x10) == 1, "a set with participants goes to the insert");
        smt::combat_insert_entry(map, &r, 0, &a_again, empty);
        check(r.entry != nullptr && smt::combat_inserts_skipped() == skipped0 + 1, "an empty set of a passed index goes to the insert");
        check(smt::combat_id_maybe_in_map(a) && smt::combat_id_maybe_in_map(a_again) && !smt::combat_id_maybe_in_map(b),
              "the record names the passed index and not the skipped one");
        clear_map(64);
        smt::combat_insert_entry(map, &r, 0, &b, full);
        check(!smt::combat_id_maybe_in_map(a) && smt::combat_id_maybe_in_map(b), "the record starts over when the map is empty");
    }

    // 2. Worlds: the engine's own calls, then the redirects; every missile update the same.
    const std::size_t sizes[] = {0, 1, 2, 63, 64, 65, 97, 300, 1500};
    std::uint64_t seed = 101, total_absent = 0, total_handed = 0, total_checked = 0, total_missiles = 0;
    for (const std::size_t n : sizes) {
        const World w = build_world(++seed, n);
        const std::vector<Missile> engine = run_loop(w, 3);
        check(engine.size() == 3 * w.ids.size(), "the loop calls the missile update for every listed fleet");
        smt::reset_combat_map_lean_for_tests();
        check(smt::apply_call_redirects(redirects, smt::combat_map_lean_sites), "the calls are redirected");
        const std::vector<Missile> lean = run_loop(w, 3);
        check(smt::apply_call_redirects(redirects, smt::combat_map_lean_sites, true), "the calls are put back");
        check(!std::memcmp(image + L->lookup_call, lookup_site, 5) && !std::memcmp(image + L->missile_call, missile_site, 5),
              "the sites hold their reviewed bytes again");
        check(same(engine, lean), "every missile update gets the participants the engine gives it");
        const smt::CombatMapLeanTotals t = smt::combat_map_lean_totals();
        check(t.lookups == 3 * w.ids.size() && t.absent + t.handed + t.checked == t.lookups && t.mismatches == 0 && t.engine == 0,
              "every lookup is answered once: absent, handed on or engine-checked");
        check(t.checked == std::min<std::uint64_t>(t.lookups, checked_first) +
                               (t.lookups > checked_first ? t.lookups / checked_every - checked_first / checked_every : 0),
              "the first 64 lookups and one in 64 after them are engine-checked");
        if (n >= 300) check(t.absent > 0 && t.handed > 0, "a large world answers fleets with no entry and hands sets on");
        check(smt::combat_map_lean_active() && lines.empty(), "the feature stays on");
        total_absent += t.absent; total_handed += t.handed; total_checked += t.checked; total_missiles += lean.size();
    }

    // 3. A record that misses a key: an entry put in the map behind the hook, of a fleet among the first 64 looked up.
    {
        const World w = build_world(++seed, 300);
        unsigned char set[value_size];
        fill_set(set, true);
        std::uint32_t hidden = 0;
        for (std::size_t i = 0; i < 40 && !hidden; ++i)
            if (!smt::combat_id_maybe_in_map(w.ids[i]) && resolves(w.ids[i])) hidden = w.ids[i];
        check(hidden != 0, "a fleet without an entry among the first looked up");
        smt::CombatInsertResult r{};
        model_insert(map, &r, 0, &hidden, set);   // behind the hook: the record does not know it
        mark_end();
        const std::vector<Missile> engine = run_loop(w, 1);
        smt::reset_combat_map_lean_for_tests();
        lines.clear();
        check(smt::apply_call_redirects(redirects, smt::combat_map_lean_sites), "the calls are redirected");
        const std::vector<Missile> lean = run_loop(w, 1);
        smt::apply_call_redirects(redirects, smt::combat_map_lean_sites, true);
        check(same(engine, lean), "a checked lookup's answer is the engine's");
        check(!smt::combat_map_lean_active() && smt::combat_map_lean_totals().mismatches == 1 && lines.size() == 1 &&
                  lines[0].find("combat_map_lean: ended for the session") == 0,
              "the engine-checked lookup catches the record's miss and ends the feature, with its line");
    }

    // 4. A map not yet seen empty since the start, and an insert on another thread: nothing is answered from the record.
    {
        smt::configure_combat_skip_empty(reinterpret_cast<const std::int32_t*>(map + 0x10), *S);   // a fresh start
        smt::set_combat_insert_lean(true);
        smt::configure_combat_map_lean(image, *L);
        const World w = build_world(++seed, 300, false);   // the map filled before the hook saw it empty
        const std::vector<Missile> engine = run_loop(w, 1);
        smt::reset_combat_map_lean_for_tests();
        check(smt::apply_call_redirects(redirects, smt::combat_map_lean_sites), "the calls are redirected");
        const std::vector<Missile> lean = run_loop(w, 1);
        check(same(engine, lean) && smt::combat_map_lean_totals().absent == 0 && smt::combat_map_lean_totals().handed > 0,
              "before the map is seen empty every fleet is probed, and found sets are still handed on");
        // Seen empty now, then one insert from another thread: the record no longer answers.
        smt::apply_call_redirects(redirects, smt::combat_map_lean_sites, true);
        const World v = build_world(++seed, 300);
        unsigned char set[value_size];
        fill_set(set, true);
        std::uint32_t foreign = 0;
        for (std::size_t i = 100; i < v.ids.size() && !foreign; ++i)
            if (!smt::combat_id_maybe_in_map(v.ids[i]) && resolves(v.ids[i])) foreign = v.ids[i];
        check(foreign != 0, "a fleet without an entry");
        std::thread([&] { smt::CombatInsertResult r{}; smt::combat_insert_entry(map, &r, 0, &foreign, set); }).join();
        mark_end();
        const std::vector<Missile> engine2 = run_loop(v, 1);
        smt::reset_combat_map_lean_for_tests();
        check(smt::apply_call_redirects(redirects, smt::combat_map_lean_sites), "the calls are redirected");
        const std::vector<Missile> lean2 = run_loop(v, 1);
        smt::apply_call_redirects(redirects, smt::combat_map_lean_sites, true);
        check(same(engine2, lean2) && smt::combat_map_lean_totals().absent == 0,
              "after an insert on another thread every fleet is probed, and the results are the engine's");
    }

    std::printf("combat_map_lean_test on %s: the fifth fleet loop through the redirects hands every missile update the "
                "engine's participants (%llu updates); %llu fleets answered with no probe, %llu sets handed on with no copy, "
                "%llu lookups engine-checked; a record that misses a key is caught and ends the feature; no answer from the "
                "record before the map is seen empty or after another thread's insert\n", argv[1],
                static_cast<unsigned long long>(total_missiles), static_cast<unsigned long long>(total_absent),
                static_cast<unsigned long long>(total_handed), static_cast<unsigned long long>(total_checked));
    return 0;
}
