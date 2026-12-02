// Feature resource_table_memo: the engine's two category modifier steps, extracted from the executable with every
// routine they reach (tools/resource_table_memo.py --fixture), run on test categories, rules, modifier lists and resource
// vectors laid out as the manifest says. Plain first, then behind the production hooks through MinHook, called from a
// stand-in of the reviewed call site: every vector must equal the plain run's, repeats must be answered from memory,
// inputs with a rule's modifier must run the engine (its trigger reads the scope), and calls from another site must
// run the engine.
// Usage: resource_table_memo_test.exe <build-id> <resource_table_memo.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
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
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
constexpr std::size_t routine_count = 18;
// Fixture order (tools/resource_table_memo.py ROUTINES).
enum : std::size_t { upkeep_pass, second_pass, upkeep_step, second_step };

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
constexpr int resources = 7, modifiers = 48;
constexpr std::int32_t none = 0x25f;
constexpr std::size_t category_size = 0x200, valid_flag = 0x1f8, rule_size = 0x138;

// Everything the steps read, kept alive.
static std::vector<std::unique_ptr<unsigned char[]>> blocks;
static unsigned char* block(std::size_t size) {
    blocks.emplace_back(new unsigned char[size]());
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

static unsigned char* make_category(unsigned char* parent, std::int32_t index, std::set<std::int32_t>& rule_ids) {
    unsigned char* c = block(category_size);
    put(c, reinterpret_cast<void*>(category_vtable));
    put<std::int32_t>(c + 8, index);
    c[valid_flag] = 1;
    put(c + L->category_parent, parent);
    unsigned char* per_resource = block(resources * 32);
    for (int r = 0; r < resources; ++r) {
        put<std::int32_t>(per_resource + r * 32 + 0x10, random_id(40));
        put<std::int32_t>(per_resource + r * 32 + 0x14, random_id(40));
    }
    put(c + 0xd8, per_resource);
    put<std::int32_t>(c + 0xfc, random_id(50));
    put<std::uint32_t>(c + 0x168, 0xc0u | 0x30u | 0x3000u | 0xc00u);
    // Rules of the two kinds the steps consult (upkeep 2, second 1); each has a modifier id, a per-resource pair and a
    // trigger. Their ids come from a range the plain modifier lists mostly avoid, so most inputs run no script.
    for (std::size_t kind : {L->upkeep_kind, L->second_kind}) {
        const int count = 1 + static_cast<int>(rng() % 3);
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
        0x48, 0x83, 0xec, 0x48,                                // sub rsp, 0x48
        0x48, 0x8b, 0x44, 0x24, 0x70, 0x48, 0x89, 0x44, 0x24, 0x20,  // the four stack arguments
        0x48, 0x8b, 0x44, 0x24, 0x78, 0x48, 0x89, 0x44, 0x24, 0x28,
        0x48, 0x8b, 0x84, 0x24, 0x80, 0, 0, 0, 0x48, 0x89, 0x44, 0x24, 0x30,
        0x48, 0x8b, 0x84, 0x24, 0x88, 0, 0, 0, 0x48, 0x89, 0x44, 0x24, 0x38,
        0xff, 0x15, 0x05, 0, 0, 0,                             // call [rip+5]
        0x48, 0x83, 0xc4, 0x48,                                // add rsp, 0x48
        0xc3};                                                 // ret
    std::memcpy(code, bytes, sizeof bytes);
    std::memcpy(code + sizeof bytes, &target, 8);
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
    return {code, code + sizeof bytes - 5};
}

using Step = smt::ModifierStep;

int main(int argc, char** argv) {
    check(argc == 3, "usage: resource_table_memo_test.exe <build-id> <resource_table_memo.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && build->resource_table_memo.upkeep_step.size, "the build offers resource_table_memo");
    L = &build->resource_table_memo;
    const auto fixture = read_fixture(argv[2]);
    check(fixture[upkeep_step].rva == L->upkeep_step.rva && fixture[second_step].rva == L->second_step.rva,
          "the fixture is the build's");

    // Load every routine but the passes, callees first; each call to another of them goes to its loaded copy, and any
    // other call (the script profiler, strings, memory) to a trap that fails the test.
    std::map<std::uint64_t, std::size_t> index_of;
    for (std::size_t i = 2; i < routine_count; ++i) index_of[fixture[i].rva] = i;
    std::vector<std::unique_ptr<relocated::Routine>> space(routine_count);
    std::vector<unsigned char*> entry(routine_count, nullptr);
    for (bool progress = true; progress;) {
        progress = false;
        for (std::size_t i = 2; i < routine_count; ++i) {
            if (entry[i]) continue;
            bool ready = true;
            for (const auto& e : fixture[i].externals)
                if (e.kind == 0 || e.kind == 1) {
                    auto found = index_of.find(e.target);
                    if (found != index_of.end() && found->second != i && !entry[found->second]) ready = false;
                }
            if (!ready) continue;
            space[i] = std::make_unique<relocated::Routine>();
            for (const auto& e : fixture[i].externals)
                if (e.kind == 0 || e.kind == 1) {
                    auto found = index_of.find(e.target);
                    if (found != index_of.end() && found->second != i) space[i]->bind(e.target, entry[found->second]);
                }
            entry[i] = space[i]->load(fixture[i].code.data(), fixture[i].code.size(), fixture[i].rva, fixture[i].externals);
            progress = true;
        }
    }
    for (std::size_t i = 2; i < routine_count; ++i) check(entry[i] != nullptr, "every routine loads");

    // The world the globals hold: resources 0..6, modifier definitions (every fifth capped to [0, 1]), a clamp, an
    // all-categories object and a clear script profiler flag.
    unsigned char* db = block(0x100);
    unsigned char* resource_list = block(resources * 8);
    for (int r = 0; r < resources; ++r) {
        unsigned char* resource = block(0x40);
        put<std::int32_t>(resource + L->resource_index, r);
        put(resource_list + r * 8, resource);
    }
    put(db + L->resource_db_list, resource_list);
    unsigned char* definitions = block(0xb0 * (none + 1));
    for (int id = 0; id < modifiers; ++id) put<std::uint32_t>(definitions + id * 0xb0 + 0xa8, id % 5 == 0 ? 0x20u : 0u);
    std::set<std::int32_t> unused;
    unsigned char* all_categories = make_category(nullptr, 999, unused);
    const std::int64_t clamp = -30000;
    std::vector<unsigned char*> flag_slots, clamp_slots, db_slots;
    for (std::size_t i = 2; i < routine_count; ++i)
        for (const auto& e : fixture[i].externals) {
            if (e.kind != 2) continue;
            unsigned char* slot = space[i]->data(e.target);
            if (e.target == L->resource_db) { put(slot, db); db_slots.push_back(slot); }
            else if (e.target == L->modifier_definitions) put(slot, definitions);
            else if (e.target == L->clamp) { put(slot, clamp); clamp_slots.push_back(slot); }
            else if (e.target == L->all_categories) put(slot, all_categories);
            else if (e.target == L->profiler_flag) { slot[0] = 0; flag_slots.push_back(slot); }
        }
    check(!flag_slots.empty() && !clamp_slots.empty() && !db_slots.empty(), "the steps read the reviewed globals");

    // Categories: a chain of two under an invalid sentinel, and a lone one; the rule ids each step can consult.
    unsigned char* sentinel = block(category_size);
    put(sentinel, reinterpret_cast<void*>(category_vtable));
    std::set<std::int32_t> rule_ids;
    unsigned char* root = make_category(sentinel, 1, rule_ids);
    unsigned char* child = make_category(root, 2, rule_ids);
    unsigned char* lone = make_category(sentinel, 3, rule_ids);
    unsigned char* categories[] = {root, child, lone};

    // Inputs: plain lists draw ids 0..39 (no rule's); scripted lists add one rule id.
    struct Case { int step; unsigned char* category; List list; std::int64_t multiplier; std::int64_t vector[resources]; std::uint64_t world; bool scripted; };
    std::vector<Case> cases;
    std::vector<List> shapes;
    for (int s = 0; s < 24; ++s) {
        std::vector<std::int32_t> ids;
        std::vector<std::int64_t> values;
        const int n = static_cast<int>(rng() % 30);
        std::set<std::int32_t> used;
        for (int k = 0; k < n; ++k) {
            const std::int32_t id = static_cast<std::int32_t>(rng() % 40);
            if (!used.insert(id).second) continue;
            ids.push_back(id);
            values.push_back(static_cast<std::int64_t>(rng() % 250000) - 50000);
        }
        if (s % 6 == 5) { ids.push_back(*std::next(rule_ids.begin(), static_cast<long>(rng() % rule_ids.size()))); values.push_back(70000); }
        shapes.push_back(make_list(ids, values));
    }
    for (int k = 0; k < 400; ++k) {
        Case c{};
        c.step = static_cast<int>(rng() % 2);
        c.category = categories[rng() % 3];
        const List& shape = shapes[rng() % shapes.size()];
        c.list = rng() % 2 ? shape : make_list(shape.ids, shape.values);  // equal content at another address
        c.multiplier = rng() % 3 ? 100000 : 50000 + static_cast<std::int64_t>(rng() % 150000);
        for (int r = 0; r < resources; ++r) c.vector[r] = rng() % 3 ? static_cast<std::int64_t>(rng() % 5000000) : 0;
        c.world = rng();
        c.scripted = std::find_if(shape.ids.begin(), shape.ids.end(), [&](std::int32_t id) { return rule_ids.count(id) != 0; }) != shape.ids.end();
        cases.push_back(c);
    }
    // Repeats: the same inputs again, under another scope when no rule applies.
    const std::size_t originals = cases.size();
    for (std::size_t k = 0; k < originals; ++k) { Case c = cases[k]; c.world = rng(); cases.push_back(c); }

    Step steps[2] = {reinterpret_cast<Step>(entry[upkeep_step]), reinterpret_cast<Step>(entry[second_step])};
    CallSite sites[2] = {make_call_site(entry[upkeep_step]), make_call_site(entry[second_step])};
    auto run = [&](const Case& c, bool through_site, std::int64_t* out) {
        Vector v = make_vector(), scratch = make_vector();
        std::memcpy(v.data, c.vector, sizeof c.vector);
        unsigned char* scope = block(16);
        put(scope, c.world);
        if (through_site)
            reinterpret_cast<Step>(sites[c.step].code)(nullptr, c.category, scope, c.list.object, c.multiplier, v.handle, scratch.handle, nullptr);
        else
            steps[c.step](nullptr, c.category, scope, c.list.object, c.multiplier, v.handle, scratch.handle, nullptr);
        std::memcpy(out, v.data, resources * 8);
    };

    // Plain: the engine alone.
    std::vector<std::vector<std::int64_t>> plain(cases.size(), std::vector<std::int64_t>(resources));
    for (std::size_t k = 0; k < cases.size(); ++k) {
        const long before = trigger_runs.load();
        run(cases[k], true, plain[k].data());
        if (!cases[k].scripted) check(trigger_runs.load() == before, "no trigger runs without a rule's modifier");
    }
    long changed = 0, scripted_with_trigger = 0;
    for (std::size_t k = 0; k < originals; ++k) {
        changed += std::memcmp(plain[k].data(), cases[k].vector, sizeof cases[k].vector) != 0;
        if (cases[k].scripted) ++scripted_with_trigger;
    }
    check(changed > static_cast<long>(originals) / 2, "the steps change most vectors (the test reaches the modifier code)");
    check(trigger_runs.load() > 0 && scripted_with_trigger > 0, "rule triggers run for lists with a rule's modifier");

    // Hooked: the production entries in front of the engine's steps.
    check(MH_Initialize() == MH_OK, "MinHook initialize");
    check(MH_CreateHook(entry[upkeep_step], reinterpret_cast<void*>(&smt::upkeep_step_entry),
                        reinterpret_cast<void**>(&smt::original_upkeep_step)) == MH_OK &&
          MH_CreateHook(entry[second_step], reinterpret_cast<void*>(&smt::second_step_entry),
                        reinterpret_cast<void**>(&smt::original_second_step)) == MH_OK, "create hooks");
    smt::ResourceMemoPlaces places;
    // The memo reads the profiler flag the engine reads; here a copy, so the test can raise it without running the
    // engine's profiler code (which needs the game).
    static volatile unsigned char memo_flag = 0;
    places.profiler_flag = &memo_flag;
    places.clamp = reinterpret_cast<const volatile std::int64_t*>(clamp_slots[0]);
    places.resource_db = reinterpret_cast<void* const volatile*>(db_slots[0]);
    places.upkeep_return = sites[0].return_address;
    places.second_return = sites[1].return_address;
    smt::configure_resource_table_memo(*L, places, smt::ResourceMemoWorld{});
    check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "enable hooks");

    std::int64_t out[resources];
    for (std::size_t k = 0; k < cases.size(); ++k) {
        run(cases[k], true, out);
        check(!std::memcmp(out, plain[k].data(), sizeof out), "a hooked step equals the engine's");
    }
    auto totals = smt::resource_table_memo_totals();
    check(totals.calls == cases.size() && totals.passed == 0, "every call from the reviewed site is the memo's");
    check(totals.hits > cases.size() / 3, "repeats are answered from memory");
    check(totals.scripted > 0, "inputs with a rule's modifier run the engine");
    std::printf("resource_table_memo_test: %zu calls, %llu answered from memory, %llu misses, %llu ran a rule's script\n",
                cases.size(), static_cast<unsigned long long>(totals.hits), static_cast<unsigned long long>(totals.misses),
                static_cast<unsigned long long>(totals.scripted));

    // Mutations: one value, one id or one vector element changed must miss and still equal the engine.
    for (int k = 0; k < 200; ++k) {
        Case c = cases[rng() % originals];
        if (c.scripted) continue;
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
        std::int64_t plain_out[resources];
        // The plain answer: the engine directly (another call site, which the memo passes).
        run(c, false, plain_out);
        run(c, true, out);
        check(!std::memcmp(out, plain_out, sizeof out), "a changed input equals the engine's");
    }
    // Calls from anywhere else run the engine, and the profiler flag turns the memo off.
    const auto before = smt::resource_table_memo_totals();
    run(cases[0], false, out);
    check(!std::memcmp(out, plain[0].data(), sizeof out), "another call site equals the engine's");
    memo_flag = 1;
    run(cases[1], true, out);
    memo_flag = 0;
    check(!std::memcmp(out, plain[1].data(), sizeof out), "with the profiler on, the engine's");
    const auto after = smt::resource_table_memo_totals();
    check(after.passed >= before.passed + 2, "another call site and the profiler run the engine");
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "remove hooks");
    std::printf("resource_table_memo_test: %s, plain and hooked equal on %zu inputs and 200 mutations\n", argv[1], cases.size());
    return 0;
}
