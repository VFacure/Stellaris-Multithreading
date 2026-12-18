// Feature planet_icon_resources (second word, bit 51): the planet icons' update helper and the icon's resources
// routine, extracted from the installed executable and run for real at their own RVAs in a fake image, over a model
// system view: icons, planets with deposits, countries, the viewing country. Their callees are stubs at their RVAs; the
// planet's resource virtual is a model that adds each deposit's amount into the three tables, per country, the way the
// engine's does (a country mask, then an add per deposit).
//
// The same seeded world runs the same passes with the engine alone and behind the feature's four mid-routine hooks.
// After every pass the icons' kept tables and the stubs' call log (the icon rebuilds see the tables) must be the same:
//   - serving every pass (no engine-checked pass);
//   - with every pass engine-checked (nothing served; each engine table compared with the workers');
//   - with one shown planet (below the fork's minimum: the framework hands the pass back);
//   - under sabotage: an icon's rebuild changes a later planet's deposit inside the loop, which no rule of the feature
//     expects; the check must see the difference, end the feature with a log line, and the passes still equal the
//     engine's.
// The world also changes between passes: deposits, country masks, icons shown and hidden, a planet the viewer cannot
// see, a new planet, and the country count, so the fork's remembered planets and the serve's checks are all exercised.
// Usage: planet_icon_resources_test.exe <build-id> <planet_icon_resources.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
#include "planet_icon_resources.hpp"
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
using namespace smt::planet_icon_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { helper_code, resources_code, code_count };

static const smt::PlanetIconResourcesLayout* L = nullptr;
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
static bool has_external(int routine, std::uint32_t offset, std::uint32_t kind) {
    for (const auto& e : code[routine].externals)
        if (e.offset == offset && (kind == 2 ? e.kind == 2 : e.kind <= 1)) return true;
    return false;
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

constexpr int planet_capacity = 24, deposit_count = 6, country_capacity = 96;
constexpr std::size_t icon_size = 0x8c8, planet_size = 0x200, widget_size = 0x200;
constexpr std::size_t icon_kept[4] = {0x718, 0x738, 0x758, 0x778};   // the tables the icon keeps (vector objects)
constexpr std::size_t icon_widget = 0x8c0;
constexpr std::size_t planet_visible = 0x40, planet_deposits = 0x48;  // the model planet: seen by the viewer; deposits
constexpr std::size_t deposit_size = 16;                              // a model deposit: amount, table, mask seed
constexpr std::size_t entry_update_slot = 0x18, entry_expired_slot = 0x20;  // the helper's two calls on an icon
constexpr std::size_t vector_data = 0, vector_capacity = 8, vector_count = 0xc;
static std::mt19937_64 rng;
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static unsigned char *list = nullptr, *planet_objects = nullptr, *countries = nullptr, *viewer = nullptr, *other_viewer = nullptr,
                     *game_state = nullptr, *null_planet = nullptr;
static unsigned char* planets[planet_capacity];
static unsigned char* icons[planet_capacity];
static int planet_total = 0;
static std::uint32_t country_mask[country_capacity];
static void* planet_vtable[0x200 / 8];
static void* widget_vtable[0x320 / 8];
static void* widget_inner_vtable[0x60 / 8];
static unsigned char* widget_inner_result = nullptr;
static bool sabotage = false;
static int current_pass = -1;          // the pass the helper is running, or -1 between passes
static bool born_in_loop = false;      // the country born inside a loop (once per run)
static std::uint64_t log_hash = 0;
static std::uint64_t resource_calls = 0;
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }

static std::uint64_t stub_zero() { return 0; }
[[noreturn]] static void stub_trap() { check(false, "the engine called a routine the model world does not answer"); std::_Exit(1); }
static const unsigned char* stub_viewer(const unsigned char* holder) { return holder; }   // the model holder is the country
static const unsigned char* stub_planet_system(const unsigned char* self) { return self - planet_resources; }
// The visibility test the routine asks first: the model planet's flag (the second argument is what slot 0x80 gave).
static std::uint64_t stub_visible(const unsigned char*, const unsigned char* planet) { return planet[planet_visible]; }
static std::uint64_t stub_known(const unsigned char* self, const unsigned char*) { return (self - planet_resources)[planet_visible]; }
static void* stub_copy(void* to, const void* from, std::size_t size) { return std::memcpy(to, from, size); }
// The kept table's resize: room for `count` amounts.
static void stub_resize(unsigned char* vector, std::int32_t count) {
    if (get<std::int32_t>(vector + vector_capacity) >= count) return;
    unsigned char* data = take(static_cast<std::size_t>(count) * 8);
    std::memcpy(data, get<unsigned char*>(vector + vector_data), static_cast<std::size_t>(get<std::int32_t>(vector + vector_count)) * 8);
    put<unsigned char*>(vector + vector_data, data);
    put<std::int32_t>(vector + vector_capacity, count);
}
static void stub_fourth_table(const unsigned char*, unsigned char* table) {
    // The fourth table (the routine fills it after the call): one mark per country the viewer meets.
    unsigned char* header = get<unsigned char*>(table);
    auto* data = get<std::int64_t*>(header);
    for (int c = 0; c < get<std::int32_t>(header + 0xc); ++c) data[c] = (country_mask[c] >> 7) & 1;
    // Once per run, a country is born inside the loop: the later calls of that pass meet another country count.
    if (current_pass == 95 && !born_in_loop) {
        born_in_loop = true;
        put<std::int32_t>(countries + country_count, get<std::int32_t>(countries + country_count) + 1);
    }
}
static void stub_records(const unsigned char* planet, const unsigned char*) { note(get<std::uint32_t>(planet + planet_id)); }
static std::int64_t table_sum(const unsigned char* table) {
    const unsigned char* header = get<unsigned char*>(table);
    const auto* data = get<const std::int64_t*>(header);
    std::int64_t h = 0;
    for (int c = 0; c < get<std::int32_t>(header + 0xc); ++c) h = h * 31 + data[c];
    return h;
}
// The icon's rebuild: it sees all four tables. Under sabotage it changes the deposit of a later planet of the loop.
static void stub_rebuild(unsigned char*, unsigned char* icon, unsigned char* a, unsigned char* b, unsigned char* c, unsigned char* d,
                         unsigned char*) {
    note(get<std::uint32_t>(icon + entry_planet_id));
    note(static_cast<std::uint64_t>(table_sum(a))); note(static_cast<std::uint64_t>(table_sum(b)));
    note(static_cast<std::uint64_t>(table_sum(c))); note(static_cast<std::uint64_t>(table_sum(d)));
    if (sabotage) {
        unsigned char* later = planets[(get<std::uint32_t>(icon + entry_planet_id) + 3) % planet_total];
        put<std::int64_t>(later + planet_deposits, get<std::int64_t>(later + planet_deposits) + 7);
    }
}
static unsigned char* stub_widget_inner(unsigned char*) { return widget_inner_result; }

// The planet's resource virtual, as a model of the engine's: per deposit, a country mask, then an add per country.
static std::uint64_t model_resources(const unsigned char* self, const unsigned char* view, unsigned char* first,
                                     unsigned char* second, unsigned char* third) {
    ++resource_calls;
    const unsigned char* planet = self - planet_resources;
    unsigned char* out[3] = {first, second, third};
    const std::int32_t n = get<std::int32_t>(countries + country_count);
    for (int d = 0; d < deposit_count; ++d) {
        const unsigned char* deposit = planet + planet_deposits + d * deposit_size;
        const std::int64_t amount = get<std::int64_t>(deposit);
        const int table = get<std::int32_t>(deposit + 8) % 3;
        const std::uint32_t seed = get<std::uint32_t>(deposit + 12);
        auto* data = get<std::int64_t*>(get<unsigned char*>(out[table]));
        for (int c = 0; c < n; ++c)
            if (((country_mask[c] ^ seed) & 3) != 0 && view) data[c] += amount + c;
    }
    return 1;
}

// A planet's id: a generation in the top byte, its slot in the planet table below.
static std::uint32_t planet_id_of(int k) { return 0x03000000u + 17u * static_cast<std::uint32_t>(k) + 1u; }

static void new_planet(int k, std::uint32_t id) {
    unsigned char* planet = take(planet_size);
    put<std::uint32_t>(planet + planet_id, id);
    put<void**>(planet + planet_resources, planet_vtable);
    planet[planet_visible] = k % 7 != 5;                          // one planet in seven the viewer cannot see
    for (int d = 0; d < deposit_count; ++d) {
        unsigned char* deposit = planet + planet_deposits + d * deposit_size;
        put<std::int64_t>(deposit, pick(0, 400000));
        put<std::int32_t>(deposit + 8, static_cast<std::int32_t>(pick(0, 2)));
        put<std::uint32_t>(deposit + 12, static_cast<std::uint32_t>(pick(0, 0xffff)));
    }
    unsigned char* slots = get<unsigned char*>(planet_objects + table_slots);
    put<unsigned char*>(slots + (id & slot_mask) * slot_size + slot_object, planet);
    planets[k] = planet;
    unsigned char* icon = take(icon_size);
    put<const unsigned char*>(icon, image + L->entry_vtable_rva);
    icon[entry_shown] = 1;
    put<std::uint32_t>(icon + entry_planet_id, id);
    // The tables the icon keeps start at the country count, all zero, so the first update rebuilds the icon.
    const std::int32_t n = get<std::int32_t>(countries + country_count);
    for (std::size_t kept : icon_kept) {
        unsigned char* vector = take(0x10);
        put<unsigned char*>(vector + vector_data, take(static_cast<std::size_t>(n) * 8));
        put<std::int32_t>(vector + vector_capacity, n);
        put<std::int32_t>(vector + vector_count, n);
        put<unsigned char*>(icon + kept, vector);
    }
    unsigned char* widget = take(widget_size);
    put<void**>(widget, widget_vtable);
    put<void**>(widget + 0x108, widget_inner_vtable);
    put<unsigned char*>(icon + icon_widget, widget);
    icons[k] = icon;
}

static void build_world(std::uint64_t seed, int shown) {
    arena_used = 0;
    rng.seed(seed);
    log_hash = 0;
    resource_calls = 0;
    born_in_loop = false;
    std::memset(planets, 0, sizeof planets);
    std::memset(icons, 0, sizeof icons);
    planet_objects = take(0x40);
    put<unsigned char*>(planet_objects + table_slots, take(0x400 * slot_size));
    put<std::uint32_t>(planet_objects + table_capacity, 0x400);
    countries = take(0x80);
    put<std::int32_t>(countries + country_count, 40);
    for (auto& m : country_mask) m = static_cast<std::uint32_t>(pick(0, 0xffffff));
    viewer = take(0x40);
    other_viewer = take(0x40);
    game_state = take(0x1000);                                     // +0xe88 stays null: the routine's other path is off
    null_planet = take(planet_size);
    put<void**>(null_planet + planet_resources, planet_vtable);
    widget_inner_result = take(0x40);
    put<unsigned char*>(image + L->planet_table_global_rva, planet_objects);
    put<unsigned char*>(image + L->country_table_global_rva, countries);
    put<unsigned char*>(image + L->viewer_global_rva, viewer);
    put<unsigned char*>(image + external_at(resources_code, 0x7d, 2), game_state);
    put<unsigned char*>(image + external_at(resources_code, 0x67, 2), null_planet);
    planet_total = shown;
    for (int k = 0; k < shown; ++k) new_planet(k, planet_id_of(k));
    list = take(0x40);
    unsigned char* entries = take(planet_capacity * 8);
    for (int k = 0; k < shown; ++k) put<unsigned char*>(entries + k * 8, icons[k]);
    put<unsigned char*>(list + list_entries, entries);
    put<std::int32_t>(list + list_count, shown);
}

static void icon_update(unsigned char* icon);
static void between_passes(int pass) {
    if (pass == 95)                                                // every icon rebuilds in the pass a country is born in,
        for (int k = 0; k < planet_total; ++k)                     // so the new country's amounts reach the kept tables
            put<std::int64_t>(planets[k] + planet_deposits, get<std::int64_t>(planets[k] + planet_deposits) + 1);
    if (pass % 11 == 6) {                                          // an icon updated outside the loop, after a change
        put<std::int64_t>(planets[0] + planet_deposits, get<std::int64_t>(planets[0] + planet_deposits) + 1000);
        icon_update(icons[0]);
    }
    if (pass % 2 == 1) {                                           // a deposit changes
        unsigned char* planet = planets[pick(0, planet_total - 1)];
        put<std::int64_t>(planet + planet_deposits + pick(0, deposit_count - 1) * deposit_size, pick(0, 400000));
    }
    if (pass % 5 == 2) country_mask[pick(0, country_capacity - 1)] ^= 1u << pick(0, 3);   // a country's mask changes
    if (pass % 9 == 4 && planet_total > 2) {                       // an icon is hidden, or shown again
        unsigned char* icon = icons[pick(0, planet_total - 1)];
        icon[entry_shown] = !icon[entry_shown];
    }
    if (pass == 37 && planet_total + 1 < planet_capacity) {        // a new planet in the system
        new_planet(planet_total, planet_id_of(planet_total));
        unsigned char* entries = get<unsigned char*>(list + list_entries);
        put<unsigned char*>(entries + planet_total * 8, icons[planet_total]);
        ++planet_total;
        put<std::int32_t>(list + list_count, planet_total);
    }
    if (pass == 61) put<std::int32_t>(countries + country_count, 44);   // a country is born: every table grows
    if (pass == 83) put<unsigned char*>(image + L->viewer_global_rva, other_viewer);
}

static std::uint64_t world_hash() {
    std::uint64_t h = log_hash;
    const auto mix = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001b3ull; };
    for (int k = 0; k < planet_total; ++k)
        for (std::size_t kept : icon_kept) {
            const unsigned char* vector = get<unsigned char*>(icons[k] + kept);
            const std::int32_t n = get<std::int32_t>(vector + vector_count);
            mix(static_cast<std::uint64_t>(n));
            for (int c = 0; c < n; ++c) mix(static_cast<std::uint64_t>(get<std::int64_t>(get<unsigned char*>(vector + vector_data) + c * 8)));
        }
    return h;
}

using Helper = void (*)(unsigned char* list, unsigned char* removed, unsigned char* other);
static unsigned char* removed_list = nullptr;
static std::vector<std::uint64_t> run_passes(std::uint64_t seed, int shown, int count) {
    build_world(seed, shown);
    removed_list = take(0x40);
    const auto helper = reinterpret_cast<Helper>(image + L->helper.rva);
    std::vector<std::uint64_t> trace;
    for (int pass = 0; pass < count; ++pass) {
        between_passes(pass);
        current_pass = pass;
        helper(list, removed_list, removed_list);
        current_pass = -1;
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

// The icon's update (its vtable's slot 3): the real update calls the resources routine with the icon.
using Resources = void (*)(unsigned char* icon);
static void icon_update(unsigned char* icon) { reinterpret_cast<Resources>(image + L->resources.rva)(icon); }

static std::vector<std::string> lines;
static void keep_line(const char* line) noexcept { try { lines.emplace_back(line); } catch (...) {} }

// A fault inside the fake image names its RVA; code in the fake image has no unwind data, so a vectored handler sees it.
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
    check(argc == 3, "usage: planet_icon_resources_test <build-id> <planet_icon_resources.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::planet_icon_resources)) != 0, "the build offers planet_icon_resources");
    L = &build->planet_icon_resources;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private planet icon fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTPIR01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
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
    const smt::Routine* named[code_count] = {&L->helper, &L->resources};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(smt::planet_icon_resources_routines_match(image, *L), "the fake image holds the reviewed routines and runs");

    // Every direct callee is a trap, except the ones the model world answers. The stack probe keeps rax and rcx: a bare ret.
    // The reviewed shapes differ before the first table: 4.6.2 asks whether the viewer knows the planet through a direct
    // call at +0xc2 (rcx the planet's +0x20 subobject, as for the slot), where 4.6.0 and 4.6.1 call the planet's slot
    // 0x198, and so its first stack probe is at +0x142 (+0x148 before).
    const bool direct_known = has_external(resources_code, 0xc2, 0);
    const std::uint64_t known = direct_known ? external_at(resources_code, 0xc2, 0) : 0;
    const std::uint64_t probe = external_at(resources_code, direct_known ? 0x142 : 0x148, 0), job = external_at(helper_code, 0x1ad, 0),
                        visible = external_at(resources_code, 0xa4, 0), seen_other = external_at(resources_code, 0xb3, 0),
                        fourth = external_at(resources_code, 0x3e5, 0), resize = external_at(resources_code, 0x50d, 0),
                        copy = external_at(resources_code, 0x522, 0), records = external_at(resources_code, 0x637, 0),
                        rebuild = external_at(resources_code, 0x678, 0);
    check(L->viewer_getter_rva == external_at(resources_code, 0x75, 0), "the viewer getter is the routine's");
    std::vector<std::uint64_t> stubbed;
    for (const auto& c : code)
        for (const auto& e : c.externals) {
            if (e.kind > 1) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            if (e.target == probe) { image[probe] = 0xc3; continue; }
            const void* function = e.target == job ? reinterpret_cast<const void*>(&stub_zero)
                                 : e.target == L->viewer_getter_rva ? reinterpret_cast<const void*>(&stub_viewer)
                                 : e.target == visible ? reinterpret_cast<const void*>(&stub_visible)
                                 : e.target == seen_other ? reinterpret_cast<const void*>(&stub_zero)
                                 : known && e.target == known ? reinterpret_cast<const void*>(&stub_known)
                                 : e.target == fourth ? reinterpret_cast<const void*>(&stub_fourth_table)
                                 : e.target == resize ? reinterpret_cast<const void*>(&stub_resize)
                                 : e.target == copy ? reinterpret_cast<const void*>(&stub_copy)
                                 : e.target == records ? reinterpret_cast<const void*>(&stub_records)
                                 : e.target == rebuild ? reinterpret_cast<const void*>(&stub_rebuild)
                                 : reinterpret_cast<const void*>(&stub_trap);
            place_stub(e.target, function);
        }
    // The icon's vtable lives at its reviewed RVA: the fork compares an icon's vtable with it.
    void** icon_vtable = reinterpret_cast<void**>(image + L->entry_vtable_rva);
    for (int k = 0; k < 16; ++k) icon_vtable[k] = reinterpret_cast<void*>(&stub_trap);
    icon_vtable[entry_update_slot / 8] = reinterpret_cast<void*>(&icon_update);
    icon_vtable[entry_expired_slot / 8] = reinterpret_cast<void*>(&stub_zero);   // true would remove the icon
    for (auto& slot : planet_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    planet_vtable[0x80 / 8] = reinterpret_cast<void*>(&stub_planet_system);
    planet_vtable[0x198 / 8] = reinterpret_cast<void*>(&stub_known);
    planet_vtable[resources_slot / 8] = reinterpret_cast<void*>(&model_resources);
    for (auto& slot : widget_vtable) slot = reinterpret_cast<void*>(&stub_zero);
    for (auto& slot : widget_inner_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    widget_inner_vtable[0x58 / 8] = reinterpret_cast<void*>(&stub_widget_inner);
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    constexpr std::uint64_t seed = 0x91c;
    constexpr int shown = 14, passes = 120;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);

    // 1. The engine alone.
    const std::vector<std::uint64_t> engine = run_passes(seed, shown, passes);
    const std::uint64_t engine_calls = resource_calls;
    std::printf("engine alone: %llu resource calls over %d passes\n", static_cast<unsigned long long>(engine_calls), passes);
    check(engine_calls > static_cast<std::uint64_t>(passes) * 4, "the engine's passes call the resource virtual for the planets the viewer sees");
    const std::vector<std::uint64_t> engine_one = run_passes(seed + 1, 1, 30);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_passes(seed, shown, passes);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own passes");

    // 2. The feature's four runs.
    smt::configure_planet_icon_resources(image, *L);
    smt::MidHookSpec specs[smt::planet_icon_resources_runs];
    smt::MidHook hooks[smt::planet_icon_resources_runs];
    check(smt::planet_icon_resources_specs(image, *L, specs) == smt::planet_icon_resources_runs, "four runs");
    check(smt::prepare_mid_hooks(specs, smt::planet_icon_resources_runs, hooks), "prepare the runs");
    check(smt::apply_mid_hooks(hooks, smt::planet_icon_resources_runs), "write the runs");

    // Serving every pass.
    smt::reset_planet_icon_resources_for_tests(0, 0);
    same(engine, run_passes(seed, shown, passes), "serving");
    smt::PlanetIconResourcesTotals t = smt::planet_icon_resources_totals();
    check(t.passes_declined >= 1 && t.passes + t.passes_declined == passes, "every pass forks or is declined, the first for want of asked planets");
    check(t.served > engine_calls * 3 / 4, "most calls took their tables from the workers' pass");
    check(t.no_entry > 0, "a new planet, the country count and the viewer each send calls to the engine");
    check(t.mismatches == 0 && smt::planet_icon_resources_active(), "nothing differed");
    std::printf("serving: %llu passes, %llu planet tables computed, %llu served, %llu without a usable result, %llu declined\n",
                static_cast<unsigned long long>(t.passes), static_cast<unsigned long long>(t.planets),
                static_cast<unsigned long long>(t.served), static_cast<unsigned long long>(t.no_entry),
                static_cast<unsigned long long>(t.passes_declined));

    // Every pass engine-checked: nothing served, every engine table compared.
    smt::reset_planet_icon_resources_for_tests(1u << 30, 0);
    same(engine, run_passes(seed, shown, passes), "engine-checked");
    t = smt::planet_icon_resources_totals();
    check(t.served == 0 && t.engine_checked > engine_calls * 3 / 4, "an engine-checked pass serves nothing and compares every table");
    check(t.mismatches == 0 && smt::planet_icon_resources_active(), "the workers' tables equal the engine's");

    // One shown planet: below the fork's minimum, the pass is the engine's.
    smt::reset_planet_icon_resources_for_tests(0, 0);
    same(engine_one, run_passes(seed + 1, 1, 30), "one planet");
    t = smt::planet_icon_resources_totals();
    check(t.passes == 0 && t.passes_declined == 30 && t.served == 0, "a pass below the fork's minimum is handed back");

    // Sabotage, checked on the first passes as in the game: the check sees it, the feature ends, the game is the engine's.
    sabotage = true;
    lines.clear();
    smt::reset_planet_icon_resources_for_tests(smt::planet_check_first, smt::planet_check_every);
    same(engine_sabotaged, run_passes(seed, shown, passes), "sabotaged");
    t = smt::planet_icon_resources_totals();
    check(t.mismatches > 0 && !smt::planet_icon_resources_active(), "a write no rule expects is seen by the check and ends the feature");
    bool logged = false;
    for (const std::string& line : lines) logged |= line.find("offload planet_icon_resources: failed") != std::string::npos;
    check(logged, "the end is logged");
    const std::uint64_t served_before = t.served;
    same(engine_sabotaged, run_passes(seed, shown, passes), "after the feature ended");
    check(smt::planet_icon_resources_totals().served == served_before, "an ended feature serves nothing");
    sabotage = false;

    // 3. The runs restored: the engine's bytes again.
    check(smt::apply_mid_hooks(hooks, smt::planet_icon_resources_runs, true), "restore the runs");
    for (const smt::MidSite* run : {&L->fork, &L->end, &L->serve, &L->check})
        check(std::memcmp(image + run->site, run->original, run->length) == 0, "a run holds its original bytes again");
    same(engine, run_passes(seed, shown, passes), "restored");
    std::printf("PASS planet_icon_resources: %d planets, %d passes, %llu engine calls; game was not launched\n", shown, passes,
                static_cast<unsigned long long>(engine_calls));
    return 0;
}
