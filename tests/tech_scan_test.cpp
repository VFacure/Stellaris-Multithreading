// Feature tech_scan (second word, bit 59): the research alternatives' scan, extracted from the installed executable and
// run for real at its own RVA in a fake image, with the two leaves it relies on to keep registers (its stack probe and
// its flag test), over a model world: countries, their technology statuses with three areas of alternatives each, and a
// tech database. The scan's other callees are stubs: the can-research check and the weight read the model; the random
// generator, the weighted pick and the list routines log what they are given. The test enters the scan the way the
// daily refresh does (a call whose return address is the refresh's), or through another call site.
//
// The same seeded world runs the same game days with the engine alone and behind the feature's three mid-routine hooks.
// After every day every status's alternatives and the stubs' log must be the same:
//   - serving every pass; with every pass engine-checked; rerolls and the rare slots included;
//   - left to the engine: another call site, another thread, the script profiler's flag set, too few techs;
//   - under sabotage (a weight that flips a later tech's check, which no rule expects): checked as in the game, the
//     check sees it and ends the feature, and the days still equal the engine's; unchecked, they differ, which shows
//     the check is what keeps them equal.
// Usage: tech_scan_test.exe <build-id> <tech_scan.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
#include "tech_scan.hpp"
#include <atomic>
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

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { scan_code, check_code, chkstk_code, flag_code, code_count };

static const smt::TechScanLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000, other_entry = 0x3000;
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
// `sub rsp,0x28 ; call scan ; add rsp,0x28 ; ret` ending its call at `after`: the scan returns to `after`.
static std::uint64_t place_caller(std::uint64_t after) {
    const std::uint64_t start = after - 9;
    static const unsigned char head[] = {0x48, 0x83, 0xec, 0x28};
    static const unsigned char tail[] = {0x48, 0x83, 0xc4, 0x28, 0xc3};
    std::memcpy(image + start, head, sizeof head);
    image[after - 5] = 0xe8;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(L->scan.rva) - static_cast<std::int64_t>(after));
    std::memcpy(image + after - 4, &rel, 4);
    std::memcpy(image + after, tail, sizeof tail);
    return start;
}

// --- The model world ----------------------------------------------------------------------------------------------
// The engine's layouts the scan reads (tools/tech_scan.py's reviewed lines; the scan's own instructions for the rest).
constexpr std::size_t status_size = 0x200, status_country = 0x10, status_permanent = 0xc0;   // a list: +8 data, +0x14 count
constexpr std::size_t list_data = 8, list_capacity = 0x10, list_count = 0x14, list_size = 0x18;
constexpr std::size_t country_size = 0x3700, country_keys = 0x3640, country_key_count = 0x364c, country_values = 0x3668;
constexpr std::size_t tech_size = 0xa80, tech_index = 8, tech_flags = 0xa60, tech_groups = 0x9f0, tech_group_count = 0x9fc,
                      tech_factor_key = 0xa00;
constexpr std::size_t db_data = 0x58, db_count = 0x64, rules_flags = 0x19438;
constexpr std::int32_t rare_modifier = 0x24b;
constexpr std::uint32_t flag_never = 1u << 2, flag_rare = 1u << 3, flag_dangerous = 1u << 4;
static std::size_t area_list(int area) { return static_cast<std::size_t>(area + 0xb) * list_size; }

constexpr std::size_t arena_size = 64u << 20;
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

constexpr int countries = 12, max_techs = 900;
static int tech_count = 0;
static unsigned char *techs[max_techs], *tech_db = nullptr, *rules = nullptr, *statuses[countries], *country[countries];
static int tech_area[max_techs];
static std::int64_t factor_of[max_techs];             // a tech's factor for the group its index names, 0: none
static std::vector<std::uint8_t> can;                 // [country][tech]: the check's answer
static std::vector<std::int64_t> weight_of;            // [country][tech]
static std::mt19937_64 rng;
static std::uint64_t log_hash = 0, random_state = 0, weight_calls = 0;
static int day_now = 0;
static bool sabotage = false;
static std::atomic<std::uint64_t> checks_main{0}, checks_elsewhere{0}, tooltips{0};
static DWORD main_thread_id = 0;
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }
static std::int64_t pick_in(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }
static int country_of(const unsigned char* c) {
    for (int k = 0; k < countries; ++k) if (country[k] == c) return k;
    check(false, "a known country");
    return 0;
}
static int index_of(const unsigned char* tech) { return get<std::int32_t>(tech + tech_index); }

static void list_set(unsigned char* list, const std::vector<unsigned char*>& items) {
    const int n = static_cast<int>(items.size());
    unsigned char* data = take(static_cast<std::size_t>(n + 4) * 8);
    for (int i = 0; i < n; ++i) put<unsigned char*>(data + i * 8, items[i]);
    put<unsigned char*>(list + list_data, data);
    put<std::int32_t>(list + list_capacity, n + 4);
    put<std::int32_t>(list + list_count, n);
}

static void build_world(std::uint64_t seed, int per_area) {
    rng.seed(seed);
    arena_used = 0;
    log_hash = 0xcbf29ce484222325ull;
    random_state = seed * 0x9e3779b97f4a7c15ull + 1;
    weight_calls = 0;
    tech_count = per_area * 3;
    check(tech_count <= max_techs, "the model fits");
    rules = take(rules_flags + 16);
    put<std::uint32_t>(rules + rules_flags, (seed & 1) ? 0x20u : 0u);
    tech_db = take(0x80);
    unsigned char* data = take(static_cast<std::size_t>(tech_count) * 8);
    for (int t = 0; t < tech_count; ++t) {
        unsigned char* tech = techs[t] = take(tech_size);
        put<std::int32_t>(tech + tech_index, t);
        tech_area[t] = t % 3;
        std::uint32_t flags = 0;
        if (pick_in(0, 19) == 0) flags |= flag_never;
        if (pick_in(0, 9) == 0) flags |= flag_rare;
        if (pick_in(0, 14) == 0) flags |= flag_dangerous;
        put<std::uint32_t>(tech + tech_flags, flags);
        if (pick_in(0, 3) == 0) {           // the groups a drawn tech scales the remaining candidates by
            unsigned char* groups = take(16);
            put<std::int32_t>(groups, static_cast<std::int32_t>(t % 7));
            put<unsigned char*>(tech + tech_groups, groups);
            put<std::int32_t>(tech + tech_group_count, 1);
        }
        factor_of[t] = pick_in(0, 3) == 0 ? pick_in(20000, 300000) : 0;
        put<unsigned char*>(data + t * 8, tech);
    }
    put<unsigned char*>(tech_db + db_data, data);
    put<std::int32_t>(tech_db + db_count, tech_count);
    can.assign(static_cast<std::size_t>(countries) * tech_count, 0);
    weight_of.assign(static_cast<std::size_t>(countries) * tech_count, 0);
    for (int c = 0; c < countries; ++c) {
        for (int t = 0; t < tech_count; ++t) {
            can[c * tech_count + t] = pick_in(0, 2) != 0;
            const std::int64_t roll = pick_in(0, 39);
            weight_of[c * tech_count + t] = roll == 0 ? 0 : roll == 1 ? -pick_in(1, 9) * 100000
                                          : roll == 2 ? pick_in(4, 9) * 1000000000ll : pick_in(1, 400) * 100000;
        }
        unsigned char* owner = country[c] = take(country_size);
        if (c % 3 != 0) {                     // the rare slots: modifier 0x24b, one or two
            std::int32_t* keys = reinterpret_cast<std::int32_t*>(take(16));
            keys[0] = 7; keys[1] = rare_modifier;
            unsigned char* values = take(32);
            put<std::int64_t>(values + 16, c % 3 == 1 ? 100000 : 250000);
            put<std::int32_t*>(owner + country_keys, keys);
            put<std::int32_t>(owner + country_key_count, 2);
            put<unsigned char*>(owner + country_values, values);
        }
        unsigned char* status = statuses[c] = take(status_size);
        put<unsigned char*>(status + status_country, owner);
        std::vector<unsigned char*> permanent;
        for (int k = 0; k < 2; ++k) permanent.push_back(techs[pick_in(0, tech_count - 1)]);
        list_set(status + status_permanent, permanent);
        for (int area = 0; area < 3; ++area) {
            std::vector<unsigned char*> alternatives;
            const int held = static_cast<int>(pick_in(0, 3));
            for (int k = 0; k < held; ++k) {
                const int t = static_cast<int>(pick_in(0, per_area - 1)) * 3 + area;
                alternatives.push_back(techs[t]);
            }
            list_set(status + area_list(area), alternatives);
        }
    }
    put<unsigned char*>(image + external_at(scan_code, 0xe1, 2), tech_db);
    put<unsigned char*>(image + external_at(scan_code, 0x2b5, 2), rules);
    put<std::int64_t>(image + external_at(scan_code, 0x3ac, 2), 150000);
}

// Between days research completes and weights move.
static void between_days(int day) {
    day_now = day;
    for (int k = 0; k < tech_count / 4; ++k) {
        const int c = static_cast<int>(pick_in(0, countries - 1)), t = static_cast<int>(pick_in(0, tech_count - 1));
        can[c * tech_count + t] ^= 1;
        weight_of[c * tech_count + t] += pick_in(-50000, 50000);
    }
}

// --- The stubs ----------------------------------------------------------------------------------------------------
static bool stub_enough(const unsigned char* status, std::uint8_t area) {
    const std::uint64_t h = (static_cast<std::uint64_t>(day_now) * 131 + static_cast<std::uint64_t>(country_of(get<unsigned char*>(status + status_country))) * 7 + area) * 0x9e3779b97f4a7c15ull;
    return (h >> 61) < 3;                       // three days in eight the area keeps what it has
}
static std::int32_t stub_wanted(const unsigned char* status) { return 2 + country_of(get<unsigned char*>(status + status_country)) % 3; }
static std::uint8_t stub_check(const unsigned char* tech, const unsigned char* owner, void* tooltip) {
    if (tooltip) tooltips.fetch_add(1);
    (GetCurrentThreadId() == main_thread_id ? checks_main : checks_elsewhere).fetch_add(1, std::memory_order_relaxed);
    return can[static_cast<std::size_t>(country_of(owner)) * tech_count + static_cast<std::size_t>(index_of(tech))];
}
static void stub_erase(unsigned char* list, std::int32_t from, std::int32_t to) {
    unsigned char* data = get<unsigned char*>(list + list_data);
    const std::int32_t n = get<std::int32_t>(list + list_count);
    check(0 <= from && from < to && to <= n, "an erase inside the list");
    std::memmove(data + from * 8, data + to * 8, static_cast<std::size_t>(n - to) * 8);
    put<std::int32_t>(list + list_count, n - (to - from));
    note(0xe5);
    note(static_cast<std::uint64_t>(from));
}
static unsigned char* stub_build(const unsigned char* db, unsigned char* out, std::uint8_t area, const unsigned char*) {
    check(db == tech_db, "the area's list is built from the tech database");
    std::vector<unsigned char*> list;
    for (int t = 0; t < tech_count; ++t) if (tech_area[t] == area) list.push_back(techs[t]);
    std::memset(out, 0, list_size);
    list_set(out, list);
    return out;
}
static void* stub_memset(void* to, int value, std::size_t size) { return std::memset(to, value, size); }
static std::int64_t* stub_weight(const unsigned char* status, std::int64_t* out, const unsigned char* tech) {
    const int c = country_of(get<unsigned char*>(status + status_country)), t = index_of(tech);
    *out = weight_of[static_cast<std::size_t>(c) * tech_count + static_cast<std::size_t>(t)];
    if (sabotage && ++weight_calls % 5 == 0) {
        // A weight that writes: it flips the check of a later tech of the same area, which the loop asks next.
        for (int later = t + 3; later < tech_count; later += 3) {
            if (get<std::uint32_t>(techs[later] + tech_flags) & flag_never) continue;
            can[static_cast<std::size_t>(c) * tech_count + static_cast<std::size_t>(later)] ^= 1;
            break;
        }
    }
    return out;
}
static unsigned char* stub_vector(unsigned char* v) { std::memset(v, 0, list_size); return v; }
static std::int32_t stub_random(const char*, std::int32_t line) {
    random_state = random_state * 6364136223846793005ull + 1442695040888963407ull;
    const auto value = static_cast<std::int32_t>(random_state >> 33);
    note(static_cast<std::uint64_t>(line));
    note(static_cast<std::uint64_t>(value));
    return value;
}
static std::int32_t stub_pick(std::int32_t count, const std::int64_t* weights, std::int32_t random) {
    check(count > 0, "a pick from a non-empty list");
    std::uint64_t h = static_cast<std::uint32_t>(random);
    for (std::int32_t i = 0; i < count; ++i) h = (h ^ static_cast<std::uint64_t>(weights[i])) * 0x100000001b3ull;
    note(static_cast<std::uint64_t>(count));
    note(h);
    return static_cast<std::int32_t>(h % static_cast<std::uint64_t>(count));
}
static void stub_push(unsigned char* list, unsigned char* const* item) {
    const std::int32_t n = get<std::int32_t>(list + list_count), capacity = get<std::int32_t>(list + list_capacity);
    unsigned char* data = get<unsigned char*>(list + list_data);
    if (n >= capacity) {
        unsigned char* bigger = take(static_cast<std::size_t>(n * 2 + 8) * 8);
        if (n) std::memcpy(bigger, data, static_cast<std::size_t>(n) * 8);
        data = bigger;
        put<unsigned char*>(list + list_data, data);
        put<std::int32_t>(list + list_capacity, n * 2 + 8);
    }
    put<unsigned char*>(data + n * 8, *item);
    put<std::int32_t>(list + list_count, n + 1);
    // Which list: a status's area or its own list, or one of the scan's own (the rare picks), by where it lies.
    std::uint64_t where = 99;
    for (int c = 0; c < countries; ++c)
        if (list >= statuses[c] && list < statuses[c] + status_size) where = static_cast<std::uint64_t>(c) * 1000 + static_cast<std::uint64_t>(list - statuses[c]);
    note(where);
    note(static_cast<std::uint64_t>(index_of(*item)));
}
static unsigned char* stub_factors(unsigned char* out, const unsigned char* key) {
    const int t = index_of(key - tech_factor_key);
    std::memset(out, 0, list_size);
    if (factor_of[t]) {
        unsigned char* pairs = take(16);
        put<std::int32_t>(pairs, static_cast<std::int32_t>((t * 5) % 7));
        put<std::int64_t>(pairs + 8, factor_of[t]);
        put<unsigned char*>(out + list_data, pairs);
        put<std::int32_t>(out + list_capacity, 1);
        put<std::int32_t>(out + list_count, 1);
    }
    return out;
}
static void stub_drop(unsigned char*) {}
static std::uint8_t stub_area(const unsigned char* tech, const unsigned char*) { return static_cast<std::uint8_t>(tech_area[index_of(tech)]); }
static void stub_trap() { check(false, "the engine called a function the test did not provide"); }

static std::uint64_t world_hash() {
    std::uint64_t h = log_hash;
    for (int c = 0; c < countries; ++c)
        for (int area = 0; area < 3; ++area) {
            const unsigned char* list = statuses[c] + area_list(area);
            const std::int32_t n = get<std::int32_t>(list + list_count);
            h = (h ^ static_cast<std::uint64_t>(n)) * 0x100000001b3ull;
            for (std::int32_t i = 0; i < n; ++i)
                h = (h ^ static_cast<std::uint64_t>(index_of(get<unsigned char*>(get<unsigned char*>(list + list_data) + i * 8)))) * 0x100000001b3ull;
        }
    return h;
}

using Scan = void (*)(unsigned char* status, std::uint64_t area, std::uint64_t reroll);
static std::uint64_t daily_entry = 0;
static std::vector<std::uint64_t> run_days(std::uint64_t seed, int per_area, int days, std::uint64_t entry) {
    build_world(seed, per_area);
    const auto scan = reinterpret_cast<Scan>(image + entry);
    std::vector<std::uint64_t> trace;
    for (int day = 0; day < days; ++day) {
        between_days(day);
        for (int c = 0; c < countries; ++c)
            for (int area = 0; area < 3; ++area) scan(statuses[c], static_cast<std::uint64_t>(area), (day + c) % 9 == 4 ? 1 : 0);
        trace.push_back(world_hash());
    }
    return trace;
}
static void same(const std::vector<std::uint64_t>& engine, const std::vector<std::uint64_t>& feature, const char* what) {
    check(engine.size() == feature.size(), "the runs have the same number of days");
    for (std::size_t day = 0; day < engine.size(); ++day)
        if (engine[day] != feature[day]) {
            std::fprintf(stderr, "day %zu differs from the engine's (%s)\n", day, what);
            check(false, "a day behind the hooks ends in another state than the engine's");
        }
}

struct ThreadRun { std::uint64_t seed; int per_area, days; std::vector<std::uint64_t> trace; };
static DWORD WINAPI on_other_thread(void* context) {
    auto* run = static_cast<ThreadRun*>(context);
    run->trace = run_days(run->seed, run->per_area, run->days, daily_entry);
    return 0;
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
    check(argc == 3, "usage: tech_scan_test <build-id> <tech_scan.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::tech_scan)) != 0, "the build offers tech_scan");
    L = &build->tech_scan;
    image_size = build->image_size;
    main_thread_id = GetCurrentThreadId();

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private tech scan fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTTSC01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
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
    check(code[scan_code].rva == L->scan.rva && smt::routine_matches(L->scan, code[scan_code].bytes.data(), code[scan_code].bytes.size()) &&
          code[check_code].rva == L->can_research.rva &&
          smt::routine_matches(L->can_research, code[check_code].bytes.data(), code[check_code].bytes.size()),
          "fixture routines are the build's routines");
    check(external_at(scan_code, 0x117, 0) == code[chkstk_code].rva && external_at(scan_code, 0x543, 0) == code[flag_code].rva,
          "the scan's stack probe and flag test are the fixture's leaves");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    daily_entry = place_caller(L->daily_return);
    const std::uint64_t other = place_caller(other_entry + 9);
    check(smt::tech_scan_routines_match(image, *L), "the fake image holds the reviewed routines, runs and daily call");
    {
        // Each condition the check names, against a copy it must refuse.
        smt::TechScanLayout wrong = *L;
        wrong.daily_return += 1;
        check(!smt::tech_scan_routines_match(image, wrong), "a daily return that does not follow a call of the scan is refused");
        wrong = *L;
        wrong.skipped = wrong.passed;
        check(!smt::tech_scan_routines_match(image, wrong), "a skip target before the loop's next step is refused");
    }

    // The stubs, by the scan's call sites (the same offsets on every build the shape admits); the check last, after
    // the routine check above read its bytes.
    struct Stub { std::uint32_t offset; const void* function; };
    const Stub stubs[] = {
        {0x39, reinterpret_cast<const void*>(&stub_enough)}, {0x59, reinterpret_cast<const void*>(&stub_wanted)},
        {0x8f, reinterpret_cast<const void*>(&stub_check)}, {0xa6, reinterpret_cast<const void*>(&stub_erase)},
        {0xe8, reinterpret_cast<const void*>(&stub_build)}, {0x129, reinterpret_cast<const void*>(&stub_memset)},
        {0x391, reinterpret_cast<const void*>(&stub_weight)}, {0x4c2, reinterpret_cast<const void*>(&stub_vector)},
        {0x50e, reinterpret_cast<const void*>(&stub_random)}, {0x51f, reinterpret_cast<const void*>(&stub_pick)},
        {0x572, reinterpret_cast<const void*>(&stub_push)}, {0x617, reinterpret_cast<const void*>(&stub_factors)},
        {0x709, reinterpret_cast<const void*>(&stub_drop)}, {0x7b9, reinterpret_cast<const void*>(&stub_area)},
        {0x7f1, reinterpret_cast<const void*>(&stub_drop)},
    };
    std::vector<std::uint64_t> stubbed;
    for (const Stub& s : stubs) {
        const std::uint64_t target = external_at(scan_code, s.offset, 0);
        bool seen = false;
        for (const auto t : stubbed) seen |= t == target;
        check(!seen, "one stub per callee");
        stubbed.push_back(target);
        place_stub(target, s.function);
    }
    check(stubbed[2] == L->can_research.rva && external_at(scan_code, 0x265, 0) == L->can_research.rva,
          "the loop's call and the keep loop's call are the check");
    for (const auto& e : code[scan_code].externals) {
        if (e.kind > 1 || e.target == code[chkstk_code].rva || e.target == code[flag_code].rva) continue;
        bool seen = false;
        for (const auto t : stubbed) seen |= t == e.target;
        if (!seen) { place_stub(e.target, reinterpret_cast<const void*>(&stub_trap)); stubbed.push_back(e.target); }
    }
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    // Which techs the loop asks: marks and the never flag, as the scan's own instructions test them.
    {
        build_world(5, 30);
        std::vector<unsigned char> marks(static_cast<std::size_t>(tech_count), 0);
        unsigned char* tech = techs[3];
        put<std::uint32_t>(tech + tech_flags, 0);
        check(smt::tech_scan_asks(tech, marks.data(), false), "an unmarked tech is asked");
        marks[3] = 0xff;
        check(!smt::tech_scan_asks(tech, marks.data(), false), "an alternative already is not asked");
        check(smt::tech_scan_asks(tech, marks.data(), true), "a reroll asks the alternatives again");
        marks[3] = 1;
        check(smt::tech_scan_asks(tech, marks.data(), false), "only the alternative mark passes a tech over");
        put<std::uint32_t>(tech + tech_flags, flag_never);
        check(!smt::tech_scan_asks(tech, marks.data(), true), "a tech flagged never is never asked");
    }

    constexpr std::uint64_t seed = 0x7ec5;
    constexpr int per_area = 120, days = 60;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);

    // 1. The engine alone.
    const std::vector<std::uint64_t> engine = run_days(seed, per_area, days, daily_entry);
    check(checks_main.load() > 0 && tooltips.load() == 0, "the engine's scans asked checks, never with a tooltip");
    check(run_days(seed, per_area, days, other) == engine, "the other call site runs the same scan");
    const std::vector<std::uint64_t> engine_rules = run_days(seed + 1, per_area, days, daily_entry);
    const std::vector<std::uint64_t> engine_small = run_days(seed, 4, 20, daily_entry);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_days(seed, per_area, days, daily_entry);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own days");

    // 2. The feature's three runs.
    smt::configure_tech_scan(image, *L, main_thread_id);
    smt::MidHookSpec specs[smt::tech_scan_runs];
    smt::MidHook hooks[smt::tech_scan_runs];
    check(smt::tech_scan_specs(image, *L, specs) == smt::tech_scan_runs, "three runs");
    check(smt::prepare_mid_hooks(specs, smt::tech_scan_runs, hooks), "prepare the runs");
    check(smt::apply_mid_hooks(hooks, smt::tech_scan_runs), "write the runs");

    smt::reset_tech_scan_for_tests(0, 0);
    checks_elsewhere = 0;
    same(engine, run_days(seed, per_area, days, daily_entry), "serving");
    smt::TechScanTotals t = smt::tech_scan_totals();
    check(t.passes > 100 && t.served > t.passes * 10 && t.checks >= t.served, "the workers computed the scans' checks and the loops took them");
    check(checks_elsewhere.load() > 0, "the checks ran on the worker pool");
    check(tooltips.load() == 0, "the workers ask every check without a tooltip");
    check(t.other_caller == 0 && t.mismatches == 0 && smt::tech_scan_active(), "every scan was the daily refresh's and nothing differed");
    std::printf("serving: %llu scans, %llu checks on the workers, %llu served, %llu without a usable answer\n",
                static_cast<unsigned long long>(t.passes), static_cast<unsigned long long>(t.checks),
                static_cast<unsigned long long>(t.served), static_cast<unsigned long long>(t.no_entry));
    smt::reset_tech_scan_for_tests(0, 0);
    same(engine_rules, run_days(seed + 1, per_area, days, daily_entry), "serving, the clamped rare slots");

    smt::reset_tech_scan_for_tests(1u << 30, 0);
    same(engine, run_days(seed, per_area, days, daily_entry), "engine-checked");
    t = smt::tech_scan_totals();
    check(t.served == 0 && t.engine_checked > t.passes * 10, "an engine-checked pass serves nothing and compares every check");
    check(t.mismatches == 0 && smt::tech_scan_active(), "the workers' checks equal the engine's");

    smt::reset_tech_scan_for_tests(0, 0);
    same(engine, run_days(seed, per_area, days, other), "another call site");
    t = smt::tech_scan_totals();
    check(t.passes == 0 && t.served == 0 && t.other_caller > 0, "a scan the daily refresh did not call is left to the engine");

    smt::reset_tech_scan_for_tests(0, 0);
    ThreadRun elsewhere{seed, per_area, days, {}};
    HANDLE thread = CreateThread(nullptr, 1u << 20, &on_other_thread, &elsewhere, 0, nullptr);
    check(thread != nullptr && WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0, "the other thread's days ran");
    CloseHandle(thread);
    same(engine, elsewhere.trace, "another thread");
    t = smt::tech_scan_totals();
    check(t.passes == 0 && t.served == 0 && t.other_caller > 0, "a scan off the main thread is left to the engine");

    smt::reset_tech_scan_for_tests(0, 0);
    image[L->profiler_flag_global_rva] = 1;
    same(engine, run_days(seed, per_area, days, daily_entry), "the profiler on");
    image[L->profiler_flag_global_rva] = 0;
    t = smt::tech_scan_totals();
    check(t.passes == 0 && t.served == 0 && t.declined > 0, "with the script profiler on the engine asks every check");

    smt::reset_tech_scan_for_tests(0, 0);
    same(engine_small, run_days(seed, 4, 20, daily_entry), "too few techs");
    t = smt::tech_scan_totals();
    check(t.passes == 0 && t.declined > 0 && t.served == 0, "a list below the fork's minimum is left to the engine");

    sabotage = true;
    smt::reset_tech_scan_for_tests(0, 0);
    check(run_days(seed, per_area, days, daily_entry) != engine_sabotaged, "an unchecked sabotage changes the days (the test can fail)");
    lines.clear();
    smt::reset_tech_scan_for_tests(smt::tech_scan_check_first, smt::tech_scan_check_every);
    same(engine_sabotaged, run_days(seed, per_area, days, daily_entry), "sabotaged");
    t = smt::tech_scan_totals();
    check(t.mismatches > 0 && !smt::tech_scan_active(), "a write no rule expects is seen by the check and ends the feature");
    bool logged = false;
    for (const std::string& line : lines) logged |= line.find("offload tech_scan: failed") != std::string::npos;
    check(logged, "the end is logged");
    const std::uint64_t served_before = t.served;
    same(engine_sabotaged, run_days(seed, per_area, days, daily_entry), "after the feature ended");
    check(smt::tech_scan_totals().served == served_before, "an ended feature serves nothing");
    sabotage = false;

    check(smt::apply_mid_hooks(hooks, smt::tech_scan_runs, true), "restore the runs");
    for (const smt::MidSite* run : {&L->fork, &L->serve, &L->check})
        check(std::memcmp(image + run->site, run->original, run->length) == 0, "a run holds its original bytes again");
    same(engine, run_days(seed, per_area, days, daily_entry), "restored");
    std::printf("PASS tech_scan: %d countries, %d techs, %d days; game was not launched\n", countries, per_area * 3, days);
    return 0;
}
