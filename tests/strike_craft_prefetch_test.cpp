// Feature strike_craft_prefetch (second word, bit 38): the strike craft pass's task body, extracted from the installed
// executable (from its entry through its thread-safe static's initialisation) and run for real at its own RVA in a fake
// image, called as a task calls it, with a claim descriptor over a model of crafts and ships in their tables: the list
// of craft ids (stale, past the table and empty slots now and then, ending right before a page that faults), crafts
// whose ship is stale or missing now and then. The body's callees are stubs at their RVAs: the per-item routine records
// its four argument registers, xmm0, its return address and its stack pointer and returns a context; the lookup's user
// records the craft and ship the engine resolved; the kind test answers from the model; the two updates record the craft.
// The thread-local read of the static's guard is pointed at a test block (the one instruction the test rewrites, after
// the routine checks), so one world also runs the initialisation's path out of the loop and back on every item.
//
// The same world runs with the engine's own call and through the relay (the call site redirected by the real
// preparation and writer), for many claim sizes. It fails unless:
//   - both runs log the same calls in the same order, with the same argument registers, xmm0, return address and stack
//     pointer (the observer zeroes every argument register on the relay's C++ side, so a relay that fails to restore one
//     changes the log), and the same crafts and ships resolved;
//   - the relay asks for exactly the lines the feature names, in order, for the items one to four places ahead inside
//     each claim (computed here from the model on its own), and the counters say the same;
//   - nothing is read past the end of the list, for counts from 0 to past the stages;
//   - a changed body, call site or target is refused, and the site holds its reviewed bytes again once restored.
// Usage: strike_craft_prefetch_test.exe <build-id> <strike_craft_prefetch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "strike_craft_prefetch.hpp"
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
using namespace smt::strike_craft_prefetch_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };

static const smt::StrikeCraftPrefetchLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code span;

// Offsets in the span (tools/strike_craft_prefetch.py pins the lines): the thread-local read, the guard's compare, the
// null craft's and null ship's reads, the calls of the lookup's user, the kind test, the two updates, and the
// initialisation's first call.
constexpr std::uint32_t chunk = 0x34, tls_read = chunk + 0x33, guard_compare = chunk + 0x5f, null_craft_at = chunk + 0xb9,
                        null_ship_at = chunk + 0xf9, user_call = chunk + 0x112, kind_call = chunk + 0x11a,
                        update_a_call = chunk + 0x126, update_b_call = chunk + 0x12d;
static const unsigned char tls_bytes[9] = {0x65, 0x48, 0x8b, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};

// ---- the logs the stubs write ----------------------------------------------------------------------------------------------
constexpr std::uint64_t log_capacity = 1u << 15;
extern "C" {
alignas(64) std::uint64_t sc_log[8 * log_capacity];
std::uint64_t sc_log_count = 0;
std::uint64_t sc_log_capacity = log_capacity;
alignas(64) unsigned char sc_context[64];
}
extern "C" __attribute__((naked)) void sc_stub_item() {
    asm volatile(
        "movq sc_log_count(%rip), %rax\n\t"
        "cmpq sc_log_capacity(%rip), %rax\n\t"
        "jae 1f\n\t"
        "shlq $6, %rax\n\t"
        "leaq sc_log(%rip), %r10\n\t"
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
        "incq sc_log_count(%rip)\n\t"
        "leaq sc_context(%rip), %rax\n\t"
        "ret\n\t");
}
// The two updates are the last calls before the next item's call: each records its craft (the second one's plus 1), then
// leaves rdx, r8, r9 and xmm0 set from its count, so the next item call's registers do not depend on what C++ code ran
// before it. sc_call_body seeds them for a claim's first item the same way.
extern "C" {
alignas(64) std::uint64_t sc_updates[log_capacity];
std::uint64_t sc_update_count = 0;
}
extern "C" __attribute__((naked)) void sc_stub_update_a() {
    asm volatile(
        "movq sc_update_count(%rip), %rax\n\t"
        "cmpq sc_log_capacity(%rip), %rax\n\t"
        "jae 1f\n\t"
        "leaq sc_updates(%rip), %r10\n\t"
        "movq %rcx, (%r10,%rax,8)\n\t"
        "1:\n\t"
        "incq sc_update_count(%rip)\n\t"
        "movabsq $0x9e3779b97f4a7c15, %r10\n\t"
        "movq sc_update_count(%rip), %rdx\n\t"
        "imulq %r10, %rdx\n\t"
        "leaq 1(%rdx), %r8\n\t"
        "leaq 2(%rdx), %r9\n\t"
        "leaq 3(%rdx), %rax\n\t"
        "movq %rax, %xmm0\n\t"
        "ret\n\t");
}
extern "C" __attribute__((naked)) void sc_stub_update_b() {
    asm volatile(
        "movq sc_update_count(%rip), %rax\n\t"
        "cmpq sc_log_capacity(%rip), %rax\n\t"
        "jae 1f\n\t"
        "leaq sc_updates(%rip), %r10\n\t"
        "leaq 1(%rcx), %r11\n\t"
        "movq %r11, (%r10,%rax,8)\n\t"
        "1:\n\t"
        "incq sc_update_count(%rip)\n\t"
        "movabsq $0xc2b2ae3d27d4eb4f, %r10\n\t"
        "movq sc_update_count(%rip), %rdx\n\t"
        "imulq %r10, %rdx\n\t"
        "leaq 5(%rdx), %r8\n\t"
        "leaq 6(%rdx), %r9\n\t"
        "leaq 7(%rdx), %rax\n\t"
        "movq %rax, %xmm0\n\t"
        "ret\n\t");
}
// sc_call_body(body, descriptor): calls the body as a task does, with rdx, r8, r9 and xmm0 seeded.
extern "C" __attribute__((naked)) void sc_call_body(void*, void*) {
    asm volatile(
        "subq $40, %rsp\n\t"
        "movq %rcx, %rax\n\t"
        "movq %rdx, %rcx\n\t"
        "movabsq $0x1111111111111111, %rdx\n\t"
        "movabsq $0x2222222222222222, %r8\n\t"
        "movabsq $0x3333333333333333, %r9\n\t"
        "movq %r9, %xmm0\n\t"
        "callq *%rax\n\t"
        "addq $40, %rsp\n\t"
        "ret\n\t");
}
struct Use { const void* rcx; const void* rdx; const void* r8; const void* r9; };
static std::vector<Use> uses;
static void stub_user(const void* a, const void* b, const void* c, const void* d) { uses.push_back({a, b, c, d}); }
static bool stub_kind(const unsigned char* craft) { return (craft[0x41] & 1) != 0; }
static void stub_trap() { check(false, "the body called an engine function the test did not provide"); }
static void stub_nothing() {}

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x2000, spare_data = 0x2000;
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
static std::uint64_t external_in(std::uint32_t kind, std::uint32_t begin, std::uint32_t end) {
    for (const auto& e : span.externals)
        if (e.kind == kind && e.offset >= begin && e.offset < end) return e.target;
    check(false, "the body holds the external the test names");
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
constexpr std::size_t craft_bytes = craft_target + 0x80, ship_bytes = ship_id + 0x80;
static unsigned char *craft_table = nullptr, *ship_table = nullptr, *null_craft = nullptr, *null_ship = nullptr;
static unsigned char* at_page_end(std::size_t bytes) {
    const std::size_t pages = (bytes + 0xfff) / 0x1000 + 1;
    auto* block = static_cast<unsigned char*>(VirtualAlloc(nullptr, pages * 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(block != nullptr, "allocate a guarded block");
    DWORD old = 0;
    check(VirtualProtect(block + (pages - 1) * 0x1000, 0x1000, PAGE_NOACCESS, &old) != 0, "guard the page after the block");
    return block + (pages - 1) * 0x1000 - bytes;
}
static unsigned char* new_table(std::uint32_t capacity) {
    unsigned char* t = zeroed(0x40);
    put<unsigned char*>(t + table_slots, zeroed(static_cast<std::size_t>(capacity) * slot_size + 0x10));
    put<std::uint32_t>(t + table_capacity, capacity);
    return t;
}
static void place(unsigned char* table, std::uint32_t id, unsigned char* object) {
    put<unsigned char*>(get<unsigned char*>(table + table_slots) + (id & slot_mask) * slot_size + slot_object, object);
}

struct World { std::uint32_t* ids = nullptr; std::uint32_t count = 0; unsigned char* holder = nullptr; };
static World build_world(std::uint64_t seed, std::uint32_t count) {
    rng.seed(seed);
    for (unsigned char* p : objects) std::free(p);
    objects.clear();
    const std::uint32_t ships = count / 4 + 3, crafts = count + 8;
    craft_table = new_table(crafts);
    ship_table = new_table(ships + 2);
    put<unsigned char*>(image + L->craft_table_global_rva, craft_table);
    put<unsigned char*>(image + L->ship_table_global_rva, ship_table);
    std::vector<std::uint32_t> ship_ids;
    for (std::uint32_t s = 1; s <= ships; ++s) {
        const std::uint32_t id = (1u << 24) | s;
        unsigned char* ship = zeroed(ship_bytes);
        put<std::uint32_t>(ship + ship_id, pick(0, 9) ? id : (6u << 24) | s);   // now and then stale
        if (s % 7) place(ship_table, id, ship);                                  // every seventh slot stays empty
        ship_ids.push_back(pick(0, 15) ? id : (1u << 24) | (ships + 9));          // now and then past the table
    }
    World w;
    w.count = count;
    w.ids = reinterpret_cast<std::uint32_t*>(at_page_end(std::size_t{count} * 4));
    unsigned char* list = zeroed(0x40);
    put<std::uint32_t*>(list + list_ids, w.ids);
    w.holder = zeroed(0x10);
    put<unsigned char*>(w.holder, list);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t index = i + 1, id = (1u << 24) | index;
        const int kind = static_cast<int>(pick(0, 19));
        if (kind == 1) { w.ids[i] = (1u << 24) | (crafts + 3); continue; }   // past the table
        if (kind == 2) { w.ids[i] = id; continue; }                          // an empty slot
        w.ids[i] = kind == 0 ? (4u << 24) | index : id;                      // stale: the slot holds another generation
        unsigned char* craft = zeroed(craft_bytes);
        put<std::uint32_t>(craft + craft_id, id);
        put<std::uint32_t>(craft + craft_ship_id, ship_ids[static_cast<std::size_t>(pick(0, ships - 1))]);
        put<void*>(craft + craft_target, craft + 0x10);
        craft[0x41] = static_cast<unsigned char>(pick(0, 1));
        place(craft_table, id, craft);
    }
    return w;
}

// ---- running the body as a task does --------------------------------------------------------------------------------------
static std::vector<const unsigned char*> asked;
static void observe(const unsigned char* address) noexcept {
    try { asked.push_back(address); } catch (...) {}
    asm volatile("xorps %%xmm0, %%xmm0\n\txorps %%xmm1, %%xmm1\n\txorps %%xmm2, %%xmm2\n\txorps %%xmm3, %%xmm3\n\t"
                 "xorl %%ecx, %%ecx\n\txorl %%edx, %%edx\n\txorl %%r8d, %%r8d\n\txorl %%r9d, %%r9d\n\t"
                 ::: "xmm0", "xmm1", "xmm2", "xmm3", "rcx", "rdx", "r8", "r9", "memory");
}
struct Run { std::vector<std::uint64_t> items; std::vector<Use> uses; std::vector<std::uint64_t> updates; };
static Run run_body(const World& w, std::uint32_t grain) {
    sc_log_count = 0;
    std::memset(sc_log, 0, sizeof sc_log);
    sc_update_count = 0;
    uses.clear();
    alignas(16) unsigned char descriptor[0x40]{};
    put<std::int32_t>(descriptor, 0);                                   // the claim counter
    put<std::int32_t>(descriptor + 0x18, static_cast<std::int32_t>(w.count));
    put<std::int32_t>(descriptor + 0x20, static_cast<std::int32_t>(grain));
    put<unsigned char*>(descriptor + 0x28, w.holder);
    sc_call_body(image + L->loop.rva, descriptor);
    check(get<std::int32_t>(descriptor) >= static_cast<std::int32_t>(w.count), "the claims cover the list");
    check(sc_log_count <= log_capacity && sc_update_count <= log_capacity, "the logs hold every call");
    return {std::vector<std::uint64_t>(sc_log, sc_log + 8 * sc_log_count), uses,
            std::vector<std::uint64_t>(sc_updates, sc_updates + sc_update_count)};
}

// ---- what the relay must ask for, from the model alone ----------------------------------------------------------------------
static const unsigned char* slot_in(const unsigned char* table, std::uint32_t id) {
    return (id & slot_mask) < get<std::uint32_t>(table + table_capacity)
               ? get<const unsigned char*>(table + table_slots) + (id & slot_mask) * slot_size + slot_object : nullptr;
}
static const unsigned char* object_in(const unsigned char* table, std::uint32_t id, std::size_t id_at) {
    const unsigned char* slot = slot_in(table, id);
    const unsigned char* object = slot ? get<const unsigned char*>(slot) : nullptr;
    return object && get<std::uint32_t>(object + id_at) == id ? object : nullptr;
}
static const unsigned char* line(const unsigned char* object, std::size_t offset) {
    return reinterpret_cast<const unsigned char*>((reinterpret_cast<std::uintptr_t>(object) + offset) & ~std::uintptr_t{63});
}
struct Expected { std::vector<const unsigned char*> asks; std::uint64_t crafts = 0, ships = 0, missing = 0; };
static Expected expected_asks(const World& w, std::uint32_t grain) {
    Expected out;
    for (std::uint32_t begin = 0; begin < w.count; begin += grain) {
        const std::uint32_t end = std::min(begin + grain, w.count);
        for (std::uint32_t i = begin; i < end; ++i) {
            const std::uint32_t left = end - i;
            if (left > 4) {
                if (const unsigned char* slot = slot_in(craft_table, w.ids[i + 4])) out.asks.push_back(slot); else ++out.missing;
            }
            if (left > 3) {
                if (const unsigned char* craft = object_in(craft_table, w.ids[i + 3], craft_id)) {
                    std::vector<const unsigned char*> seen;
                    for (std::size_t o : {craft_id, craft_ship_id, craft_target}) {
                        const unsigned char* l = line(craft, o);
                        if (std::find(seen.begin(), seen.end(), l) == seen.end()) { seen.push_back(l); out.asks.push_back(l); }
                    }
                    ++out.crafts;
                } else {
                    ++out.missing;
                }
            }
            if (left > 2) {
                const unsigned char* craft = object_in(craft_table, w.ids[i + 2], craft_id);
                const unsigned char* slot = craft ? slot_in(ship_table, get<std::uint32_t>(craft + craft_ship_id)) : nullptr;
                if (slot) out.asks.push_back(slot); else ++out.missing;
            }
            if (left > 1) {
                const unsigned char* craft = object_in(craft_table, w.ids[i + 1], craft_id);
                const unsigned char* ship = craft ? object_in(ship_table, get<std::uint32_t>(craft + craft_ship_id), ship_id) : nullptr;
                if (ship) { out.asks.push_back(ship + ship_id); ++out.ships; } else ++out.missing;
            }
        }
    }
    return out;
}
// What the engine resolves for each item, from the model: the lookup's user sees the craft's +0x88, its +0x130, the ship
// and the craft's +0x28.
static std::vector<Use> expected_uses(const World& w) {
    std::vector<Use> out;
    for (std::uint32_t i = 0; i < w.count; ++i) {
        const unsigned char* craft = object_in(craft_table, w.ids[i], craft_id);
        if (!craft) craft = null_craft;
        const unsigned char* ship = object_in(ship_table, get<std::uint32_t>(craft + craft_ship_id), ship_id);
        if (!ship) ship = null_ship;
        out.push_back({craft + 0x88, get<const void*>(craft + craft_target), ship, craft + 0x28});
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
    check(argc == 3, "usage: strike_craft_prefetch_test <build-id> <strike_craft_prefetch.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::strike_craft_prefetch)) != 0, "the build offers strike_craft_prefetch");
    L = &build->strike_craft_prefetch;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private strike craft prefetch fixture");
    char magic[8];
    std::uint32_t routine_count = 0, size = 0, externals = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSCP01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == 1, "fixture header");
    check(std::fread(&span.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
    span.bytes.resize(size);
    check(std::fread(span.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
    span.externals.resize(externals);
    for (auto& e : span.externals)
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
              "external");
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(span.rva == L->loop.rva && smt::routine_matches(L->loop, span.bytes.data(), span.bytes.size()),
          "the fixture's span is the build's strike craft task body");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "allocate the fake image");
    std::memcpy(image + span.rva, span.bytes.data(), span.bytes.size());
    check(smt::strike_craft_prefetch_routines_match(image, *L), "the fake image holds the reviewed body and call");
    for (const std::uint64_t at : {L->loop.rva + 0x10, L->loop.rva + chunk + 0x90, L->loop.rva + L->loop.size - 3, L->item_call + 1}) {
        image[at] ^= 0x5a;
        check(!smt::strike_craft_prefetch_routines_match(image, *L), "a changed body or call site is refused");
        image[at] ^= 0x5a;
    }
    {
        smt::StrikeCraftPrefetchLayout wrong = *L;
        wrong.item_target += 0x10;
        check(!smt::strike_craft_prefetch_routines_match(image, wrong), "a call to another target is refused");
        wrong = *L;
        wrong.item_call = L->loop.rva + L->loop.size - 2;
        check(!smt::strike_craft_prefetch_routines_match(image, wrong), "a call site past the span is refused");
        wrong = *L;
        wrong.craft_table_global_rva = 0;
        check(!smt::strike_craft_prefetch_routines_match(image, wrong), "a layout without its tables is refused");
    }
    std::uint8_t site[5];
    std::memcpy(site, image + L->item_call, 5);

    // The thread-local read of the static's guard: `mov rax, gs:[0x58]` becomes `lea rax, [rip + array] ; nop ; nop`,
    // the array's first entry naming a block whose +0x14 holds this thread's epoch.
    check(!std::memcmp(image + span.rva + tls_read, tls_bytes, 9), "the thread-local read is where the tool pins it");
    unsigned char* tls_array = image + spare_data;
    unsigned char* tls_block = image + spare_data + 0x100;
    put<unsigned char*>(tls_array, tls_block);
    {
        const std::uint64_t at = span.rva + tls_read;
        const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(spare_data) - static_cast<std::int64_t>(at + 7));
        image[at] = 0x48; image[at + 1] = 0x8d; image[at + 2] = 0x05;
        std::memcpy(image + at + 3, &rel, 4);
        image[at + 7] = 0x90; image[at + 8] = 0x90;
    }
    const std::uint64_t guard = external_in(2, guard_compare, guard_compare + 7);

    // The callees: the per-item routine records; the lookup's user records; the kind test answers from the model; the
    // updates record; the initialisation's first call returns at once (its guard is not -1, so the body goes back to the
    // loop). Anything else traps.
    std::vector<std::uint64_t> stubbed;
    const std::uint64_t user = external_in(0, user_call, user_call + 5), kind = external_in(0, kind_call, kind_call + 5),
                        update_a = external_in(0, update_a_call, update_a_call + 5),
                        update_b = external_in(0, update_b_call, update_b_call + 5);
    const std::uint32_t init_begin = chunk + 0x17f + 0xb;
    const std::uint64_t init_first = external_in(0, init_begin, init_begin + 0x20);
    for (const auto& e : span.externals) {
        if (e.kind != 0 || std::find(stubbed.begin(), stubbed.end(), e.target) != stubbed.end()) continue;
        stubbed.push_back(e.target);
        const void* function = reinterpret_cast<const void*>(&stub_trap);
        if (e.target == L->item_target) function = reinterpret_cast<const void*>(&sc_stub_item);
        else if (e.target == user) function = reinterpret_cast<const void*>(&stub_user);
        else if (e.target == kind) function = reinterpret_cast<const void*>(&stub_kind);
        else if (e.target == update_a) function = reinterpret_cast<const void*>(&sc_stub_update_a);
        else if (e.target == update_b) function = reinterpret_cast<const void*>(&sc_stub_update_b);
        else if (e.target == init_first) function = reinterpret_cast<const void*>(&stub_nothing);
        place_stub(e.target, function);
    }
    null_craft = static_cast<unsigned char*>(std::calloc(1, craft_bytes));
    null_ship = static_cast<unsigned char*>(std::calloc(1, ship_bytes));
    check(null_craft && null_ship, "allocate the stand-ins");
    put<void*>(null_craft + craft_target, null_craft + 0x20);
    put<unsigned char*>(image + external_in(2, null_craft_at, null_craft_at + 7), null_craft);
    put<unsigned char*>(image + external_in(2, null_ship_at, null_ship_at + 7), null_ship);
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    smt::configure_strike_craft_prefetch(image, *L);
    smt::CallRedirect redirect[smt::strike_craft_prefetch_sites];
    check(smt::prepare_strike_craft_prefetch(image, *L, redirect) == smt::strike_craft_prefetch_sites, "the redirect is prepared");
    smt::set_strike_craft_prefetch_observer(&observe);
    asked.reserve(1u << 20);

    const std::uint32_t sizes[] = {0, 1, 2, 3, 4, 5, 6, 7, 13, 97, 600};
    const std::uint32_t grains[] = {1, 3, 5, 64, 1000};
    std::uint64_t seed = 77, total_asked = 0, total_items = 0, worlds = 0, through_init = 0;
    for (const std::uint32_t n : sizes)
        for (const std::uint32_t grain : grains)
            for (const bool init_path : {false, true}) {
                if (init_path && (n != 97 || grain != 5)) continue;
                // The guard: the thread's epoch at or past the global skips the initialisation; behind it, every item runs
                // the path out of the loop and back.
                put<std::int32_t>(image + guard, init_path ? 5 : 0);
                put<std::int32_t>(tls_block + 0x14, 1);
                const World w = build_world(++seed, n);
                asked.clear();
                smt::reset_strike_craft_prefetch_for_tests();
                const Run engine = run_body(w, grain);
                check(asked.empty() && smt::strike_craft_prefetch_totals().calls == 0, "the engine's own call asks for nothing");
                check(smt::apply_call_redirects(redirect, smt::strike_craft_prefetch_sites), "the call is redirected");
                const Run relayed = run_body(w, grain);
                check(smt::apply_call_redirects(redirect, smt::strike_craft_prefetch_sites, true), "the call is put back");
                check(!std::memcmp(image + L->item_call, site, 5), "the site holds its reviewed bytes again");
                check(engine.items == relayed.items, "through the relay every item call is the engine's: registers, xmm0, return address, stack");
                check(engine.updates == relayed.updates, "through the relay every craft gets the engine's update");
                const std::vector<Use> want_uses = expected_uses(w);
                check(engine.uses.size() == want_uses.size() && relayed.uses.size() == want_uses.size(), "one lookup per item");
                for (std::size_t k = 0; k < want_uses.size(); ++k)
                    check(!std::memcmp(&engine.uses[k], &want_uses[k], sizeof(Use)) && !std::memcmp(&relayed.uses[k], &want_uses[k], sizeof(Use)),
                          "each item resolves the model's craft and ship, alone and through the relay");
                check(engine.items.size() / 8 == n, "the per-item routine runs once per listed craft");
                const Expected want = expected_asks(w, grain);
                check(asked == want.asks, "the relay asks for exactly the named lines of the items ahead in the claim, in order");
                const smt::StrikeCraftPrefetchTotals t = smt::strike_craft_prefetch_totals();
                check(t.calls == n && t.crafts == want.crafts && t.ships == want.ships && t.missing == want.missing,
                      "the counters name what was asked for");
                if (n >= 97 && grain >= 64) check(t.crafts > 0 && t.ships > 0 && t.missing > 0,
                                                 "a large claim reads crafts and ships ahead and meets missing ones");
                total_asked += asked.size();
                total_items += n;
                ++worlds;
                through_init += init_path ? n : 0;
            }
    check(through_init == 97, "one world ran every item through the static's initialisation path");
    smt::set_strike_craft_prefetch_observer(nullptr);
    std::printf("strike_craft_prefetch_test on %s: the task body through the relay equals the engine's own calls, registers, "
                "stack and lookups over %llu items in %llu worlds (97 through the static's initialisation); %llu lines asked "
                "for, exactly the named ones inside each claim; nothing read past the list\n", argv[1],
                static_cast<unsigned long long>(total_items), static_cast<unsigned long long>(worlds),
                static_cast<unsigned long long>(total_asked));
    return 0;
}
