// Feature component_weights (second word, bit 58): the ship designer's best-component search and the component weight,
// extracted from the installed executable and run for real at their own RVAs in a fake image, with their own unwind data
// registered, over a model designer: a list of candidate templates, each with a weight block, a cost and two flags. The
// weight block's evaluation (the AI weight cache's routine) is a model that reads the block and the scope; the search's
// other callees are stubs at their RVAs that log what they see.
//
// The same seeded world runs the same searches with the engine alone and behind the feature's three runs. After every
// search the best candidate and the stubs' log must be the same:
//   - serving every pass, and every pass engine-checked (nothing served; each engine weight compared with the pass's);
//   - lists holding a candidate twice (one item, two served calls), a list below the fork's minimum that keeps the
//     last search's first candidates while their weights change, and a list reordered inside the loop;
//   - the search on another thread, inside the engine's parallel-for (a stand-in at its RVA, with unwind data), inside a
//     country's AI update (the AI weight cache's country-update hook around it, as when the main thread takes the AI
//     dispatcher's items), and with the script profiler's flag set: each search is the engine's alone;
//   - under sabotage: a candidate's check changes a later candidate's weight inside the loop, which no rule of the
//     feature expects; the engine check sees it, the feature ends with a log line, and the searches still equal the
//     engine's;
//   - a weight that writes the scope's header: the feature ends, and the searches equal the engine's.
// The world changes between searches: weights, costs, flags, the list's length and order, duplicates, the scope's
// country, so the fork's identity checks and the check run's zero boundary are all exercised.
// Usage: component_weights_test.exe <build-id> <component_weights.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_weight_cache.hpp"
#include "build_adapter.hpp"
#include "component_weights.hpp"
#include "engine_layout.hpp"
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
using namespace smt::component_weights_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code {
    std::uint64_t rva = 0;
    std::vector<unsigned char> bytes, unwind;
    std::uint32_t begin = 0, end = 0, unwind_rva = 0;
    std::vector<External> externals;
};
enum { best_code, weight_code, parallel_for_code, code_count };

static const smt::ComponentWeightsLayout* L = nullptr;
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
constexpr std::size_t arena_size = 8u << 20;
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

// A model candidate: the search reads its cost sign (+0x2f0), two empty entry lists (+0x838/+0x844, +0x850/+0x85c) and
// hands +0x860 to the weight block; the model adds its own fields after the block.
constexpr std::size_t candidate_size = 0x900;
constexpr std::size_t cost_sign = 0x2f0, block = 0x860;   // the entry lists' counts stay zero: no inner loops
constexpr std::size_t block_base = block + 0x0, block_seed = block + 0x8;      // the model weight's inputs
constexpr std::size_t model_id = 0x8e0, model_valid = 0x8e4, model_forbidden = 0x8e5, model_cost = 0x8e8;
constexpr std::size_t scope_size = 0x170, scope_country = 0x10, scope_written = 0x20;
constexpr int candidate_capacity = 40;
static std::mt19937_64 rng;
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static unsigned char* candidates[candidate_capacity];
static unsigned char *list = nullptr, *other_list = nullptr, *scope = nullptr, *fourth = nullptr, *fourth_inner = nullptr,
                     *fifth = nullptr, *token_holder = nullptr, *token_flags = nullptr, *none_candidate = nullptr, *spare = nullptr;
static int list_length = 0;
static bool sabotage = false, scope_writer = false, reorder = false;
static std::uint64_t log_hash = 0;
static std::atomic<std::uint64_t> weight_calls{0};
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }

// The weight block's evaluation (the engine's writes the block's base, then lets each modifier scale it): a model of a
// base and a factor from the scope's country. Runs on the workers too: it only reads, unless the scope writer is on.
static void* model_block(const unsigned char* weight_block, std::int64_t* out, const unsigned char* s) {
    weight_calls.fetch_add(1, std::memory_order_relaxed);
    const std::int64_t base = get<std::int64_t>(weight_block + (block_base - block));
    const std::uint32_t seed = get<std::uint32_t>(weight_block + (block_seed - block));
    const std::uint32_t country = get<std::uint32_t>(s + scope_country);
    *out = base ? base * static_cast<std::int64_t>(1 + (seed ^ country) % 3) - 200000 : 0;   // zero, negative, positive
    if (scope_writer) put<std::uint32_t>(const_cast<unsigned char*>(s) + scope_written, 0x5a5a5a5au);
    return out;
}
static std::uint64_t stub_zero() { return 0; }
[[noreturn]] static void stub_trap() { check(false, "the engine called a routine the model world does not answer"); std::_Exit(1); }
static std::uint32_t stub_token(const unsigned char*) { return 5; }
// The candidate's checks: valid for the country, then not forbidden. Under sabotage the first check changes a later
// candidate's weight inside the loop.
static std::uint64_t stub_valid(const unsigned char* candidate, const void*, const void*, const void*, std::int32_t, std::uint8_t) {
    note(get<std::uint32_t>(candidate + model_id));
    if (sabotage) {
        for (int i = 0; i + 3 < list_length; ++i)
            if (get<const unsigned char*>(get<unsigned char*>(list + list_entries) + i * 8) == candidate) {
                unsigned char* later = get<unsigned char*>(get<unsigned char*>(list + list_entries) + (i + 3) * 8);
                put<std::int64_t>(later + block_base, get<std::int64_t>(later + block_base) + 70000);
                break;
            }
    }
    return candidate[model_valid];
}
static std::uint64_t stub_forbidden(const unsigned char* candidate, const void*, const void*) {
    note(0x100000000ull | get<std::uint32_t>(candidate + model_id));
    if (reorder) {                                              // two later entries of the list trade places
        unsigned char* entries = get<unsigned char*>(list + list_entries);
        for (int i = 0; i + 2 < list_length; ++i)
            if (get<const unsigned char*>(entries + i * 8) == candidate) {
                unsigned char* a = get<unsigned char*>(entries + (i + 1) * 8);
                put<unsigned char*>(entries + (i + 1) * 8, get<unsigned char*>(entries + (i + 2) * 8));
                put<unsigned char*>(entries + (i + 2) * 8, a);
                break;
            }
    }
    return candidate[model_forbidden];
}
static const std::int64_t* stub_cost(const unsigned char* candidate, void*, const void*, void*, std::uint64_t) {
    note(0x200000000ull | get<std::uint32_t>(candidate + model_id));
    return reinterpret_cast<const std::int64_t*>(candidate + model_cost);
}
// The profiler's path of the weight (only when its flag is set): allocations, a name, a profiler scope.
static unsigned char* stub_new(std::size_t size) { return take(size ? size : 16); }
static unsigned char* stub_spare() { return spare; }

static unsigned char* new_candidate(int k) {
    unsigned char* c = take(candidate_size);
    put<std::int64_t>(c + cost_sign, 0);
    put<std::int64_t>(c + block_base, k % 6 == 0 ? 0 : pick(1, 600000));   // one in six weighs exactly zero
    put<std::uint32_t>(c + block_seed, static_cast<std::uint32_t>(pick(0, 0xffff)));
    put<std::uint32_t>(c + model_id, 0x700u + static_cast<std::uint32_t>(k));
    c[model_valid] = pick(0, 5) != 0;
    c[model_forbidden] = pick(0, 7) == 0;
    put<std::int64_t>(c + model_cost, pick(0, 900000));
    return c;
}

static void set_list(unsigned char* l, const std::vector<int>& order) {
    unsigned char* entries = get<unsigned char*>(l + list_entries);
    for (std::size_t i = 0; i < order.size(); ++i) put<unsigned char*>(entries + i * 8, candidates[order[i]]);
    put<std::int32_t>(l + list_count, static_cast<std::int32_t>(order.size()));
}

static int base_length = 24;
static void build_world(std::uint64_t seed, int length) {
    arena_used = 0;
    rng.seed(seed);
    log_hash = 0;
    base_length = length;
    for (int k = 0; k < candidate_capacity; ++k) candidates[k] = new_candidate(k);
    list = take(0x80);
    put<unsigned char*>(list + list_entries, take(candidate_capacity * 2 * 8));
    other_list = take(0x80);                                   // the second argument: no entries, so no inner loops
    scope = take(scope_size);
    put<std::uint32_t>(scope + scope_country, 3);
    fourth_inner = take(0xa00);                                // [fourth + 8]: its type byte (+0x9f8) is neither 7 nor 10
    fourth = take(0x40);
    put<unsigned char*>(fourth + 8, fourth_inner);
    token_holder = take(0x400);
    token_flags = take(0x80);                                  // +0x38 null: the token comes from the holder
    fifth = take(0x3900);
    put<unsigned char*>(fifth + country_field(0x3888), token_holder);  // a country
    put<unsigned char*>(fifth + country_field(0x3890), token_flags);
    put<std::uint32_t>(fifth + 0x20, 1);
    none_candidate = take(candidate_size);
    spare = take(0x400);
    put<unsigned char*>(image + external_at(best_code, 0x39, 2), none_candidate);
    std::vector<int> order;
    for (int k = 0; k < length; ++k) order.push_back(k);
    list_length = length;
    set_list(list, order);
}

static void between_searches(int pass) {
    if (pass % 2 == 1) {                                        // a weight changes
        const int k = static_cast<int>(pick(0, candidate_capacity - 1));
        put<std::int64_t>(candidates[k] + block_base, k % 6 == 0 ? 0 : pick(1, 600000));
    }
    if (pass % 3 == 2) put<std::int64_t>(candidates[pick(0, candidate_capacity - 1)] + model_cost, pick(0, 900000));
    if (pass % 5 == 1) candidates[pick(0, candidate_capacity - 1)][model_valid] ^= 1;
    if (pass % 7 == 3) put<std::uint32_t>(scope + scope_country, static_cast<std::uint32_t>(pick(0, 50)));
    if (pass % 4 == 0 && base_length >= 8) {                   // the list's length, order and duplicates change
        const int length = static_cast<int>(pick(base_length - 4, base_length + 6));
        std::vector<int> order;
        for (int i = 0; i < length; ++i) order.push_back(static_cast<int>(pick(0, candidate_capacity - 1)));
        if (pass % 8 == 0) order.push_back(order[0]);          // the same candidate twice
        list_length = static_cast<int>(order.size());
        set_list(list, order);
    }
    if (pass == 41 && base_length >= 8) {                       // below the fork's minimum: the engine's alone. The
        list_length = 5;                                        // list keeps the last search's first five candidates,
        put<std::int32_t>(list + list_count, 5);                // in order, and every weight changes: a pass kept from
        for (int k = 0; k < candidate_capacity; ++k)            // the last search would serve them stale
            if (get<std::int64_t>(candidates[k] + block_base))
                put<std::int64_t>(candidates[k] + block_base, get<std::int64_t>(candidates[k] + block_base) + 1000);
    }
    if (pass == 42 && base_length >= 8) {                       // back to a long list
        std::vector<int> order;
        for (int i = 0; i < base_length; ++i) order.push_back(i);
        list_length = base_length;
        set_list(list, order);
    }
}

using Best = const unsigned char* (*)(const unsigned char* list, const unsigned char* second, const void* scope,
                                      const unsigned char* fourth, const unsigned char* fifth, const void* sixth,
                                      const void* seventh, std::int32_t eighth, const void* ninth, const void* tenth);
static const unsigned char* run_search() {
    const auto best = reinterpret_cast<Best>(image + L->best.rva);
    return best(list, other_list, scope, fourth, fifth, spare, spare, 0, spare, spare);
}

// How a search is entered: directly on this thread, on another thread, from inside the engine's parallel-for, or from
// inside a country's AI update (the production hook on the update, its engine routine a stand-in that searches).
enum class Entry { direct, other_thread, parallel_for, ai_update };
static const unsigned char* search_result = nullptr;
static void search_from_pass() { search_result = run_search(); }
static std::uintptr_t search_from_update(void*) { search_result = run_search(); return 0; }
static const unsigned char* run_one(Entry entry) {
    if (entry == Entry::direct) return run_search();
    if (entry == Entry::ai_update) {
        smt::original_country_ai_update = &search_from_update;
        smt::country_ai_update_entry(nullptr);
        return search_result;
    }
    if (entry == Entry::other_thread) {
        const unsigned char* result = nullptr;
        std::thread t([&] { result = run_search(); });
        t.join();
        return result;
    }
    // The stand-in at the parallel-for's RVA: `sub rsp,0x28 ; mov rax,search_from_pass ; call rax ; add rsp,0x28 ; ret`.
    using Stand = void (*)();
    reinterpret_cast<Stand>(image + L->parallel_for.rva)();
    return search_result;
}

static std::vector<std::uint64_t> run_searches(std::uint64_t seed, int length, int count, Entry entry = Entry::direct) {
    build_world(seed, length);
    std::vector<std::uint64_t> trace;
    for (int pass = 0; pass < count; ++pass) {
        between_searches(pass);
        const unsigned char* best = run_one(entry);
        note(best == none_candidate ? 0 : get<std::uint32_t>(best + model_id));
        trace.push_back(log_hash);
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
    check(argc == 3, "usage: component_weights_test <build-id> <component_weights.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::component_weights)) != 0, "the build offers component_weights");
    L = &build->component_weights;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private component weights fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTCWT01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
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
    const smt::Routine* named[code_count] = {&L->best, &L->weight, &L->parallel_for};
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
    check(smt::component_weights_routines_match(image, *L), "the fake image holds the reviewed routines and runs");

    // Every direct callee is a trap, except the ones the model world answers. The stack probe keeps rax and rcx.
    const std::uint64_t token = external_at(best_code, 0x107, 0), probe = external_at(best_code, 0x16e, 0),
                        valid = external_at(best_code, 0x1e9, 0), forbidden = external_at(best_code, 0x203, 0),
                        cost = external_at(best_code, 0x3cf, 0), weight_block = external_at(weight_code, 0x16e, 0),
                        allocate = external_at(weight_code, 0x90, 0), name = external_at(weight_code, 0xe8, 0),
                        joined = external_at(weight_code, 0xf9, 0), scope_begin = external_at(weight_code, 0x11b, 0),
                        string_free = external_at(weight_code, 0x12b, 0), release = external_at(weight_code, 0x142, 0),
                        scope_end = external_at(weight_code, 0x17c, 0);
    check(external_at(best_code, 0x1ba, 0) == L->weight.rva, "the search calls the reviewed weight");
    check(external_at(weight_code, 0x34, 2) == L->profiler_flag_global_rva, "the weight tests the reviewed profiler flag");
    std::vector<std::uint64_t> stubbed;
    for (const auto& c : code)
        for (const auto& e : c.externals) {
            if (e.kind > 1 || e.target == L->weight.rva) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            if (e.target == probe) { image[probe] = 0xc3; continue; }
            const void* function = e.target == token ? reinterpret_cast<const void*>(&stub_token)
                                 : e.target == valid ? reinterpret_cast<const void*>(&stub_valid)
                                 : e.target == forbidden ? reinterpret_cast<const void*>(&stub_forbidden)
                                 : e.target == cost ? reinterpret_cast<const void*>(&stub_cost)
                                 : e.target == weight_block ? reinterpret_cast<const void*>(&model_block)
                                 : e.target == allocate ? reinterpret_cast<const void*>(&stub_new)
                                 : e.target == joined || e.target == scope_begin ? reinterpret_cast<const void*>(&stub_spare)
                                 : e.target == name || e.target == string_free || e.target == release || e.target == scope_end
                                     ? reinterpret_cast<const void*>(&stub_zero)
                                 : reinterpret_cast<const void*>(&stub_trap);
            place_stub(e.target, function);
        }
    // The defines the search's score reads: 1.0 in the engine's fixed point.
    for (const std::uint32_t at : {0x3fdu, 0x404u, 0x4b1u, 0x53fu})
        put<std::int64_t>(image + external_at(best_code, at, 2), 100000);

    // The parallel-for's stand-in over its reviewed bytes (checked above), with its own unwind data; the search's and
    // the weight's unwind data are theirs, copied to their RVAs.
    unsigned char* stand = image + L->parallel_for.rva;
    const void* inner = reinterpret_cast<const void*>(&search_from_pass);
    const unsigned char head[] = {0x48, 0x83, 0xec, 0x28, 0x48, 0xb8};
    std::memcpy(stand, head, sizeof head);
    std::memcpy(stand + 6, &inner, 8);
    const unsigned char tail[] = {0xff, 0xd0, 0x48, 0x83, 0xc4, 0x28, 0xc3};
    std::memcpy(stand + 14, tail, sizeof tail);
    const unsigned char stand_unwind[] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x42, 0x00, 0x00};   // alloc 0x28 after 4 bytes
    std::memcpy(stand + 0x40, stand_unwind, sizeof stand_unwind);
    static RUNTIME_FUNCTION table[3];
    table[0] = {code[best_code].begin, code[best_code].end, code[best_code].unwind_rva};
    table[1] = {code[weight_code].begin, code[weight_code].end, code[weight_code].unwind_rva};
    table[2] = {static_cast<DWORD>(L->parallel_for.rva), static_cast<DWORD>(L->parallel_for.rva + 0x15),
                static_cast<DWORD>(L->parallel_for.rva + 0x40)};
    std::sort(table, table + 3, [](const RUNTIME_FUNCTION& a, const RUNTIME_FUNCTION& b) { return a.BeginAddress < b.BeginAddress; });
    check(RtlAddFunctionTable(table, 3, reinterpret_cast<DWORD64>(image)) != FALSE, "register the fake image's unwind data");
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    constexpr std::uint64_t seed = 0xc0e;
    constexpr int length = 24, passes = 120;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);

    // 1. The engine alone.
    weight_calls = 0;
    const std::vector<std::uint64_t> engine = run_searches(seed, length, passes);
    const std::uint64_t engine_weights = weight_calls.load();
    std::printf("engine alone: %llu weights over %d searches\n", static_cast<unsigned long long>(engine_weights), passes);
    check(engine_weights > static_cast<std::uint64_t>(passes) * 10, "the engine's searches ask every candidate's weight");
    const std::vector<std::uint64_t> engine_short = run_searches(seed + 1, 5, 30);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_searches(seed, length, passes);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own searches");
    scope_writer = true;
    const std::vector<std::uint64_t> engine_scope = run_searches(seed, length, passes);
    scope_writer = false;
    reorder = true;
    const std::vector<std::uint64_t> engine_reordered = run_searches(seed, length, passes);
    reorder = false;
    check(engine_reordered != engine, "the reordering changes the engine's own searches");
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 1);
    const std::vector<std::uint64_t> engine_profiled = run_searches(seed, length, 30);
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 0);

    // 2. The feature's three runs.
    smt::configure_component_weights(image, *L);
    smt::MidHookSpec specs[smt::component_weights_runs];
    smt::MidHook hooks[smt::component_weights_runs];
    check(smt::component_weights_specs(image, *L, specs) == smt::component_weights_runs, "three runs");
    check(smt::prepare_mid_hooks(specs, smt::component_weights_runs, hooks), "prepare the runs");
    check(smt::apply_mid_hooks(hooks, smt::component_weights_runs), "write the runs");

    // Serving every pass.
    smt::reset_component_weights_for_tests(0, 0);
    weight_calls = 0;
    same(engine, run_searches(seed, length, passes), "serving");
    smt::ComponentWeightsTotals t = smt::component_weights_totals();
    check(t.mismatches == 0 && t.scope_changed == 0 && smt::component_weights_active(), "nothing differed");
    check(t.passes == passes - 1 && t.declined == 1, "every search forks but the one below the minimum");
    check(t.served > engine_weights * 3 / 4, "most weights came from the workers' pass");
    check(t.weights < t.served, "a candidate listed twice is computed once");
    std::printf("serving: %llu passes, %llu weights computed, %llu served, %llu declined\n",
                static_cast<unsigned long long>(t.passes), static_cast<unsigned long long>(t.weights),
                static_cast<unsigned long long>(t.served), static_cast<unsigned long long>(t.declined));

    // Serving every pass with the offload framework's lean passes on: the workers put each weight in its slot.
    smt::set_offload_lean(true);
    smt::reset_component_weights_for_tests(0, 0);
    const std::uint64_t lean_before = smt::offload_lean_totals().items;
    same(engine, run_searches(seed, length, passes), "serving, lean");
    t = smt::component_weights_totals();
    check(t.mismatches == 0 && t.passes == passes - 1 && t.served > engine_weights * 3 / 4 && smt::component_weights_active(),
          "the lean passes serve the same weights");
    check(smt::offload_lean_totals().items > lean_before, "the workers applied the weights");
    smt::set_offload_lean(false);

    // The list reordered inside the loop: a candidate that is not the one the pass computed at its index is the engine's.
    reorder = true;
    smt::reset_component_weights_for_tests(0, 0);
    same(engine_reordered, run_searches(seed, length, passes), "reordered");
    t = smt::component_weights_totals();
    check(t.no_entry > 0 && t.served > 0 && t.mismatches == 0 && smt::component_weights_active(),
          "a reordered candidate is sent to the engine, the rest are served");
    reorder = false;

    // Every pass engine-checked: nothing served, every engine weight compared.
    smt::reset_component_weights_for_tests(1u << 30, 0);
    same(engine, run_searches(seed, length, passes), "engine-checked");
    t = smt::component_weights_totals();
    check(t.served == 0 && t.engine_checked > engine_weights * 3 / 4, "an engine-checked pass serves nothing and compares every weight");
    check(t.mismatches == 0 && smt::component_weights_active(), "the workers' weights equal the engine's");

    // Below the fork's minimum: the engine's alone.
    smt::reset_component_weights_for_tests(0, 0);
    same(engine_short, run_searches(seed + 1, 5, 30), "short lists");
    t = smt::component_weights_totals();
    check(t.passes == 0 && t.declined == 30 && t.served == 0, "a list below the minimum is the engine's");

    // On another thread, and inside the engine's parallel-for: the engine's alone.
    smt::reset_component_weights_for_tests(0, 0);
    same(engine, run_searches(seed, length, passes, Entry::other_thread), "another thread");
    t = smt::component_weights_totals();
    check(t.passes == 0 && t.served == 0 && t.other_thread == passes, "a search on another thread is the engine's");
    smt::reset_component_weights_for_tests(0, 0);
    same(engine, run_searches(seed, length, passes, Entry::parallel_for), "inside the parallel-for");
    t = smt::component_weights_totals();
    check(t.passes == 0 && t.served == 0 && t.in_engine_pass == passes, "a search inside an engine pass is the engine's");
    smt::reset_component_weights_for_tests(0, 0);
    same(engine, run_searches(seed, length, passes, Entry::ai_update), "inside an AI update");
    t = smt::component_weights_totals();
    check(t.passes == 0 && t.served == 0 && t.in_engine_pass == passes, "a search inside a country's AI update is the engine's");
    check(smt::ai_update_open() == 0, "the AI update's window closes with the update");

    // The profiler's flag set: the engine's alone (its path in the weight writes the profiler's globals).
    smt::reset_component_weights_for_tests(0, 0);
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 1);
    same(engine_profiled, run_searches(seed, length, 30), "profiler on");
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 0);
    t = smt::component_weights_totals();
    check(t.passes == 0 && t.served == 0 && t.declined == 30, "with the profiler on every search is the engine's");

    // Sabotage, checked on the first passes as in the game: the check sees it, the feature ends, the game is the engine's.
    sabotage = true;
    lines.clear();
    smt::reset_component_weights_for_tests(smt::component_check_first, smt::component_check_every);
    same(engine_sabotaged, run_searches(seed, length, passes), "sabotaged");
    t = smt::component_weights_totals();
    check(t.mismatches > 0 && !smt::component_weights_active(), "a write no rule expects is seen by the check and ends the feature");
    check(logged("offload component_weights: failed"), "the end is logged");
    const std::uint64_t served_before = t.served;
    same(engine_sabotaged, run_searches(seed, length, passes), "after the feature ended");
    check(smt::component_weights_totals().served == served_before, "an ended feature serves nothing");
    sabotage = false;

    // A weight that writes the scope's header: the workers share the scope, so the feature ends.
    scope_writer = true;
    lines.clear();
    smt::reset_component_weights_for_tests(0, 0);
    same(engine_scope, run_searches(seed, length, passes), "scope written");
    t = smt::component_weights_totals();
    check(t.scope_changed == 1 && !smt::component_weights_active(), "a scope written under the workers ends the feature");
    check(logged("offload component_weights: failed"), "the end is logged");
    scope_writer = false;

    // 3. The runs restored: the engine's bytes again.
    check(smt::apply_mid_hooks(hooks, smt::component_weights_runs, true), "restore the runs");
    for (const smt::MidSite* run : {&L->fork, &L->serve, &L->check})
        check(std::memcmp(image + run->site, run->original, run->length) == 0, "a run holds its original bytes again");
    same(engine, run_searches(seed, length, passes), "restored");
    std::printf("PASS component_weights: %d candidates, %d searches, %llu engine weights; game was not launched\n", length,
                passes, static_cast<unsigned long long>(engine_weights));
    return 0;
}
