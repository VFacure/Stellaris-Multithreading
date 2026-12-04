// Feature resource_table_memo: the engine's two category modifier steps, extracted from the executable with every
// routine they reach (tools/resource_table_memo.py --fixture), run on test categories, rules, modifier lists and resource
// vectors laid out as the manifest says. Plain first, then behind the production hooks through MinHook, called from a
// stand-in of the reviewed call site. Every vector must equal the plain run's. Repeats in categories without triggered
// rules must be answered from memory. A category with a triggered upkeep rule (as a mod adds one), or under a parent
// with one, is answered from memory only for lists that hold none of its rules' modifier ids: a list that holds one runs
// the engine, so every call that runs a trigger runs it behind the hooks too. A category whose rules cannot be read is
// refused and runs the engine. Each decision is logged once. Calls from another site must run the
// engine.
// Usage: resource_table_memo_test.exe <build-id> <resource_table_memo.bin> [--benchmark]
// --benchmark also times the engine's step plain, the step with the modifier_scan lookup in place of the engine's, a
// memory hit and a miss, on 40-resource vectors and modifier lists of 50 to 800 entries.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <x86intrin.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "modifier_scan.hpp"
#include "relocated_routine.hpp"
#include "resource_table_memo.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
constexpr std::size_t routine_count = 18;
// Fixture order (tools/resource_table_memo.py ROUTINES).
enum : std::size_t { upkeep_pass, second_pass, upkeep_step, second_step, modifier_lookup = 14 };

static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTRTM01", 8) && std::fread(&routines, 4, 1, input) == 1 &&
          routines == routine_count, "fixture header");
    std::vector<Extracted> found(routines);
    for (auto& r : found) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&r.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 &&
              size && size < 0x10000 && count < 0x1000, "routine header");
        r.code.resize(size);
        check(std::fread(r.code.data(), 1, size, input) == size, "routine bytes");
        r.externals.resize(count);
        for (auto& e : r.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return found;
}

template <class T> static void put(unsigned char* at, T value) { std::memcpy(at, &value, sizeof value); }
template <class T> static T get(const unsigned char* at) { T v; std::memcpy(&v, at, sizeof v); return v; }

static const smt::ResourceTableMemoLayout* L = nullptr;
static int resources = 7;     // 40 with --benchmark (the 61-mod playset defines about 40)
static int modifiers = 48;    // ids 0..39 plain, 40..47 rule ids; 4096 with --benchmark
constexpr std::int32_t none = 0x25f;
constexpr std::size_t category_size = 0x200, valid_flag = 0x1f8, rule_size = 0x138;

// Everything the steps read, kept alive.
static std::vector<std::unique_ptr<unsigned char[]>> blocks;
static unsigned char* block(std::size_t size) {
    blocks.emplace_back(new unsigned char[size + 16]());
    return blocks.back().get();
}

// A category is valid when its flag byte is set (the sentinel parent is not); the slot reads it.
static bool category_valid(const unsigned char* category) { return category[valid_flag] != 0; }
static void* category_vtable[4] = {nullptr, reinterpret_cast<void*>(&category_valid), nullptr, nullptr};

// A rule's trigger reads the scope: a test world value mixed with the rule's own salt.
static std::atomic<long> trigger_runs{0};
static bool trigger_evaluate(const unsigned char* trigger, const unsigned char* scope) {
    trigger_runs.fetch_add(1);
    return ((get<std::uint64_t>(scope) ^ get<std::uint64_t>(trigger + 8)) & 1) != 0;
}
static void* trigger_vtable[4] = {nullptr, reinterpret_cast<void*>(&trigger_evaluate), nullptr, nullptr};

static std::mt19937_64 rng(0x5eed1234);
static std::int32_t random_id(int none_share) {
    return static_cast<int>(rng() % 100) < none_share ? none : static_cast<std::int32_t>(rng() % modifiers);
}

// The rules of one kind: each has a modifier id (40..47), a per-resource id pair and a trigger.
static void add_rules(unsigned char* c, std::size_t kind, int count, std::set<std::int32_t>& rule_ids) {
    unsigned char* rules = block(rule_size * count);
    for (int i = 0; i < count; ++i) {
        unsigned char* rule = rules + i * rule_size;
        const std::int32_t id = 40 + static_cast<std::int32_t>(rng() % 8);
        put<std::int32_t>(rule + L->rule_id, id);
        rule_ids.insert(id);
        unsigned char* pairs = block(resources * 8);
        for (int r = 0; r < resources; ++r) {
            const std::int32_t a = rng() % 2 ? 40 + static_cast<std::int32_t>(rng() % 8) : none;
            const std::int32_t b = rng() % 2 ? 40 + static_cast<std::int32_t>(rng() % 8) : none;
            put(pairs + r * 8, a);
            put(pairs + r * 8 + 4, b);
            if (a != none) rule_ids.insert(a);
            if (b != none) rule_ids.insert(b);
        }
        put(rule + L->rule_ids, pairs);
        put(rule + L->rule_trigger, reinterpret_cast<void*>(trigger_vtable));
        put<std::uint64_t>(rule + L->rule_trigger + 8, rng());
    }
    unsigned char* list = c + L->rule_lists + kind * L->rule_list_stride;
    put(list, rules);
    put<std::int32_t>(list + 8, count);
    put<std::int32_t>(list + L->rule_list_count, count);
}

// A category named `name` (the engine's std::string, short form), under `parent`; with triggered rules of both kinds the
// steps consult when `triggered` (as a mod's triggered_upkeep_modifier).
static unsigned char* make_category(unsigned char* parent, std::int32_t index, const char* name, bool triggered,
                                    std::set<std::int32_t>& rule_ids) {
    unsigned char* c = block(category_size);
    put(c, reinterpret_cast<void*>(category_vtable));
    put<std::int32_t>(c + 8, index);
    c[valid_flag] = 1;
    const std::size_t length = std::strlen(name);
    check(length < 16, "test category names fit the short string");
    std::memcpy(c + L->category_name, name, length);
    put<std::uint64_t>(c + L->category_name + 0x10, length);
    put<std::uint64_t>(c + L->category_name + 0x18, 15);
    put(c + L->category_parent, parent);
    unsigned char* per_resource = block(resources * 32);
    for (int r = 0; r < resources; ++r) {
        put<std::int32_t>(per_resource + r * 32 + 0x10, random_id(40));
        put<std::int32_t>(per_resource + r * 32 + 0x14, random_id(40));
    }
    put(c + 0xd8, per_resource);
    put<std::int32_t>(c + 0xfc, random_id(50));
    put<std::uint32_t>(c + 0x168, 0xc0u | 0x30u | 0x3000u | 0xc00u);
    if (triggered) {
        add_rules(c, L->upkeep_kind, 1 + static_cast<int>(rng() % 3), rule_ids);
        add_rules(c, L->second_kind, 1 + static_cast<int>(rng() % 3), rule_ids);
    }
    return c;
}

// A modifier list: ids at +0x10 (count +0x1c), values in 16-byte slots at +0x38.
struct List { unsigned char* object; std::vector<std::int32_t> ids; std::vector<std::int64_t> values; };
static List make_list(const std::vector<std::int32_t>& ids, const std::vector<std::int64_t>& values) {
    List l{block(0x60), ids, values};
    unsigned char* id_array = block(ids.size() * 4 + 4);
    unsigned char* value_array = block(ids.size() * 16 + 16);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        put(id_array + i * 4, ids[i]);
        put(value_array + i * 16, values[i]);
        put<std::uint64_t>(value_array + i * 16 + 8, rng());  // never read by the steps
    }
    put(l.object + L->list_ids, id_array);
    put<std::int32_t>(l.object + L->list_count, static_cast<std::int32_t>(ids.size()));
    put(l.object + L->list_values, value_array);
    return l;
}
static List random_list(int length, int id_range) {
    std::vector<std::int32_t> ids;
    std::vector<std::int64_t> values;
    std::set<std::int32_t> used;
    while (static_cast<int>(ids.size()) < length) {
        const std::int32_t id = static_cast<std::int32_t>(rng() % id_range);
        if (!used.insert(id).second) continue;
        ids.push_back(id);
        values.push_back(static_cast<std::int64_t>(rng() % 250000) - 50000);
    }
    return make_list(ids, values);
}

// A resource vector as the passes hand it: a pointer to a descriptor {data, capacity, count}.
struct Vector { unsigned char* handle; unsigned char* descriptor; std::int64_t* data; };
static Vector make_vector() {
    Vector v{block(8), block(16), reinterpret_cast<std::int64_t*>(block(resources * 8))};
    put(v.descriptor, v.data);
    put<std::int32_t>(v.descriptor + 8, resources);
    put<std::int32_t>(v.descriptor + L->vector_count, resources);
    put(v.handle, v.descriptor);
    return v;
}

// The reviewed call site, stood in: a routine that calls the step through a pointer, so its return address is known.
struct CallSite { unsigned char* code; const void* return_address; };
static CallSite make_call_site(void* target) {
    unsigned char* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(code, "allocate call site");
    const unsigned char bytes[] = {
        0x48, 0x83, 0xec, 0x48,                                      // sub rsp, 0x48
        0x48, 0x8b, 0x44, 0x24, 0x70, 0x48, 0x89, 0x44, 0x24, 0x20,  // the four stack arguments
        0x48, 0x8b, 0x44, 0x24, 0x78, 0x48, 0x89, 0x44, 0x24, 0x28,
        0x48, 0x8b, 0x84, 0x24, 0x80, 0, 0, 0, 0x48, 0x89, 0x44, 0x24, 0x30,
        0x48, 0x8b, 0x84, 0x24, 0x88, 0, 0, 0, 0x48, 0x89, 0x44, 0x24, 0x38,
        0xff, 0x15, 0x05, 0, 0, 0,                                   // call [rip+5]
        0x48, 0x83, 0xc4, 0x48,                                      // add rsp, 0x48
        0xc3};                                                       // ret
    std::memcpy(code, bytes, sizeof bytes);
    std::memcpy(code + sizeof bytes, &target, 8);
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
    return {code, code + sizeof bytes - 5};
}

using Step = smt::ModifierStep;

// The world the globals hold.
static unsigned char* db = nullptr;
static unsigned char* definitions = nullptr;
static unsigned char* all_categories = nullptr;
constexpr std::int64_t clamp = -30000;

// The modifier_scan lookup in place of the engine's general lookup (the same answer, four ids a step), for the timing.
static std::int64_t* scan_lookup(const unsigned char* container, std::int64_t* out, std::int32_t id) {
    const std::int32_t count = get<std::int32_t>(container + L->list_count);
    std::int64_t result = 0;
    if (count > 0) {
        const std::int32_t slot = smt::first_modifier_slot(get<const std::int32_t*>(container + L->list_ids), count, id);
        if (slot >= 0) {
            std::int64_t v = get<std::int64_t>(get<const unsigned char*>(container + L->list_values) + slot * 16);
            if (get<std::uint32_t>(definitions + id * 0xb0 + 0xa8) & 0x20) v = v < 0 ? 0 : std::min<std::int64_t>(v, 100000);
            result = v;
        }
    }
    *out = result;
    return out;
}

// Loads every routine but the passes, callees first; each call to another of them goes to its loaded copy (the general
// lookup to `lookup` when given), any other call (the script profiler, strings, memory) to a trap that fails the test.
// Sets each copy's globals. The entries by fixture index.
struct Loaded {
    std::vector<std::unique_ptr<relocated::Routine>> space;
    std::vector<unsigned char*> entry;
    std::vector<unsigned char*> flag_slots, clamp_slots, db_slots;
};
static Loaded load_all(const std::vector<Extracted>& fixture, const void* lookup) {
    Loaded out;
    out.space.resize(routine_count);
    out.entry.assign(routine_count, nullptr);
    std::map<std::uint64_t, std::size_t> index_of;
    for (std::size_t i = 2; i < routine_count; ++i) index_of[fixture[i].rva] = i;
    for (bool progress = true; progress;) {
        progress = false;
        for (std::size_t i = 2; i < routine_count; ++i) {
            if (out.entry[i]) continue;
            bool ready = true;
            for (const auto& e : fixture[i].externals)
                if (e.kind == 0 || e.kind == 1) {
                    auto found = index_of.find(e.target);
                    if (found != index_of.end() && found->second != i && !out.entry[found->second] &&
                        !(lookup && found->second == modifier_lookup))
                        ready = false;
                }
            if (!ready) continue;
            out.space[i] = std::make_unique<relocated::Routine>();
            for (const auto& e : fixture[i].externals)
                if (e.kind == 0 || e.kind == 1) {
                    auto found = index_of.find(e.target);
                    if (found == index_of.end() || found->second == i) continue;
                    out.space[i]->bind(e.target, lookup && found->second == modifier_lookup ? lookup : out.entry[found->second]);
                }
            out.entry[i] = out.space[i]->load(fixture[i].code.data(), fixture[i].code.size(), fixture[i].rva, fixture[i].externals);
            progress = true;
        }
    }
    for (std::size_t i = 2; i < routine_count; ++i) check(out.entry[i] != nullptr, "every routine loads");
    for (std::size_t i = 2; i < routine_count; ++i)
        for (const auto& e : fixture[i].externals) {
            if (e.kind != 2) continue;
            unsigned char* slot = out.space[i]->data(e.target);
            if (e.target == L->resource_db) { put(slot, db); out.db_slots.push_back(slot); }
            else if (e.target == L->modifier_definitions) put(slot, definitions);
            else if (e.target == L->clamp) { put(slot, clamp); out.clamp_slots.push_back(slot); }
            else if (e.target == L->all_categories) put(slot, all_categories);
            else if (e.target == L->profiler_flag) { slot[0] = 0; out.flag_slots.push_back(slot); }
        }
    check(!out.flag_slots.empty() && !out.clamp_slots.empty() && !out.db_slots.empty(), "the steps read the reviewed globals");
    return out;
}

static std::vector<std::string> log_lines;
static void capture_line(const char* line) { log_lines.emplace_back(line); }

int main(int argc, char** argv) {
    check(argc == 3 || (argc == 4 && !std::strcmp(argv[3], "--benchmark")),
          "usage: resource_table_memo_test.exe <build-id> <resource_table_memo.bin> [--benchmark]");
    const bool benchmark = argc == 4;
    if (benchmark) { resources = 40; modifiers = 4096; }
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && build->resource_table_memo.upkeep_step.size, "the build offers resource_table_memo");
    L = &build->resource_table_memo;
    check(L->category_name && L->upkeep_kind != L->second_kind, "the layout names the category and both rule kinds");
    const auto fixture = read_fixture(argv[2]);
    check(fixture[upkeep_step].rva == L->upkeep_step.rva && fixture[second_step].rva == L->second_step.rva,
          "the fixture is the build's");

    // The world: resources 0..n-1, modifier definitions (every fifth capped to [0, 1]), a clamp, an all-categories
    // object and a clear script profiler flag.
    db = block(0x100);
    unsigned char* resource_list = block(resources * 8);
    for (int r = 0; r < resources; ++r) {
        unsigned char* resource = block(0x40);
        put<std::int32_t>(resource + L->resource_index, r);
        put(resource_list + r * 8, resource);
    }
    put(db + L->resource_db_list, resource_list);
    const int definition_count = std::max<int>(modifiers, none + 1);
    definitions = block(0xb0 * definition_count);
    for (int id = 0; id < definition_count; ++id) put<std::uint32_t>(definitions + id * 0xb0 + 0xa8, id % 5 == 0 ? 0x20u : 0u);
    std::set<std::int32_t> unused;
    all_categories = make_category(nullptr, 999, "all", false, unused);
    Loaded engine = load_all(fixture, nullptr);

    // Categories: a plain chain (ships under country) and a lone one, which are answered from memory; a modded category
    // with triggered upkeep and second-table rules, and a plain category under it, which are refused.
    unsigned char* sentinel = block(category_size);
    put(sentinel, reinterpret_cast<void*>(category_vtable));
    std::set<std::int32_t> rule_ids;
    unsigned char* country = make_category(sentinel, 1, "country", false, rule_ids);
    unsigned char* ships = make_category(country, 2, "ships", false, rule_ids);
    unsigned char* lone = make_category(sentinel, 3, "lone", false, rule_ids);
    unsigned char* modded = make_category(sentinel, 4, "mod_ships", true, rule_ids);
    unsigned char* under_modded = make_category(modded, 5, "mod_child", false, rule_ids);
    check(!rule_ids.empty(), "the modded category has triggered rules");
    // A category whose rules' id pairs cannot be read (no array): refused. Its flags keep the engine's steps away from its
    // rules, as they do from a category that turns them off.
    std::set<std::int32_t> broken_ids;
    unsigned char* broken = make_category(sentinel, 6, "mod_broken", true, broken_ids);
    put<std::uint32_t>(broken + 0x168, 0u);
    for (const std::size_t kind : {L->upkeep_kind, L->second_kind}) {
        const unsigned char* list = broken + L->rule_lists + kind * L->rule_list_stride;
        unsigned char* rules = get<unsigned char*>(list);
        for (std::int32_t r = 0; r < get<std::int32_t>(list + L->rule_list_count); ++r)
            put<void*>(rules + r * rule_size + L->rule_ids, nullptr);
    }
    unsigned char* categories[] = {country, ships, lone, modded, under_modded, broken};
    auto ruled_category = [&](const unsigned char* c) { return c == modded || c == under_modded; };

    // Inputs: lists draw ids 0..39; every sixth shape adds a rule's modifier id.
    struct Case { int step; unsigned char* category; List list; std::int64_t multiplier; std::vector<std::int64_t> vector;
                  std::uint64_t world; bool rule_modifier; };
    std::vector<Case> cases;
    std::vector<List> shapes;
    for (int s = 0; s < 24 && !benchmark; ++s) {
        List shape = random_list(static_cast<int>(rng() % 30), 40);
        if (s % 6 == 5) {
            shape.ids.push_back(*std::next(rule_ids.begin(), static_cast<long>(rng() % rule_ids.size())));
            shape.values.push_back(70000);
            shape = make_list(shape.ids, shape.values);
        }
        shapes.push_back(shape);
    }
    for (int k = 0; k < 500 && !benchmark; ++k) {
        Case c{};
        c.step = static_cast<int>(rng() % 2);
        c.category = categories[rng() % 6];
        const List& shape = shapes[rng() % shapes.size()];
        c.list = rng() % 2 ? shape : make_list(shape.ids, shape.values);  // equal content at another address
        c.multiplier = rng() % 3 ? 100000 : 50000 + static_cast<std::int64_t>(rng() % 150000);
        c.vector.resize(resources);
        for (auto& v : c.vector) v = rng() % 3 ? static_cast<std::int64_t>(rng() % 5000000) : 0;
        c.world = rng();
        c.rule_modifier = std::any_of(shape.ids.begin(), shape.ids.end(), [&](std::int32_t id) { return rule_ids.count(id) != 0; });
        cases.push_back(c);
    }
    // Repeats: the same inputs again, under another scope.
    const std::size_t originals = cases.size();
    for (std::size_t k = 0; k < originals; ++k) { Case c = cases[k]; c.world = rng(); cases.push_back(c); }

    Step steps[2] = {reinterpret_cast<Step>(engine.entry[upkeep_step]), reinterpret_cast<Step>(engine.entry[second_step])};
    CallSite sites[2] = {make_call_site(engine.entry[upkeep_step]), make_call_site(engine.entry[second_step])};
    auto run = [&](const Case& c, bool through_site, std::int64_t* out) {
        Vector v = make_vector(), scratch = make_vector();
        std::memcpy(v.data, c.vector.data(), resources * 8);
        unsigned char* scope = block(16);
        put(scope, c.world);
        if (through_site)
            reinterpret_cast<Step>(sites[c.step].code)(nullptr, c.category, scope, c.list.object, c.multiplier, v.handle, scratch.handle, nullptr);
        else
            steps[c.step](nullptr, c.category, scope, c.list.object, c.multiplier, v.handle, scratch.handle, nullptr);
        std::memcpy(out, v.data, resources * 8);
    };

    // Plain: the engine alone. Triggers run only for a modded category's list that holds a rule's modifier.
    std::vector<std::vector<std::int64_t>> plain(cases.size(), std::vector<std::int64_t>(resources));
    std::vector<long> plain_triggers(cases.size(), 0);
    long changed = 0, triggered_inputs = 0;
    for (std::size_t k = 0; k < cases.size(); ++k) {
        const long before = trigger_runs.load();
        run(cases[k], true, plain[k].data());
        plain_triggers[k] = trigger_runs.load() - before;
        if (!ruled_category(cases[k].category) || !cases[k].rule_modifier)
            check(trigger_runs.load() == before, "no trigger runs without a triggered rule's modifier");
        else
            triggered_inputs += trigger_runs.load() != before;
        if (k < originals) changed += plain[k] != cases[k].vector;
    }
    if (!benchmark) {
        check(changed > static_cast<long>(originals) / 2, "the steps change most vectors (the test reaches the modifier code)");
        check(triggered_inputs > 0, "the modded category's triggers run for lists with their modifier");
    }

    // The timing, before the hooks: the engine's step, plain and with the modifier_scan lookup.
    struct Timing { int length; double plain, scan, hit, miss; };
    std::vector<Timing> timings;
    std::vector<List> bench_lists;
    const int lengths[] = {50, 150, 300, 600, 800};
    Loaded scanned;
    Step scan_step = nullptr;
    if (benchmark) {
        scanned = load_all(fixture, reinterpret_cast<const void*>(&scan_lookup));
        scan_step = reinterpret_cast<Step>(scanned.entry[upkeep_step]);
        // Realistic categories: the step reads each resource's generated ids, most of them present in a long list.
        for (int length : lengths) {
            bench_lists.push_back(random_list(length, modifiers));
            Timing t{length, 0, 0, 0, 0};
            Vector v = make_vector(), scratch = make_vector();
            unsigned char* scope = block(16);
            constexpr int rounds = 400;
            for (int pass = 0; pass < 2; ++pass) {
                const Step s = pass ? scan_step : steps[0];
                std::uint64_t best = ~0ull;
                for (int k = 0; k < rounds; ++k) {
                    for (int r = 0; r < resources; ++r) v.data[r] = 1000000 + r;
                    const std::uint64_t t0 = __rdtsc();
                    s(nullptr, ships, scope, bench_lists.back().object, 100000, v.handle, scratch.handle, nullptr);
                    best = std::min(best, __rdtsc() - t0);
                }
                (pass ? t.scan : t.plain) = static_cast<double>(best);
            }
            timings.push_back(t);
        }
    }

    // Hooked: the production entries in front of the engine's steps.
    check(MH_Initialize() == MH_OK, "MinHook initialize");
    check(MH_CreateHook(engine.entry[upkeep_step], reinterpret_cast<void*>(&smt::upkeep_step_entry),
                        reinterpret_cast<void**>(&smt::original_upkeep_step)) == MH_OK &&
          MH_CreateHook(engine.entry[second_step], reinterpret_cast<void*>(&smt::second_step_entry),
                        reinterpret_cast<void**>(&smt::original_second_step)) == MH_OK, "create hooks");
    smt::ResourceMemoPlaces places;
    // The memo reads the profiler flag the engine reads; here a copy, so the test can raise it without running the
    // engine's profiler code (which needs the game).
    static volatile unsigned char memo_flag = 0;
    places.profiler_flag = &memo_flag;
    places.clamp = reinterpret_cast<const volatile std::int64_t*>(engine.clamp_slots[0]);
    places.resource_db = reinterpret_cast<void* const volatile*>(engine.db_slots[0]);
    places.upkeep_return = sites[0].return_address;
    places.second_return = sites[1].return_address;
    smt::ResourceMemoWorld world{};
    world.sink = &capture_line;
    smt::configure_resource_table_memo(*L, places, world);
    check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "enable hooks");

    std::vector<std::int64_t> out(resources);
    std::uint64_t ruled_hits = 0;
    for (std::size_t k = 0; k < cases.size(); ++k) {
        const long before = trigger_runs.load();
        const std::uint64_t hits_before = smt::resource_table_memo_totals().hits;
        run(cases[k], true, out.data());
        check(out == plain[k], "a hooked step equals the engine's");
        // A call whose step runs a trigger is never answered from memory: behind the hooks it runs the same triggers.
        if (plain_triggers[k]) check(trigger_runs.load() - before == plain_triggers[k], "a call that runs a trigger runs the engine");
        if (ruled_category(cases[k].category)) ruled_hits += smt::resource_table_memo_totals().hits - hits_before;
    }
    auto totals = smt::resource_table_memo_totals();
    if (!benchmark) {
        std::size_t to_refuse = 0, may_run = 0;
        for (const Case& c : cases) {
            to_refuse += c.category == broken;
            may_run += ruled_category(c.category) && c.rule_modifier;
        }
        check(totals.calls == cases.size() && totals.passed == 0, "every call from the reviewed site is the memo's");
        check(totals.refused == to_refuse, "every call in a category whose rules cannot be read runs the engine");
        check(totals.live > 0 && totals.live <= may_run, "a call whose list holds a rule's modifier runs the engine");
        check(ruled_hits > 0, "repeats in a category with triggered rules are answered from memory");
        check(totals.hits > (cases.size() - to_refuse - may_run) / 3, "repeats are answered from memory");
        // One decision line per (category, step), the refused ones naming the reason.
        auto logged = [&](const char* table, const char* name, const char* what) {
            int n = 0;
            for (const auto& line : log_lines)
                n += line.find(table) != std::string::npos && line.find(std::string("category ") + name + ":") != std::string::npos &&
                     line.find(what) != std::string::npos;
            return n;
        };
        for (const char* table : {"upkeep table", "second table"}) {
            check(logged(table, "ships", "answered from memory") == 1 && logged(table, "lone", "answered from memory") == 1,
                  "plain categories are logged once as answered from memory");
            check(logged(table, "mod_ships", "answered from memory when the ship's list holds none") == 1 &&
                  logged(table, "mod_child", "answered from memory when the ship's list holds none") == 1,
                  "the modded category and the one under it are logged once, with their rules' modifier ids");
            check(logged(table, "mod_broken", "refused, ") == 1, "a category whose rules cannot be read is logged once as refused");
        }
        std::printf("resource_table_memo_test: %zu calls, %llu answered from memory (%llu in categories with triggered rules), "
                    "%llu misses, %llu with a rule's modifier in the list, %llu refused (rules unreadable)\n",
                    cases.size(), static_cast<unsigned long long>(totals.hits), static_cast<unsigned long long>(ruled_hits),
                    static_cast<unsigned long long>(totals.misses), static_cast<unsigned long long>(totals.live),
                    static_cast<unsigned long long>(totals.refused));
        for (const auto& line : log_lines) std::printf("  log: %s\n", line.c_str());

        // Mutations: one value, one id or one vector element changed must miss and still equal the engine.
        for (int k = 0; k < 200; ++k) {
            Case c = cases[rng() % originals];
            List changed_list = make_list(c.list.ids, c.list.values);
            if (!c.list.ids.empty() && rng() % 2) {
                const std::size_t at = rng() % c.list.ids.size();
                if (rng() % 2) changed_list.values[at] += 1 + static_cast<std::int64_t>(rng() % 1000);
                else changed_list.ids[at] = static_cast<std::int32_t>(rng() % 40);
                changed_list = make_list(changed_list.ids, changed_list.values);
            } else {
                c.vector[rng() % resources] += 1;
            }
            c.list = changed_list;
            std::vector<std::int64_t> plain_out(resources);
            run(c, false, plain_out.data());  // another call site: the memo passes it to the engine
            run(c, true, out.data());
            check(out == plain_out, "a changed input equals the engine's");
        }
        // Calls from anywhere else run the engine, and the profiler flag turns the memo off.
        const auto before = smt::resource_table_memo_totals();
        run(cases[0], false, out.data());
        check(out == plain[0], "another call site equals the engine's");
        memo_flag = 1;
        run(cases[1], true, out.data());
        memo_flag = 0;
        check(out == plain[1], "with the profiler on, the engine's");
        check(smt::resource_table_memo_totals().passed >= before.passed + 2, "another call site and the profiler run the engine");
        // A category whose inputs never repeat: after 4,096 calls on this thread it is no longer remembered (logged once),
        // and every answer still equals the engine's.
        const auto before_cold = smt::resource_table_memo_totals();
        Case c = cases[0];
        c.step = 0;
        c.category = lone;
        std::vector<std::int64_t> plain_out(resources);
        for (int k = 0; k < 5000; ++k) {
            c.multiplier = 1000000 + k;
            run(c, true, out.data());
            if (k % 97 == 0) {
                run(c, false, plain_out.data());
                check(out == plain_out, "a never-repeating category equals the engine's");
            }
        }
        const auto after_cold = smt::resource_table_memo_totals();
        check(after_cold.cold > before_cold.cold, "a category under the hit rate stops being remembered");
        int cold_lines = 0;
        for (const auto& line : log_lines) cold_lines += line.find("category lone: ") != std::string::npos && line.find("under 40%") != std::string::npos;
        check(cold_lines == 1, "the cold category is logged once");
        std::printf("resource_table_memo_test: a never-repeating category went cold after %llu memory calls; %llu calls ran the engine\n",
                    static_cast<unsigned long long>(after_cold.misses - before_cold.misses),
                    static_cast<unsigned long long>(after_cold.cold - before_cold.cold));
    } else {
        // The memory's cost: a hit (the same input again) and a miss (a new multiplier each time) through the call site.
        CallSite& site = sites[0];
        for (std::size_t i = 0; i < timings.size(); ++i) {
            Vector v = make_vector(), scratch = make_vector();
            unsigned char* scope = block(16);
            std::uint64_t best_hit = ~0ull, best_miss = ~0ull;
            for (int k = 0; k < 400; ++k) {
                for (int r = 0; r < resources; ++r) v.data[r] = 1000000 + r;
                std::uint64_t t0 = __rdtsc();
                reinterpret_cast<Step>(site.code)(nullptr, ships, scope, bench_lists[i].object, 100000, v.handle, scratch.handle, nullptr);
                if (k) best_hit = std::min(best_hit, __rdtsc() - t0);
                for (int r = 0; r < resources; ++r) v.data[r] = 1000000 + r;
                t0 = __rdtsc();
                reinterpret_cast<Step>(site.code)(nullptr, ships, scope, bench_lists[i].object, 100001 + k, v.handle, scratch.handle, nullptr);
                best_miss = std::min(best_miss, __rdtsc() - t0);
            }
            timings[i].hit = static_cast<double>(best_hit);
            timings[i].miss = static_cast<double>(best_miss);
        }
        std::printf("resource_table_memo_test: %s, upkeep step on %d resources, best of 400 (reference cycles):\n", argv[1], resources);
        std::printf("  list   engine   +modifier_scan   memo hit   memo miss\n");
        for (const Timing& t : timings)
            std::printf("  %4d %8.0f %16.0f %10.0f %11.0f\n", t.length, t.plain, t.scan, t.hit, t.miss);
    }
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "remove hooks");
    if (!benchmark)
        std::printf("resource_table_memo_test: %s, plain and hooked equal on %zu inputs and 200 mutations\n", argv[1], cases.size());
    return 0;
}
