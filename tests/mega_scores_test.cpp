// Feature mega_scores (second word, bit 9): the megastructure placement search and its scoring routine, extracted from
// the installed executable and run for real at their own RVAs in a fake image, with their own unwind data registered,
// over a model galaxy: a megastructure type (its placement mode at +0x2660), a country, a construction ship, and
// systems with the fields the placement modes read. The three asks (possible, CanQueue, the ai_weight) are models that
// only read the type, the country, the system and the ship's scope; the search's other callees are stubs at their RVAs
// that log what they see: the planet search (mode 0), the system's own lists (mode 1), the random system's checks
// (mode 2).
//
// The same seeded world runs the same searches with the engine alone and behind the feature (the fork's run and the
// three redirected calls). After every search the result, the caller's best and the stubs' log must be the same:
//   - in every placement mode (0 to 3, and the random part from the search's counter), with weights zero, negative,
//     below and above the random part's threshold;
//   - serving every pass, with the lean passes, and every pass engine-checked (nothing served; every answer compared);
//   - a list reordered inside the loop by the serial side (a served call must be the pass's next system), lists with a
//     system twice, and lists below the fork's minimum;
//   - outside a country's AI update and with the script profiler's flag set: each search is the engine's alone;
//   - under sabotage: the planet search changes a later system's answer inside the loop, which no rule of the feature
//     expects; the engine check sees it, the feature ends with a line naming the ask, and the searches still equal the
//     engine's;
//   - an ask that writes the ship's scope: the feature ends, and the searches equal the engine's;
//   - eight threads searching at once, each inside its own AI update: each thread's searches equal the engine's.
// The world changes between searches: the systems' answers, the list's length, order and duplicates, the country, the
// ship, the type's mode, so the pass's identity checks are all exercised.
// Usage: mega_scores_test.exe <build-id> <mega_scores.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_weight_cache.hpp"
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "mega_scores.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
#include <algorithm>
#include <atomic>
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
using namespace smt::mega_scores_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code {
    std::uint64_t rva = 0;
    std::vector<unsigned char> bytes, unwind;
    std::uint32_t begin = 0, end = 0, unwind_rva = 0;
    std::vector<External> externals;
};
enum { search_code, score_code, possible_code, queue_code, weight_code, code_count };

static const smt::MegaScoresLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000;
static int stubs_placed = 0;
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    unsigned char* p = image + rva;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    p[0] = 0xe9; std::memcpy(p + 1, &rel, 4);
}
// The callee, or the global, of the instruction at `offset` of a routine (the offsets are the reviewed shape's).
static std::uint64_t external_at(int routine, std::uint32_t offset, std::uint32_t kind) {
    for (const auto& e : code[routine].externals)
        if (e.offset == offset && (kind == 2 ? e.kind == 2 : e.kind <= 1)) return e.target;
    check(false, "the routine has the external the test names");
    return 0;
}

// ---- the world: one arena, laid out again from the same seed for every run, so every run meets the same addresses ---
constexpr std::size_t arena_size = 16u << 20;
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

// A model system: its id (+0x8), the fields the asks' models read, and the two lists mode 1 reads (+0x650 32-byte
// entries and their count at +0x65c, +0x670 ids and their count at +0x67c). It is also a random system for mode 2: a
// vtable at +0 (slot 1: valid) and a part at +0x28 with its own vtable (slot 1: a value).
constexpr std::size_t system_size = 0x700;
constexpr std::size_t sys_salt = 0x100, sys_flip = 0x104, sys_valid = 0x105, sys_part = 0x28;
constexpr std::size_t sys_list1 = 0x650, sys_count1 = 0x65c, sys_list2 = 0x670, sys_count2 = 0x67c;
// The type: its key at +0x20 (inline text), a seed the models read, its placement mode at +0x2660.
constexpr std::size_t type_size = 0x2700, type_seed = 0x200, type_mode = 0x2660;
constexpr int system_capacity = 96;
static std::mt19937_64 rng;
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static unsigned char* systems[system_capacity];
static unsigned char *type = nullptr, *country = nullptr, *ship = nullptr, *minister = nullptr, *galaxy = nullptr,
                     *table = nullptr, *fallback = nullptr, *fifth = nullptr;
static std::vector<int> order;                          // the list the list builder hands the search
// Per searching thread: the list's entries (the loop reads them as the search runs) and the planet the planet search
// answers with.
static thread_local std::vector<unsigned char> list_buffer;
static thread_local unsigned char* list_data = nullptr;
static thread_local unsigned char planet[0x40];
static bool sabotage = false, scope_writer = false, reorder = false;
static thread_local std::uint64_t log_hash = 0;
static std::atomic<std::uint64_t> asks{0};
// Asks made where the AI-update caches would answer: inside an update and not suspended. Only the engine's own calls
// are; the feature's computes suspend the caches on the searching thread.
static std::atomic<std::uint64_t> cache_window_asks{0};
static void count_ask() {
    asks.fetch_add(1, std::memory_order_relaxed);
    if (smt::ai_cache_update()) cache_window_asks.fetch_add(1, std::memory_order_relaxed);
}
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }

static std::uint32_t mix(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
    std::uint32_t h = a * 0x9e3779b1u ^ b * 0x85ebca77u ^ c * 0xc2b2ae3du ^ d * 0x27d4eb2fu;
    h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12;
    return h;
}
static std::uint32_t id_of(const void* o, std::size_t at) { return get<std::uint32_t>(static_cast<const unsigned char*>(o) + at); }

// The three asks: models that read the type, the country, the system and the ship's scope (its id at +0x10). They run
// on the workers too: they only read, unless the scope writer is on.
static std::uint8_t model_possible(const unsigned char* t, const unsigned char* c, const unsigned char* s,
                                   const unsigned char* scope, void* why) {
    count_ask();
    check(why == nullptr, "the search asks possible without a reason");
    if (scope_writer) {
        volatile unsigned char* byte = const_cast<unsigned char*>(scope) + 0x161;
        *byte = static_cast<unsigned char>(*byte + 1);
    }
    const std::uint32_t h = mix(id_of(t, type_seed), id_of(c, 0x20), id_of(s, 8) + id_of(s, sys_salt), id_of(scope, 0x10));
    return static_cast<std::uint8_t>((h % 7 != 0) ^ s[sys_flip]);
}
static std::uint8_t model_queue(const unsigned char* t, const unsigned char* c, const unsigned char* s, void* why,
                                std::uint8_t skip) {
    count_ask();
    check(why == nullptr && skip == 0, "the search asks CanQueue without a reason, with its cost");
    return mix(id_of(t, type_seed) + 1, id_of(c, 0x20), id_of(s, 8), id_of(s, sys_salt)) % 5 != 0;
}
static std::int64_t* model_weight(const unsigned char* t, std::int64_t* out, const unsigned char* c, const unsigned char* s) {
    count_ask();
    const std::uint32_t h = mix(id_of(t, type_seed) + 2, id_of(c, 0x20), id_of(s, 8), id_of(s, sys_salt));
    switch (h % 6) {
    case 0: *out = 0; break;                                                    // no score
    case 1: *out = -static_cast<std::int64_t>(h % 300000); break;               // negative: no random part
    case 2: *out = static_cast<std::int64_t>(h % 99999); break;                 // below the random part's threshold
    default: *out = 100000 + static_cast<std::int64_t>(h % 3000000); break;     // a random part of up to 2%
    }
    return out;
}

[[noreturn]] static void stub_trap() { check(false, "the engine called a routine the model world does not answer"); std::_Exit(1); }
static std::uint64_t stub_zero() { return 0; }
static unsigned char* stub_country(const unsigned char*) { return country; }
// The list builder: the reachable systems into the list object (+8 entries, +0x10 capacity, +0x14 count).
static void* stub_list(unsigned char* list, const unsigned char* from_ship) {
    check(from_ship == ship, "the list is built from the search's ship");
    list_buffer.assign(16 * (order.size() + 1), 0);
    list_data = list_buffer.data();
    for (std::size_t i = 0; i < order.size(); ++i) {
        put<unsigned char*>(list_data + 16 * i, systems[order[i]]);
        put<std::uint64_t>(list_data + 16 * i + 8, 0x5150000u + i);
    }
    put<unsigned char*>(list + 8, list_data);
    put<std::int32_t>(list + 0x10, static_cast<std::int32_t>(order.size() + 1));
    put<std::int32_t>(list + 0x14, static_cast<std::int32_t>(order.size()));
    return list;
}
static void* system_vtable[4], * part_vtable[4], * planet_vtable[8];

// Mode 0: the planet search. Its extra score, a planet whose check (vtable slot 4) answers by the system. Under
// sabotage it changes a later listed system's possible; with the reordering on it swaps two later entries.
static bool planet_ok(const unsigned char* p) { return (get<std::uint32_t>(p + 8) % 3) != 0; }
static void* stub_find_planet(const unsigned char* m, std::int64_t* extra, const unsigned char* s, const unsigned char* c,
                              const void* a7, const void* type_field, const unsigned char* type_table) {
    check(m == minister && c == country && a7 == fifth && type_table == type + 0x2558 &&
          type_field == get<const void*>(type + 0x2d8), "the planet search gets the search's arguments");
    note(0x1000000000ull | id_of(s, 8));
    *extra = static_cast<std::int64_t>(id_of(s, 8) % 7) * 50000;
    put<void**>(planet, planet_vtable);
    put<std::uint32_t>(planet + 8, id_of(s, 8) + id_of(s, sys_salt));
    for (std::size_t i = 0; i + 3 < order.size(); ++i)
        if (get<const unsigned char*>(list_data + 16 * i) == s) {
            if (sabotage) systems[order[i + 3]][sys_flip] ^= 1;
            if (reorder) {
                unsigned char a[16];
                std::memcpy(a, list_data + 16 * (i + 1), 16);
                std::memcpy(list_data + 16 * (i + 1), list_data + 16 * (i + 2), 16);
                std::memcpy(list_data + 16 * (i + 2), a, 16);
            }
            break;
        }
    return planet;
}
// Mode 1: the system's own lists into the search's vector (+8 data, +0x10 capacity, +0x14 count).
static void append(unsigned char* vec, std::uint64_t a, std::uint64_t b) {
    const std::int32_t n = get<std::int32_t>(vec + 0x14);
    check(n < get<std::int32_t>(vec + 0x10), "the vector holds what the system lists");
    unsigned char* data = get<unsigned char*>(vec + 8);
    put<std::uint64_t>(data + 16 * n, a);
    put<std::uint64_t>(data + 16 * n + 8, b);
    put<std::int32_t>(vec + 0x14, n + 1);
}
static void* stub_list_one(void* tmp, const unsigned char* begin, const unsigned char* end, unsigned char* vec,
                           const unsigned char* s) {
    note(0x2000000000ull | id_of(s, 8));
    for (const unsigned char* e = begin; e < end; e += 32) append(vec, get<std::uint64_t>(e), get<std::uint64_t>(e + 8));
    return tmp;
}
static void* stub_list_two(void* tmp, const unsigned char* begin, const unsigned char* end, unsigned char* vec) {
    for (const unsigned char* e = begin; e < end; e += 4) append(vec, get<std::uint32_t>(e), 0x77);
    return tmp;
}
static void* stub_entry_id(unsigned char* entry, const void*) {
    note(0x3000000000ull ^ get<std::uint64_t>(entry));
    return entry;
}
// Mode 2: a random system's checks, and its position into the search's temporary.
static bool system_valid(const unsigned char* s) { return s[sys_valid] != 0; }
static std::uint64_t part_value(const unsigned char* part) { return id_of(part - sys_part, 8) * 3 + 1; }
static void* stub_position(const unsigned char* s, unsigned char* tmp, std::uint64_t value) {
    note(0x4000000000ull | id_of(s, 8));
    put<std::uint64_t>(tmp + 8, value);
    put<std::uint64_t>(tmp + 0x10, id_of(s, 8));
    put<std::uint64_t>(tmp + 0x18, value ^ 0xabcdef);
    put<std::uint32_t>(tmp + 0x20, 7);
    tmp[0x24] = 1;
    tmp[0x25] = 0;
    return tmp;
}

static unsigned char* new_system(int k) {
    unsigned char* s = take(system_size);
    put<void**>(s, system_vtable);
    put<void**>(s + sys_part, part_vtable);
    put<std::uint32_t>(s + 8, 0x40u + static_cast<std::uint32_t>(k));
    put<std::uint32_t>(s + sys_salt, static_cast<std::uint32_t>(pick(0, 1 << 20)));
    s[sys_valid] = pick(0, 4) != 0;
    const int one = static_cast<int>(pick(0, 3)), two = static_cast<int>(pick(0, 2));
    unsigned char* l1 = take(32 * 4);
    for (int i = 0; i < one; ++i) { put<std::uint64_t>(l1 + 32 * i, 0x600000u + k * 8 + i); put<std::uint64_t>(l1 + 32 * i + 8, i); }
    unsigned char* l2 = take(4 * 4);
    for (int i = 0; i < two; ++i) put<std::uint32_t>(l2 + 4 * i, 0x700000u + k * 8 + i);
    put<unsigned char*>(s + sys_list1, l1);
    put<std::int32_t>(s + sys_count1, one);
    put<unsigned char*>(s + sys_list2, l2);
    put<std::int32_t>(s + sys_count2, two);
    return s;
}

static int base_length = 40;
static void build_world(std::uint64_t seed, int length) {
    arena_used = 0;
    rng.seed(seed);
    log_hash = 0;
    base_length = length;
    for (int k = 0; k < system_capacity; ++k) systems[k] = new_system(k);
    type = take(type_size);
    put<std::uint32_t>(type + type_seed, 0x3333);
    std::memcpy(type + 0x20, "mega_model", 10);
    put<std::uint64_t>(type + 0x30, 10);
    put<std::uint64_t>(type + 0x38, 15);
    put<std::uint64_t>(type + 0x2d8, 0x2d8);
    country = take(0x100);
    put<std::uint32_t>(country + 0x20, 9);
    ship = take(0x100);
    put<std::uint32_t>(ship + 0x30, 0x51);
    minister = take(0x100);
    fifth = take(0x40);
    // Mode 2's galaxy: every system's id in a list, and the table that maps an id's index to its object.
    galaxy = take(0x400);
    unsigned char* ids = take(4 * system_capacity);
    table = take(0x40);
    unsigned char* slots = take(16 * (system_capacity + 0x40));
    for (int k = 0; k < system_capacity; ++k) {
        const std::uint32_t id = 0x40u + static_cast<std::uint32_t>(k);
        put<std::uint32_t>(ids + 4 * k, id | (k % 3 == 0 ? 0x01000000u : 0u));
        put<unsigned char*>(slots + 16 * id + 8, systems[k]);
        put<std::uint32_t>(systems[k] + 8, id | (k % 3 == 0 ? 0x01000000u : 0u));
    }
    put<unsigned char*>(galaxy + 0x380, ids);
    put<std::int32_t>(galaxy + 0x38c, system_capacity);
    put<unsigned char*>(table + 0x18, slots);
    put<std::uint32_t>(table + 0x20, system_capacity + 0x40);
    fallback = take(system_size);
    put<void**>(fallback, system_vtable);
    fallback[sys_valid] = 0;
    put<unsigned char*>(image + external_at(score_code, 0x15e, 2), galaxy);
    put<unsigned char*>(image + external_at(score_code, 0x1b9, 2), table);
    put<unsigned char*>(image + external_at(score_code, 0x1f7, 2), fallback);
    put<std::uint64_t>(image + external_at(search_code, 0xac, 2), 0xdefa017);
    order.clear();
    for (int k = 0; k < length; ++k) order.push_back(k);
}

static void between_searches(int pass) {
    put<std::uint32_t>(type + type_mode, static_cast<std::uint32_t>(pass % 4));      // every placement mode in turn
    if (pass % 2 == 1) put<std::uint32_t>(systems[pick(0, system_capacity - 1)] + sys_salt, static_cast<std::uint32_t>(pick(0, 1 << 20)));
    if (pass % 5 == 2) put<std::uint32_t>(country + 0x20, static_cast<std::uint32_t>(pick(1, 40)));
    if (pass % 7 == 3) put<std::uint32_t>(ship + 0x30, static_cast<std::uint32_t>(pick(1, 900)));
    if (pass % 3 == 0 && base_length >= 24) {                  // the list's length, order and duplicates change
        const int length = static_cast<int>(pick(base_length - 8, base_length + 12));
        order.clear();
        for (int i = 0; i < length; ++i) order.push_back(static_cast<int>(pick(0, system_capacity - 1)));
        if (pass % 6 == 0) order.push_back(order[1]);           // a system twice
    }
    // Below the fork's minimum: the engine's alone. The list keeps the last search's first six systems, in order, and
    // every answer changes: a pass kept from the last search would serve them stale.
    if (pass == 50 && base_length >= 24) {
        order.resize(6);
        for (int k = 0; k < system_capacity; ++k)
            put<std::uint32_t>(systems[k] + sys_salt, get<std::uint32_t>(systems[k] + sys_salt) + 1);
    }
    if (pass == 51 && base_length >= 24) {                      // back to a long list
        order.clear();
        for (int k = 0; k < base_length; ++k) order.push_back(k);
    }
}

using Search = unsigned char* (*)(unsigned char* m, unsigned char* out, unsigned char* t, unsigned char* sh, void* a5,
                                  std::uint64_t seed, std::int64_t* best);
static thread_local unsigned char* out_slot = nullptr;
static thread_local std::int64_t* best_slot = nullptr;
static thread_local std::uint64_t seed_now = 0;
static void search_once() {
    const auto search = reinterpret_cast<Search>(image + L->search.rva);
    search(minister, out_slot, type, ship, fifth, seed_now, best_slot);
}
static std::uintptr_t search_in_update(void*) { search_once(); return 0; }

// One search, inside a country's AI update (the production hook on the update, its engine routine a stand-in that
// searches) or outside every update; then its result, the caller's best and the stubs' log into the trace.
static std::uint64_t run_one(bool in_update, int pass) {
    unsigned char out[0x30];
    std::int64_t best = pass % 5 == 4 ? 900000 : 0;
    std::memset(out, 0xcc, sizeof out);
    out_slot = out;
    best_slot = &best;
    seed_now = 0x1000u + static_cast<std::uint64_t>(pass) * 77u;
    if (in_update) {
        smt::country_ai_update_entry(nullptr);       // the window's engine routine is search_in_update
    } else {
        search_once();
    }
    // Mode 0 keeps the planet the planet search answered with: this thread's own, so it is logged as a mark.
    if (get<unsigned char*>(out) == planet) put<std::uint64_t>(out, 0x91a2e7);
    for (std::size_t i = 0; i < sizeof out; i += 8) note(get<std::uint64_t>(out + i));
    note(static_cast<std::uint64_t>(best));
    return log_hash;
}

static std::vector<std::uint64_t> run_searches(std::uint64_t seed, int length, int count, bool in_update = true) {
    build_world(seed, length);
    std::vector<std::uint64_t> trace;
    for (int pass = 0; pass < count; ++pass) {
        between_searches(pass);
        trace.push_back(run_one(in_update, pass));
    }
    return trace;
}
static void same(const std::vector<std::uint64_t>& engine, const std::vector<std::uint64_t>& feature, const char* what) {
    check(engine.size() == feature.size(), "the runs have the same number of searches");
    for (std::size_t pass = 0; pass < engine.size(); ++pass)
        if (engine[pass] != feature[pass]) {
            std::fprintf(stderr, "search %zu differs from the engine's (%s)\n", pass, what);
            check(false, "a search behind the hooks ends in another state than the engine's");
        }
}

static std::vector<std::string> lines;
static void keep_line(const char* line) noexcept { try { lines.emplace_back(line); } catch (...) {} }
static bool logged(const char* text) {
    for (const std::string& line : lines)
        if (line.find(text) != std::string::npos) return true;
    return false;
}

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
    check(argc == 3, "usage: mega_scores_test <build-id> <mega_scores.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::mega_scores)) != 0, "the build offers mega_scores");
    L = &build->mega_scores;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private megastructure placement scores fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTMSC01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == code_count, "fixture header");
    for (auto& c : code) {
        std::uint32_t size = 0, unwind_size = 0, externals = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size, "routine bytes");
        check(std::fread(&c.begin, 4, 1, input) == 1 && std::fread(&c.end, 4, 1, input) == 1 &&
              std::fread(&c.unwind_rva, 4, 1, input) == 1 && std::fread(&unwind_size, 4, 1, input) == 1, "unwind entry");
        c.unwind.resize(unwind_size);
        check(std::fread(c.unwind.data(), 1, unwind_size, input) == unwind_size && std::fread(&externals, 4, 1, input) == 1,
              "unwind data");
        c.externals.resize(externals);
        for (auto& e : c.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
                  "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[code_count] = {&L->search, &L->score_system, &L->is_possible, &L->can_queue, &L->ai_weight};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()) &&
              code[k].begin == code[k].rva && code[k].end == code[k].rva + code[k].bytes.size(),
              "fixture routines are the build's routines, each with its own unwind entry");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) {
        std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
        std::memcpy(image + c.unwind_rva, c.unwind.data(), c.unwind.size());
    }
    check(external_at(score_code, 0x49, 0) == L->is_possible.rva && external_at(score_code, 0x67, 0) == L->can_queue.rva &&
          external_at(score_code, 0x88, 0) == L->ai_weight.rva && external_at(search_code, 0x2ab, 0) == L->score_system.rva,
          "the search calls the scoring routine, which calls the three reviewed asks");
    check(smt::mega_scores_routines_match(image, *L), "the fake image holds the reviewed routines, the run and the calls");

    // Every direct callee is a trap, except the ones the model world answers. The stack probe keeps rax and rcx.
    const std::uint64_t list_builder = external_at(search_code, 0x3a, 0), get_country = external_at(search_code, 0x237, 0),
                        vector_end = external_at(search_code, 0x2c4, 0), free_list = external_at(search_code, 0x3bb, 0),
                        position = external_at(score_code, 0x22c, 0), probe = external_at(score_code, 0x2aa, 0),
                        list_one = external_at(score_code, 0x2fd, 0), list_two = external_at(score_code, 0x31c, 0),
                        entry_id = external_at(score_code, 0x3af, 0), vector_free = external_at(score_code, 0x3e6, 0),
                        find_planet = external_at(score_code, 0x41b, 0);
    std::vector<std::uint64_t> stubbed;
    for (const auto& c : code)
        for (const auto& e : c.externals) {
            if (e.kind > 1 || e.target == L->score_system.rva) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            if (e.target == probe) { image[probe] = 0xc3; continue; }
            const void* function = e.target == L->is_possible.rva ? reinterpret_cast<const void*>(&model_possible)
                                 : e.target == L->can_queue.rva ? reinterpret_cast<const void*>(&model_queue)
                                 : e.target == L->ai_weight.rva ? reinterpret_cast<const void*>(&model_weight)
                                 : e.target == list_builder ? reinterpret_cast<const void*>(&stub_list)
                                 : e.target == get_country ? reinterpret_cast<const void*>(&stub_country)
                                 : e.target == find_planet ? reinterpret_cast<const void*>(&stub_find_planet)
                                 : e.target == list_one ? reinterpret_cast<const void*>(&stub_list_one)
                                 : e.target == list_two ? reinterpret_cast<const void*>(&stub_list_two)
                                 : e.target == entry_id ? reinterpret_cast<const void*>(&stub_entry_id)
                                 : e.target == position ? reinterpret_cast<const void*>(&stub_position)
                                 : e.target == vector_end || e.target == free_list || e.target == vector_free
                                     ? reinterpret_cast<const void*>(&stub_zero)
                                 : reinterpret_cast<const void*>(&stub_trap);
            place_stub(e.target, function);
        }
    system_vtable[1] = reinterpret_cast<void*>(&system_valid);
    part_vtable[1] = reinterpret_cast<void*>(&part_value);
    planet_vtable[4] = reinterpret_cast<void*>(&planet_ok);
    // The asks' first bytes are now the models' jumps; their bytes were carried for the check above only.
    static RUNTIME_FUNCTION table_entries[2];
    table_entries[0] = {code[search_code].begin, code[search_code].end, code[search_code].unwind_rva};
    table_entries[1] = {code[score_code].begin, code[score_code].end, code[score_code].unwind_rva};
    std::sort(table_entries, table_entries + 2,
              [](const RUNTIME_FUNCTION& a, const RUNTIME_FUNCTION& b) { return a.BeginAddress < b.BeginAddress; });
    check(RtlAddFunctionTable(table_entries, 2, reinterpret_cast<DWORD64>(image)) != FALSE, "register the fake image's unwind data");
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    constexpr std::uint64_t seed = 0x3e6a;
    constexpr int length = 40, passes = 160;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);
    smt::original_country_ai_update = &search_in_update;

    // 1. The engine alone.
    asks = 0;
    cache_window_asks = 0;
    const std::vector<std::uint64_t> engine = run_searches(seed, length, passes);
    const std::uint64_t engine_asks = asks.load();
    check(cache_window_asks.load() == engine_asks, "inside the update the engine's asks are where the caches answer");
    std::printf("engine alone: %llu asks over %d searches\n", static_cast<unsigned long long>(engine_asks), passes);
    check(engine_asks > static_cast<std::uint64_t>(passes) * length, "the engine's searches ask every listed system");
    check(run_searches(seed, length, passes, false) == engine, "the window does not change the engine's searches");
    const std::vector<std::uint64_t> engine_short = run_searches(seed + 1, 6, 40);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_searches(seed, length, passes);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own searches");
    reorder = true;
    const std::vector<std::uint64_t> engine_reordered = run_searches(seed, length, passes);
    reorder = false;
    check(engine_reordered != engine, "the reordering changes the engine's own searches");
    scope_writer = true;
    const std::vector<std::uint64_t> engine_scope = run_searches(seed, length, passes);
    scope_writer = false;

    // 2. The feature: the fork's run and the three redirected calls.
    smt::configure_mega_scores(image, *L);
    smt::MidHookSpec specs[smt::mega_scores_runs];
    smt::MidHook hooks[smt::mega_scores_runs];
    check(smt::mega_scores_specs(image, *L, specs) == smt::mega_scores_runs, "one run");
    check(smt::prepare_mid_hooks(specs, smt::mega_scores_runs, hooks), "prepare the run");
    smt::CallRedirect calls[smt::mega_scores_sites];
    check(smt::prepare_mega_scores(image, *L, calls) == smt::mega_scores_sites, "prepare the three calls");
    check(smt::apply_mid_hooks(hooks, smt::mega_scores_runs), "write the run");
    check(smt::apply_call_redirects(calls, smt::mega_scores_sites), "write the calls");

    // Serving every pass.
    smt::reset_mega_scores_for_tests(0, 0);
    asks = 0;
    cache_window_asks = 0;
    same(engine, run_searches(seed, length, passes), "serving");
    smt::MegaScoresTotals t = smt::mega_scores_totals();
    check(t.mismatches == 0 && t.scope_changed == 0 && t.no_entry == 0 && smt::mega_scores_active(), "nothing differed");
    check(t.searches == passes && t.passes == passes - 1 && t.declined == 1, "every search forks but the one below the minimum");
    check(t.served > engine_asks * 9 / 10 && t.systems >= static_cast<std::uint64_t>(passes - 1) * (length - 8),
          "every ask of a forked search came from the workers' pass");
    // Only the search below the minimum (six systems, three asks at most each) is the engine's, inside its update.
    check(cache_window_asks.load() <= 18, "no ask of a served search was made where the caches answer");
    std::printf("serving: %llu passes, %llu systems, %llu asks served, at most %llu systems in one\n",
                static_cast<unsigned long long>(t.passes), static_cast<unsigned long long>(t.systems),
                static_cast<unsigned long long>(t.served), static_cast<unsigned long long>(t.largest));

    // Serving with the offload framework's lean passes on: the workers put each system's answers in its slot.
    smt::set_offload_lean(true);
    smt::reset_mega_scores_for_tests(0, 0);
    const std::uint64_t lean_before = smt::offload_lean_totals().items;
    same(engine, run_searches(seed, length, passes), "serving, lean");
    t = smt::mega_scores_totals();
    check(t.mismatches == 0 && t.passes == passes - 1 && t.served > engine_asks * 9 / 10 && smt::mega_scores_active(),
          "the lean passes serve the same answers");
    check(smt::offload_lean_totals().items > lean_before, "the workers applied the answers");
    smt::set_offload_lean(false);

    // Every pass engine-checked and checked both ways by the framework: nothing served, every engine answer compared,
    // and the searching thread's serial compute made with the caches suspended.
    smt::reset_mega_scores_for_tests(1u << 30, 0);
    cache_window_asks = 0;
    same(engine, run_searches(seed, length, passes), "engine-checked");
    t = smt::mega_scores_totals();
    check(t.served == 0 && t.engine_checked > engine_asks * 9 / 10 && t.engine_checked < engine_asks,
          "an engine-checked pass serves nothing and compares every answer of a forked search");
    check(t.mismatches == 0 && smt::mega_scores_active(), "the workers' answers equal the engine's");
    check(cache_window_asks.load() == engine_asks, "only the engine's own asks were made where the caches answer");

    // The list reordered inside the loop by the serial side: a system that is not the pass's next is the engine's, and
    // the rest of that search with it.
    reorder = true;
    smt::reset_mega_scores_for_tests(0, 0);
    same(engine_reordered, run_searches(seed, length, passes), "reordered");
    t = smt::mega_scores_totals();
    check(t.no_entry > 0 && t.served > 0 && t.mismatches == 0 && smt::mega_scores_active(),
          "a reordered system ends its search's pass, the rest are served");
    reorder = false;

    // Outside a country's AI update: the engine's alone.
    smt::reset_mega_scores_for_tests(0, 0);
    same(engine, run_searches(seed, length, passes, false), "outside an AI update");
    t = smt::mega_scores_totals();
    check(t.passes == 0 && t.served == 0 && t.outside_update == passes, "a search outside an AI update is the engine's");
    check(smt::ai_update_open() == 0, "the AI update's window closes with the update");

    // Below the fork's minimum: the engine's alone.
    smt::reset_mega_scores_for_tests(0, 0);
    same(engine_short, run_searches(seed + 1, 6, 40), "short lists");
    t = smt::mega_scores_totals();
    check(t.passes == 0 && t.declined == 40 && t.served == 0, "a list below the minimum is the engine's");

    // The profiler's flag set: the engine's alone (its path in the asks writes the profiler's globals).
    smt::reset_mega_scores_for_tests(0, 0);
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 1);
    same(engine, run_searches(seed, length, passes), "profiler on");
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 0);
    t = smt::mega_scores_totals();
    check(t.passes == 0 && t.served == 0 && t.declined == passes, "with the profiler on every search is the engine's");

    // Eight threads at once, each inside its own AI update, on a world that does not change while they search: in each
    // placement mode, every thread's searches equal the same searches on one thread.
    {
        build_world(seed + 2, length);
        smt::reset_mega_scores_for_tests(0, 0);
        constexpr int threads = 8, searches = 6;
        for (std::uint32_t mode = 0; mode < 4; ++mode) {
            put<std::uint32_t>(type + type_mode, mode);
            std::vector<std::uint64_t> alone;
            log_hash = 0;
            for (int pass = 0; pass < searches; ++pass) alone.push_back(run_one(true, pass));
            std::vector<std::vector<std::uint64_t>> got(threads);
            std::atomic<bool> go{false};
            std::vector<std::thread> pool;
            for (int k = 0; k < threads; ++k)
                pool.emplace_back([&, k] {
                    while (!go.load()) std::this_thread::yield();
                    log_hash = 0;
                    for (int pass = 0; pass < searches; ++pass) got[k].push_back(run_one(true, pass));
                });
            go = true;
            for (auto& th : pool) th.join();
            for (int k = 0; k < threads; ++k) same(alone, got[k], "eight threads");
        }
        t = smt::mega_scores_totals();
        check(t.passes == 4u * (threads + 1) * searches && t.no_entry == 0 && t.mismatches == 0 && smt::mega_scores_active(),
              "every thread's searches forked and were served");
        std::printf("eight threads: %llu passes, %llu asks served\n", static_cast<unsigned long long>(t.passes),
                    static_cast<unsigned long long>(t.served));
    }

    // Sabotage, checked on the first passes as in the game: the check sees it, the feature ends, the game is the engine's.
    sabotage = true;
    lines.clear();
    smt::reset_mega_scores_for_tests(smt::mega_check_first, smt::mega_check_every);
    same(engine_sabotaged, run_searches(seed, length, passes), "sabotaged");
    t = smt::mega_scores_totals();
    check(t.mismatches > 0 && !smt::mega_scores_active(), "a change no rule expects is seen by the check and ends the feature");
    check(logged("offload mega_scores: failed"), "the end is logged");
    const std::uint64_t served_before = t.served;
    same(engine_sabotaged, run_searches(seed, length, passes), "after the feature ended");
    check(smt::mega_scores_totals().served == served_before, "an ended feature serves nothing");
    sabotage = false;

    // An ask that writes the ship's scope: the workers share the scope, so the feature ends.
    scope_writer = true;
    lines.clear();
    smt::reset_mega_scores_for_tests(0, 0);
    same(engine_scope, run_searches(seed, length, passes), "scope written");
    t = smt::mega_scores_totals();
    check(t.scope_changed == 1 && !smt::mega_scores_active(), "a scope written under the workers ends the feature");
    check(logged("offload mega_scores: failed"), "the end is logged");
    scope_writer = false;

    // 3. The run and the calls restored: the engine's bytes again.
    check(smt::apply_mid_hooks(hooks, smt::mega_scores_runs, true), "restore the run");
    check(smt::apply_call_redirects(calls, smt::mega_scores_sites, true), "restore the calls");
    check(std::memcmp(image + L->fork.site, L->fork.original, L->fork.length) == 0, "the run holds its original bytes again");
    same(engine, run_searches(seed, length, passes), "restored");
    std::printf("PASS mega_scores: %d systems, %d searches, %llu engine asks; game was not launched\n", length, passes,
                static_cast<unsigned long long>(engine_asks));
    return 0;
}
