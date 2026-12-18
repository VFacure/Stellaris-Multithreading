// Feature mega_afford_cache (bit 2^27): the engine's CMegaStructureType::CanAfford, extracted from the installed
// executable, runs here behind the production hook (MinHook on the relocated entry), and a second, unhooked copy gives
// the reference answers. A stand-in FindBestPositionForMegaStructure, hooked the same way, scores "systems" by asking
// CanAfford for a few megastructure types, as the engine's scoring does through CanQueue. Checked: every answer equals
// the engine's; within one search the engine computes each (type, country) once; a call asking for the reason, and
// every call outside a search, reaches the engine; a later search sees a changed stockpile; two threads searching at
// once keep their own answers; all seven arguments reach the search. FindBestPosition's real bytes are fingerprinted
// and hooked and restored, never run.
// Usage: mega_afford_cache_test.exe <build-id> <mega_afford_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "mega_afford_cache.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>
#include "ported.hpp"
#include "engine_layout.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Routine { std::vector<unsigned char> code; std::vector<relocated::External> externals; };

static Routine read_routine(FILE* input) {
    Routine r;
    std::uint32_t size = 0, count = 0;
    check(std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size > 0 && size < 0x10000, "routine header");
    r.code.resize(size);
    check(std::fread(r.code.data(), 1, size, input) == size, "routine bytes");
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
              std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
        r.externals.push_back(e);
    }
    return r;
}

// ---- the engine world CanAfford touches (4.6.0) ---------------------------------------------------------------------
// Global 0x333e858 -> the resource database: +0x64 the resource count (the cost table is that many int64s, on the
// stack after __chkstk 0x21dafd0). The cost builder 0x79f560(ctx, table, 100000, 0) fills the table; with a reason
// string the builder is 0x836950(ctx, table, why). ctx: +0 the country's id (from country+0x20), +8 country+0x3630,
// +0x10 the type. table: +0 points at {int64* data, int count}. Then the country's resource object at +0x2f00: virtual
// +0x88 (use it?) else the global 0x333fab8's object, and virtual +0xb8(object, table, why) gives the answer.
const std::uint64_t rva_resources = P(0x333e858), rva_chkstk = P(0x21dafd0), rva_cost = P(0x79f560), rva_cost_why = P(0x836950),
                        rva_fallback = P(0x333fab8);
constexpr int resource_count = 4;
constexpr std::size_t country_id_offset = 0x20;
const std::size_t country_resources_offset = country_field(0x2f00);

struct Country { std::uint32_t id; std::int64_t stock[resource_count]; };
static Country countries[3] = {{11, {500, 300, 0, 50}}, {22, {50, 50, 50, 50}}, {33, {10000, 10000, 10000, 10000}}};
struct FakeCountry { alignas(16) unsigned char bytes[0x3700]; };
static FakeCountry fake_countries[3];
static std::atomic<int> cost_builds{0}, cost_builds_with_reason{0};

static std::int64_t cost_of(std::uintptr_t type, std::uint32_t country, int resource) {
    return static_cast<std::int64_t>((type * 37 + country * 11 + static_cast<unsigned>(resource) * 101) % 400);
}
static void fill_cost(const unsigned char* ctx, unsigned char* table) {
    std::uint32_t country;
    std::uintptr_t type;
    std::memcpy(&country, ctx, 4);
    std::memcpy(&type, ctx + 0x10, 8);
    unsigned char* view;
    std::memcpy(&view, table, 8);
    std::int64_t* data;
    std::int32_t count;
    std::memcpy(&data, view, 8);
    std::memcpy(&count, view + 8, 4);
    check(count == resource_count, "the engine sized the cost table from the resource count");
    for (int i = 0; i < count; ++i) data[i] = cost_of(type, country, i);
}
static void stub_cost(const unsigned char* ctx, unsigned char* table, int scale, int) {
    check(scale == 100000, "the engine asks for the full cost");
    cost_builds.fetch_add(1);
    fill_cost(ctx, table);
}
static void stub_cost_why(const unsigned char* ctx, unsigned char* table, void*) {
    cost_builds_with_reason.fetch_add(1);
    fill_cost(ctx, table);
}

// The resource object: slot 17 (+0x88) says "use me", slot 23 (+0xb8) compares the stockpile with the table.
struct ResourceObject { void** vtable; Country* country; };
static bool resource_use(ResourceObject*) { return true; }
static bool resource_afford(ResourceObject* self, const unsigned char* table, void*) {
    unsigned char* view;
    std::memcpy(&view, table, 8);
    std::int64_t* data;
    std::memcpy(&data, view, 8);
    for (int i = 0; i < resource_count; ++i)
        if (self->country->stock[i] < data[i]) return false;
    return true;
}
static void* resource_vtable[24];
static ResourceObject resource_objects[3];

static unsigned char* chkstk_stub() {  // __chkstk keeps every register; the test stack is committed
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 16, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    code[0] = 0xc3;
    return code;
}

static unsigned char* load_can_afford(relocated::Routine& run, const Routine& r, std::uint64_t rva, const unsigned char* chkstk) {
    static unsigned char database[0x80];
    std::int32_t count = resource_count;
    std::memcpy(database + 0x64, &count, 4);
    void* db = database;
    std::memcpy(run.data(rva_resources), &db, 8);
    void* fallback = &resource_objects[0];
    std::memcpy(run.data(rva_fallback), &fallback, 8);
    run.bind(rva_chkstk, chkstk);
    run.bind(rva_cost, reinterpret_cast<const void*>(&stub_cost));
    run.bind(rva_cost_why, reinterpret_cast<const void*>(&stub_cost_why));
    return run.load(r.code.data(), r.code.size(), rva, r.externals);
}

using CanAfford = bool (*)(const void*, const void*, void*);
static CanAfford hooked_afford = nullptr, plain_afford = nullptr;

// The stand-in search: scores `systems` systems, each asking CanAfford for `types` types for its country. The
// arguments carry: a = country index, b = systems, c = types, d = answers out, e/f/g = argument markers.
static std::atomic<int> searches{0};
__attribute__((noinline)) static void* fake_find_best(void* a, void* b, void* c, void* d, void* e, void* f, void* g) {
    searches.fetch_add(1);
    check(reinterpret_cast<std::uintptr_t>(e) == 0xe5 && reinterpret_cast<std::uintptr_t>(f) == 0xf6 &&
          reinterpret_cast<std::uintptr_t>(g) == 0x97, "all seven arguments reach the search");
    // Country 3 means "both 0 and 2, alternating": one search asking about two countries.
    const auto country = reinterpret_cast<std::uintptr_t>(a);
    const auto systems = static_cast<int>(reinterpret_cast<std::uintptr_t>(b));
    const auto types = static_cast<int>(reinterpret_cast<std::uintptr_t>(c));
    auto* answers = static_cast<std::vector<int>*>(d);
    for (int s = 0; s < systems; ++s)
        for (int t = 0; t < types; ++t) {
            const std::uintptr_t asked = country == 3 ? ((s + t) % 2 ? 2 : 0) : country;
            answers->push_back(hooked_afford(reinterpret_cast<const void*>(0x100 + t), fake_countries[asked].bytes, nullptr));
        }
    asm volatile("");
    return d;
}
using FindBest = void* (*)(void*, void*, void*, void*, void*, void*, void*);
static FindBest volatile search_entry = &fake_find_best;

static std::vector<int> search(int country, int systems, int types) {
    std::vector<int> answers;
    void* r = search_entry(reinterpret_cast<void*>(static_cast<std::uintptr_t>(country)),
                           reinterpret_cast<void*>(static_cast<std::uintptr_t>(systems)),
                           reinterpret_cast<void*>(static_cast<std::uintptr_t>(types)), &answers,
                           reinterpret_cast<void*>(0xe5), reinterpret_cast<void*>(0xf6), reinterpret_cast<void*>(0x97));
    check(r == &answers, "the search's return value comes back");
    return answers;
}
static std::vector<int> reference(int country, int systems, int types) {
    std::vector<int> answers;
    for (int s = 0; s < systems; ++s)
        for (int t = 0; t < types; ++t) {
            const int asked = country == 3 ? ((s + t) % 2 ? 2 : 0) : country;
            answers.push_back(plain_afford(reinterpret_cast<const void*>(0x100 + t), fake_countries[asked].bytes, nullptr));
        }
    return answers;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::mega_afford_cache), "named build offers mega_afford_cache");
    const auto& layout = build->mega_afford_cache;
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private mega_afford_cache fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTMAC01", 8), "fixture header");
    Routine afford = read_routine(input), best = read_routine(input);
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(afford.code.size() == layout.can_afford.size && best.code.size() == layout.find_best.size, "routine sizes match the build");

    // Fingerprints through the production check, at base + rva in a fake image.
    constexpr std::size_t slot = 0x2000;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 2 * slot, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image, afford.code.data(), afford.code.size());
    std::memcpy(image + slot, best.code.data(), best.code.size());
    smt::BuildAdapter local = *build;
    local.mega_afford_cache.can_afford.rva = 0;
    local.mega_afford_cache.find_best.rva = slot;
    check(!smt::mega_afford_routines_match(image, local), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, 2 * slot, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::mega_afford_routines_match(image, local), "both routines match their reviewed bytes");
    int refusals = 0;
    for (std::size_t at : {std::size_t{0}, afford.code.size() - 1, slot + best.code.size() / 2}) {
        image[at] ^= 0x01;
        check(!smt::mega_afford_routines_match(image, local), "a modified routine is refused");
        image[at] ^= 0x01;
        ++refusals;
    }
    {
        smt::BuildAdapter same = local;
        same.mega_afford_cache.find_best = same.mega_afford_cache.can_afford;
        check(!smt::mega_afford_routines_match(image, same), "one routine named twice is refused");
        ++refusals;
    }

    // FindBestPosition's real entry hooks under MinHook and is restored byte for byte; it is never run.
    check(MH_Initialize() == MH_OK, "MinHook");
    void* tramp = nullptr;
    check(MH_CreateHook(image + slot, reinterpret_cast<void*>(&smt::mega_find_best_entry), &tramp) == MH_OK &&
          MH_EnableHook(image + slot) == MH_OK, "FindBestPosition's entry hooks");
    check(MH_DisableHook(image + slot) == MH_OK && MH_RemoveHook(image + slot) == MH_OK &&
          !std::memcmp(image + slot, best.code.data(), best.code.size()), "FindBestPosition restored byte for byte");

    // The world: three countries, each with its resource object.
    for (auto& v : resource_vtable) v = nullptr;
    resource_vtable[0x88 / 8] = reinterpret_cast<void*>(&resource_use);
    resource_vtable[0xb8 / 8] = reinterpret_cast<void*>(&resource_afford);
    for (int i = 0; i < 3; ++i) {
        resource_objects[i] = {resource_vtable, &countries[i]};
        std::memcpy(fake_countries[i].bytes + country_id_offset, &countries[i].id, 4);
        void* object = &resource_objects[i];
        std::memcpy(fake_countries[i].bytes + country_resources_offset, &object, 8);
    }
    const unsigned char* chkstk = chkstk_stub();
    relocated::Routine plain_run, hooked_run;
    plain_afford = reinterpret_cast<CanAfford>(load_can_afford(plain_run, afford, layout.can_afford.rva, chkstk));
    unsigned char* hooked_entry = load_can_afford(hooked_run, afford, layout.can_afford.rva, chkstk);
    hooked_afford = reinterpret_cast<CanAfford>(hooked_entry);
    void* afford_tramp = nullptr;
    void* search_tramp = nullptr;
    check(MH_CreateHook(hooked_entry, reinterpret_cast<void*>(&smt::mega_can_afford_entry), &afford_tramp) == MH_OK &&
          MH_CreateHook(reinterpret_cast<void*>(&fake_find_best), reinterpret_cast<void*>(&smt::mega_find_best_entry), &search_tramp) == MH_OK,
          "hooks created");
    smt::original_mega_can_afford = reinterpret_cast<smt::MegaCanAfford>(afford_tramp);
    smt::original_mega_find_best = reinterpret_cast<smt::MegaFindBest>(search_tramp);
    smt::configure_mega_afford_cache();
    check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "hooks enabled");

    // The engine's own answers mix true and false across types and countries.
    const auto ref0 = reference(0, 1, 6), ref1 = reference(1, 1, 6), ref2 = reference(2, 1, 6);
    int trues = 0;
    for (int v : ref0) trues += v;
    for (int v : ref1) trues += v;
    for (int v : ref2) trues += v;
    check(trues > 0 && trues < 18, "the reference answers are mixed");

    // One search: 40 systems x 6 types. The engine computes each type once; the answers are the engine's.
    int before = cost_builds.load();
    check(search(0, 40, 6) == reference(0, 40, 6), "a search's answers equal the engine's");
    const int inside = cost_builds.load() - before - 240;  // minus the reference's 240
    check(inside == 6, "within one search the engine computes each (type, country) once");
    check(smt::mega_afford_cached() == 234 && smt::mega_afford_computed() == 6, "234 answers from the cache, 6 computed");

    // One search asking about two countries keeps them apart, and computes each (type, country) once.
    before = cost_builds.load();
    const auto both = search(3, 20, 6);
    const int both_inside = cost_builds.load() - before;
    check(both == reference(3, 20, 6), "a search asking about two countries gets each one's answers");
    check(both_inside == 12, "within one search the engine computes each (type, country) once, for two countries");

    // Outside a search, every call reaches the engine.
    before = cost_builds.load();
    for (int i = 0; i < 10; ++i) hooked_afford(reinterpret_cast<const void*>(0x100), fake_countries[0].bytes, nullptr);
    check(cost_builds.load() - before == 10, "outside a search every call reaches the engine");

    // A reason string always reaches the engine, inside a search too.
    struct ReasonSearch {
        __attribute__((noinline)) static void* run(void* a, void*, void*, void* d, void*, void*, void*) {
            const auto country = reinterpret_cast<std::uintptr_t>(a);
            int* reached = static_cast<int*>(d);
            char why[32];
            for (int i = 0; i < 5; ++i) {
                const int b = cost_builds_with_reason.load();
                hooked_afford(reinterpret_cast<const void*>(0x100), fake_countries[country].bytes, why);
                *reached += cost_builds_with_reason.load() - b;
            }
            return d;
        }
    };
    {
        void* reason_tramp = nullptr;
        check(MH_CreateHook(reinterpret_cast<void*>(&ReasonSearch::run), reinterpret_cast<void*>(&smt::mega_find_best_entry), &reason_tramp) == MH_OK &&
              MH_EnableHook(reinterpret_cast<void*>(&ReasonSearch::run)) == MH_OK, "reason search hooked");
        const auto saved = smt::original_mega_find_best;
        smt::original_mega_find_best = reinterpret_cast<smt::MegaFindBest>(reason_tramp);
        int reached = 0;
        FindBest volatile reason_entry = &ReasonSearch::run;  // through the hooked entry, never inlined
        reason_entry(reinterpret_cast<void*>(1), nullptr, nullptr, &reached, nullptr, nullptr, nullptr);
        smt::original_mega_find_best = saved;
        check(reached == 5, "every call asking for the reason reaches the engine");
    }

    // The cache ends with its search: a changed stockpile is seen by the next search.
    countries[1].stock[0] = 0; countries[1].stock[1] = 0; countries[1].stock[2] = 0; countries[1].stock[3] = 0;
    const auto poor = search(1, 3, 6);
    for (int v : poor) check(!v, "nothing is affordable with an empty stockpile");
    countries[1].stock[0] = countries[1].stock[1] = countries[1].stock[2] = countries[1].stock[3] = 100000;
    const auto rich = search(1, 3, 6);
    for (int v : rich) check(v, "everything is affordable after the stockpile grows");

    // More (type, country) pairs than the cache holds: still the engine's answers.
    check(search(2, 2, 40) == reference(2, 2, 40), "past the cache's capacity, answers stay the engine's");

    // Two threads searching at once, for countries with different answers, keep their own.
    std::atomic<int> wrong{0};
    auto worker = [&](int country) {
        const auto expect = reference(country, 5, 6);
        for (int i = 0; i < 300; ++i)
            if (search(country, 5, 6) != expect) wrong.fetch_add(1);
    };
    std::thread t0(worker, 0), t2(worker, 2);
    t0.join();
    t2.join();
    check(wrong.load() == 0, "concurrent searches keep their own answers");

    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    std::printf("PASS: %d searches; cached %llu, computed %llu; engine cost builds %d (with reason %d); %d refusals\n",
                searches.load(), static_cast<unsigned long long>(smt::mega_afford_cached()),
                static_cast<unsigned long long>(smt::mega_afford_computed()), cost_builds.load(),
                cost_builds_with_reason.load(), refusals);
    return 0;
}
