// Feature2::scripted_trigger_cache: the engine's scripted trigger evaluation, its country AI update and its scope
// constructor, extracted from the installed executable. The country update runs a test planner that asks scripted
// trigger call sites, as the AI's ministers do; each call site's instance is a test trigger whose answer depends on
// everything a trigger could read. Plain, every question is evaluated. With the production hooks installed through
// MinHook, a repeat inside one country update is answered from memory, and every answer still equals the engine's: on
// each of the evaluation's three paths (yes/no, a compared value, the instance's own answer), for another call site or
// scope, for scopes without a key, after the update ends, and on another thread. Outside a country update nothing is
// remembered.
// Usage: scripted_trigger_cache_test.exe <build-id> <scripted_trigger_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "ai_weight_cache.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
#include "scripted_trigger_cache.hpp"
#include "smt_api.hpp"
#include "engine_layout.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSTC01", 8) && std::fread(&routines, 4, 1, input) == 1 && routines == 3,
          "fixture header");
    std::vector<Extracted> found(routines);
    for (auto& routine : found) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&routine.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              std::fread(&count, 4, 1, input) == 1 && size && size < 0x10000 && count < 0x1000, "routine header");
        routine.code.resize(size);
        check(std::fread(routine.code.data(), 1, size, input) == size, "routine bytes");
        routine.externals.resize(count);
        for (auto& e : routine.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return found;
}

template <class Value> static void put(unsigned char* at, Value value) { std::memcpy(at, &value, sizeof value); }
template <class Value> static Value get(const unsigned char* at) { Value value; std::memcpy(&value, at, sizeof value); return value; }

static const smt::AiWeightLayout* scope_layout = nullptr;
// The call site's fields the engine's evaluation reads (tools/scripted_trigger_cache.py proves the instance offset;
// the others are in the fixture's instructions): the instance, the compare operator, the expected value and the
// variant index that says which of the three it holds.
constexpr std::size_t site_instance = 0xd0, site_operator = 0x78, site_expected = 0xe0, site_variant = 0xe8, site_size = 0x100;
constexpr std::size_t instance_slot = 0x10, instance_value = 0x80, value_slot = 0xd0;
// The country AI update's fields (as in ai_update_caches_test).
constexpr std::size_t ai_active = 0x378, ai_enabled = 0x379, owner_flags = 0xc4, country_slot = 0x38;
const std::size_t country_owner = country_field(0x2ee8);
// The country stand-in holds every field the update reads on each build (human players at +0x361c on 4.6.2).
constexpr std::size_t scope_size = 0x200, ai_size = 0x600, country_size = 0x3700;
// The variant's three paths: 0 a compared value, 1 yes or no, anything else the instance's own answer.
enum Path : std::uint8_t { value_path = 0, bool_path = 1, own_path = 2 };
// The compare operators the value path knows, and one it does not (answers false).
constexpr std::int32_t operators[] = {1, 0x1d3, 0x1d4, 0x3cb, 0x3cc, 0x427, 7};

static smt::ScriptedTriggerEvaluate volatile evaluate = nullptr;  // called through a volatile pointer: each call goes
static smt::CountryAiUpdate volatile country_update = nullptr;      // to the routine's entry, where the hook sits
static void (*construct_scope)(void* scope) = nullptr;

// What the triggers read beside their arguments: it stands for the game state.
static thread_local std::uint64_t world = 1;
static std::atomic<long> instance_runs{0};

static std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
    a ^= b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2);
    return a * 0xff51afd7ed558ccdull;
}
static std::uint64_t identity_of(const unsigned char* scope) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < scope_layout->scope_identity_size; ++i) value = mix(value, scope[scope_layout->scope_identity + i]);
    return value;
}

// A call site's instance: its virtual table, its seed, a call site it asks in turn, and the value object of the value path.
struct Instance {
    const void* const* table = nullptr;
    std::uint64_t seed = 0;
    unsigned char* nested = nullptr;
    unsigned char padding[instance_value - 24] = {};
    const void* const* const* value = nullptr;  // -> the value object, whose first word is its virtual table
};
static_assert(offsetof(Instance, value) == instance_value, "the value object sits where the evaluation reads it");
static std::uint64_t reading(const Instance* instance, const unsigned char* scope) {
    ++instance_runs;
    std::uint64_t value = mix(instance->seed, world);
    value = mix(value, identity_of(scope));
    for (const std::size_t link : {scope_layout->scope_root, scope_layout->scope_from, scope_layout->scope_previous}) {
        const auto* linked = get<const unsigned char*>(scope + link);
        value = mix(value, linked && linked != scope ? 1 + identity_of(linked) : 0);
    }
    const auto* targets = get<const std::uint64_t*>(scope + scope_layout->scope_targets);
    value = mix(value, targets ? *targets : 0);
    value = mix(value, static_cast<std::uint64_t>(get<std::int32_t>(scope + scope_layout->scope_parameter_count)));
    if (instance->nested) value = mix(value, evaluate(instance->nested, const_cast<unsigned char*>(scope)) ? 3 : 5);
    return value;
}
static bool instance_holds(const Instance* instance, unsigned char* scope) { return (reading(instance, scope) >> 17) & 1; }
// The value path's object: (object, out, scope) -> out, the value in its first word. Its object is the instance it
// belongs to, so the value reads the same world.
struct ValueObject { const void* const* table; const Instance* instance; };
static void* value_of(const ValueObject* object, std::int64_t* out, unsigned char* scope) {
    *out = static_cast<std::int64_t>(reading(object->instance, scope) % 9) - 4;
    return out;
}
static const void* instance_table[instance_slot / 8 + 1] = {};
static const void* value_table[value_slot / 8 + 1] = {};

// A call site: the bytes the engine reads, and its instance and value object.
struct Site {
    std::unique_ptr<unsigned char[]> bytes{new unsigned char[site_size]()};
    std::unique_ptr<Instance> instance{new Instance};
    std::unique_ptr<ValueObject> object{new ValueObject};
    const void* const* object_pointer = nullptr;
    Site(std::uint64_t seed, Path path, std::uint64_t expected, std::int32_t op) {
        instance->table = instance_table;
        instance->seed = seed;
        object->table = value_table;
        object->instance = instance.get();
        object_pointer = reinterpret_cast<const void* const*>(object.get());
        instance->value = &object_pointer;
        put(bytes.get() + site_instance, static_cast<const void*>(instance.get()));
        bytes[site_variant] = path;
        put(bytes.get() + site_expected, expected);
        put(bytes.get() + site_operator, op);
    }
    unsigned char* at() { return bytes.get(); }
};

struct Scope {
    std::unique_ptr<unsigned char[]> block{new unsigned char[scope_size]()};
    Scope() { construct_scope(block.get()); }
    unsigned char* at() { return block.get(); }
};

// ---- The country AI update and the planner it jumps to ----
struct Request { unsigned char* site; unsigned char* scope; };
static thread_local const std::vector<Request>* script = nullptr;
static thread_local std::vector<int>* answers = nullptr;
static std::uintptr_t planner(void*) {
    for (const Request& request : *script) answers->push_back(evaluate(request.site, request.scope) ? 1 : 0);
    return 0x51;
}
static void* country_self(void* country) { return country; }
static bool country_valid(void*) { return true; }
static void* pass_through(void* value) { return value; }
static void clear_scratch(void*) {}
static void scope_built(void*) {}
static const void* country_table[16] = {};

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features2 & smt::bit(smt::Feature2::scripted_trigger_cache)) && (build->features & smt::ai_weight_cache),
          "named build offers the scripted trigger cache and the AI weight cache window");
    const smt::Routine& reviewed = build->scripted_trigger_cache.evaluate;
    scope_layout = &build->ai_weight_cache;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const Extracted& evaluate_code = fixture[0];
    const Extracted& update_code = fixture[1];
    const Extracted& scope_code = fixture[2];
    check(evaluate_code.rva == reviewed.rva && smt::routine_matches(reviewed, evaluate_code.code.data(), evaluate_code.code.size()) &&
          update_code.rva == scope_layout->country_update.rva && scope_code.rva == scope_layout->scope_constructor.rva,
          "each fixture routine is the build's");
    check(evaluate_code.externals.size() == 2 && evaluate_code.externals[0].kind == 0 && evaluate_code.externals[1].kind == 0 &&
          evaluate_code.externals[0].target == evaluate_code.externals[1].target,
          "the evaluation's only externals are the two calls of the bad variant access");

    // ---- Fingerprints through the production check ----
    int refused = 0;
    {
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(image, "image");
        smt::BuildAdapter local = *build;
        std::memcpy(image + 0x100, evaluate_code.code.data(), evaluate_code.code.size());
        local.scripted_trigger_cache.evaluate.rva = 0x100;
        check(smt::scripted_trigger_routine_matches(image, local), "the reviewed evaluation is accepted");
        for (const std::size_t at : {std::size_t{0}, evaluate_code.code.size() / 2, evaluate_code.code.size() - 1}) {
            image[0x100 + at] ^= 0x01;
            check(!smt::scripted_trigger_routine_matches(image, local), "a changed evaluation is refused"); ++refused;
            image[0x100 + at] ^= 0x01;
        }
        smt::BuildAdapter empty = local;
        empty.scripted_trigger_cache.evaluate.size = 0;
        check(!smt::scripted_trigger_routine_matches(image, empty), "a build without the evaluation is refused"); ++refused;
        VirtualFree(image, 0, MEM_RELEASE);
    }

    // ---- The engine routines ----
    relocated::Routine evaluate_space, update_space, scope_space;
    // The bad variant access is reached only when the variant changes under the evaluation: never here. Unbound, it fails.
    unsigned char* evaluate_entry = evaluate_space.load(evaluate_code.code.data(), evaluate_code.code.size(), evaluate_code.rva, evaluate_code.externals);
    evaluate = reinterpret_cast<smt::ScriptedTriggerEvaluate>(evaluate_entry);
    std::uint64_t scope_table_target = 0;
    for (const auto& e : scope_code.externals) {
        if (e.kind == 0) scope_space.bind(e.target, reinterpret_cast<const void*>(&scope_built));
        if (e.kind == 2 && e.target == scope_layout->scope_table_rva) scope_table_target = e.target;
    }
    check(scope_table_target != 0, "the scope constructor stores the reviewed scope table");
    construct_scope = reinterpret_cast<void (*)(void*)>(
        scope_space.load(scope_code.code.data(), scope_code.code.size(), scope_code.rva, scope_code.externals));
    std::vector<relocated::External> calls, globals;
    std::uint64_t planner_target = 0;
    for (const auto& e : update_code.externals) {
        if (e.kind == 0) calls.push_back(e);
        if (e.kind == 1) planner_target = e.target;
        if (e.kind == 2) globals.push_back(e);
    }
    check(calls.size() == 4 && planner_target && globals.size() == 6, "the country update's externals are the ones the test provides");
    update_space.bind(calls[0].target, reinterpret_cast<const void*>(&clear_scratch));
    update_space.bind(calls[1].target, reinterpret_cast<const void*>(&country_valid));
    update_space.bind(calls[2].target, reinterpret_cast<const void*>(&pass_through));
    update_space.bind(calls[3].target, reinterpret_cast<const void*>(&pass_through));
    update_space.bind(planner_target, reinterpret_cast<const void*>(&planner));
    std::vector<unsigned char> country(country_size), owner(0x100), ai(ai_size);
    country_table[country_slot / 8] = reinterpret_cast<const void*>(&country_self);
    put(country.data(), static_cast<const void*>(country_table));
    put(country.data() + country_owner, owner.data());
    owner[owner_flags] = 1;
    ai[ai_active] = 1; ai[ai_enabled] = 1;
    put(update_space.data(globals[1].target), country.data());
    *update_space.data(globals[4].target) = 1;
    unsigned char* update_entry = update_space.load(update_code.code.data(), update_code.code.size(), update_code.rva, update_code.externals);
    country_update = reinterpret_cast<smt::CountryAiUpdate>(update_entry);
    instance_table[instance_slot / 8] = reinterpret_cast<const void*>(&instance_holds);
    value_table[value_slot / 8] = reinterpret_cast<const void*>(&value_of);

    // The scope key comes from the AI weight cache's layout: its scope table is the constructor's stand-in here.
    smt::AiWeightLayout bound = *scope_layout;
    bound.scope_table_rva = reinterpret_cast<std::uintptr_t>(scope_space.data(scope_table_target)) - reinterpret_cast<std::uintptr_t>(evaluate_entry);
    smt::configure_ai_weight_cache(evaluate_entry, bound);

    // ---- The world of the test ----
    std::mt19937_64 random(20261126);
    std::vector<std::unique_ptr<Site>> sites;
    const auto add_site = [&](Path path, std::uint64_t expected = 0, std::int32_t op = 1) {
        sites.push_back(std::make_unique<Site>(random(), path, expected, op));
        return sites.back()->at();
    };
    // Sites 0-1 yes and no, 2-8 a compared value (every operator, and one unknown), 9 the instance's own answer.
    add_site(bool_path, 1);
    add_site(bool_path, 0);
    for (const std::int32_t op : operators) add_site(value_path, static_cast<std::uint64_t>(std::int64_t{1}), op);
    add_site(own_path);
    const std::size_t plain_sites = sites.size();
    unsigned char* outer = add_site(bool_path, 1);  // asks site 0 with the same scope
    sites.back()->instance->nested = sites[0]->at();
    Site empty_site(0, bool_path, 1, 1);
    put(empty_site.at() + site_instance, static_cast<const void*>(nullptr));
    const std::size_t scope_count = 24;
    std::vector<Scope> scopes(scope_count);
    for (std::size_t i = 0; i < scope_count; ++i)
        for (std::size_t b = 0; b < scope_layout->scope_identity_size; ++b)
            scopes[i].at()[scope_layout->scope_identity + b] = static_cast<unsigned char>(random());
    const auto question = [&](std::size_t site, std::size_t scope) { return Request{sites[site]->at(), scopes[scope].at()}; };
    struct Result { long runs; std::vector<int> got; };
    const auto update = [&](const std::vector<Request>& requests) {
        Result result{instance_runs, {}};
        script = &requests; answers = &result.got;
        check(country_update(ai.data()) == 0x51, "the country update returns the planner's value");
        script = nullptr; answers = nullptr;
        result.runs = instance_runs - result.runs;
        return result;
    };
    // The engine's answers: the same questions asked through the routine behind the hook.
    const auto engine_answers = [&](const std::vector<Request>& requests) {
        std::vector<int> expected;
        for (const Request& request : requests) expected.push_back(smt::original_scripted_trigger(request.site, request.scope) ? 1 : 0);
        return expected;
    };
    // A model of the engine's evaluation, to show the three paths are the engine's and are each reached.
    const auto model = [&](std::size_t site, std::size_t scope) {
        const Site& s = *sites[site];
        const std::uint8_t path = s.bytes[site_variant];
        if (path == bool_path) return instance_holds(s.instance.get(), scopes[scope].at()) == (s.bytes[site_expected] != 0) ? 1 : 0;
        if (path != value_path) return instance_holds(s.instance.get(), scopes[scope].at()) ? 1 : 0;
        std::int64_t value = 0;
        value_of(s.object.get(), &value, scopes[scope].at());
        const std::int64_t expected = get<std::int64_t>(s.bytes.get() + site_expected);
        switch (get<std::int32_t>(s.bytes.get() + site_operator)) {
        case 1: return value == expected ? 1 : 0;
        case 0x1d3: return value > expected ? 1 : 0;
        case 0x1d4: return value < expected ? 1 : 0;
        case 0x3cb: return value >= expected ? 1 : 0;
        case 0x3cc: return value <= expected ? 1 : 0;
        case 0x427: return value != expected ? 1 : 0;
        default: return 0;
        }
    };

    // ---- Plain: every question is evaluated, by the engine's own three paths ----
    {
        bool agrees = true, holds[2] = {false, false};
        for (std::size_t site = 0; site < plain_sites; ++site)
            for (std::size_t scope = 0; scope < scope_count; ++scope) {
                const int got = evaluate(sites[site]->at(), scopes[scope].at()) ? 1 : 0;
                agrees &= got == model(site, scope);
                holds[got] = true;
            }
        check(agrees && holds[0] && holds[1], "plain: the engine's evaluation answers as the model on every path, both ways");
        check(!evaluate(empty_site.at(), scopes[0].at()), "plain: a call site without an instance is false");
    }
    Result r = update({question(0, 0), question(0, 0), question(4, 1), question(4, 1)});
    check(r.runs == 4 && r.got[0] == r.got[1] && r.got[2] == r.got[3], "plain: equal questions in an update are each evaluated");
    const std::vector<int> plain = r.got;

    // ---- Hooked ----
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(evaluate_entry, reinterpret_cast<void*>(&smt::scripted_trigger_entry), reinterpret_cast<void**>(&smt::original_scripted_trigger)) == MH_OK &&
          MH_CreateHook(update_entry, reinterpret_cast<void*>(&smt::country_ai_update_entry), reinterpret_cast<void**>(&smt::original_country_ai_update)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on the scripted trigger evaluation and the country AI update");
    smt::ScriptedTriggerCounts counts = smt::scripted_trigger_counts();
    check(counts.remembered + counts.evaluated + counts.passed == 0, "nothing counted before the first hooked call");

    long runs = instance_runs;
    check((evaluate(sites[0]->at(), scopes[0].at()) ? 1 : 0) == plain[0] && (evaluate(sites[0]->at(), scopes[0].at()) ? 1 : 0) == plain[0] &&
          instance_runs - runs == 2, "hooked: outside a country update every question is evaluated");
    counts = smt::scripted_trigger_counts();
    check(counts.remembered + counts.evaluated + counts.passed == 0, "hooked: nothing is counted outside an update");
    check(!evaluate(empty_site.at(), scopes[0].at()), "hooked: a call site without an instance is false outside an update");

    std::vector<Request> requests{question(0, 0), question(0, 0), question(1, 0), question(0, 1), question(0, 0),
                                  question(4, 2), question(4, 2), question(9, 3), question(9, 3)};
    r = update(requests);
    check(r.runs == 5 && r.got == engine_answers(requests),
          "hooked: inside an update a repeat is not evaluated, another call site or scope is, and every answer is the engine's");
    counts = smt::scripted_trigger_counts();
    check(counts.remembered == 4 && counts.evaluated == 5 && counts.passed == 0, "hooked: the update's questions are counted");

    // Every path and operator, each site twice on each scope: one evaluation each, the engine's answers.
    requests.clear();
    for (std::size_t site = 0; site < plain_sites; ++site)
        for (std::size_t scope = 0; scope < 8; ++scope) { requests.push_back(question(site, scope)); requests.push_back(question(site, scope)); }
    r = update(requests);
    {
        bool agrees = true;
        for (std::size_t i = 0; i < requests.size(); ++i) agrees &= r.got[i] == model(i / 16, (i % 16) / 2);
        check(r.runs == static_cast<long>(requests.size() / 2) && r.got == engine_answers(requests) && agrees,
              "hooked: every path and operator is remembered with the engine's answer");
    }
    // A call site without an instance inside an update: false, and false again.
    requests = {{empty_site.at(), scopes[0].at()}, {empty_site.at(), scopes[0].at()}};
    r = update(requests);
    check(r.got == std::vector<int>({0, 0}) && r.runs == 0, "hooked: a call site without an instance is false inside an update");

    // The memory ends with the update.
    world = 2;
    requests = {question(0, 0), question(0, 0), question(4, 1), question(4, 1)};
    r = update(requests);
    check(r.runs == 2 && r.got == engine_answers(requests), "hooked: the next update evaluates again, in the new world");

    // A scope without a key (saved targets, parameters, a foreign object) is evaluated every time.
    {
        Scope targeted, with_parameters, foreign;
        std::uint64_t target_data = 5;
        put(targeted.at() + scope_layout->scope_targets, &target_data);
        put(with_parameters.at() + scope_layout->scope_parameter_count, std::int32_t{2});
        put(foreign.at(), static_cast<const void*>(instance_table));
        requests.clear();
        for (Scope* scope : {&targeted, &with_parameters, &foreign})
            for (int twice = 0; twice < 2; ++twice) requests.push_back({sites[0]->at(), scope->at()});
        const smt::ScriptedTriggerCounts before = smt::scripted_trigger_counts();
        r = update(requests);
        counts = smt::scripted_trigger_counts();
        check(r.runs == 6 && r.got == engine_answers(requests) && counts.passed - before.passed == 6 && counts.evaluated == before.evaluated,
              "hooked: a scope without a key is evaluated every time");
    }
    // Scopes are told apart by their key: another identity, another link.
    {
        Scope twin, other, linked;
        std::memcpy(twin.at() + scope_layout->scope_identity, scopes[0].at() + scope_layout->scope_identity, scope_layout->scope_identity_size);
        std::memcpy(other.at() + scope_layout->scope_identity, scopes[0].at() + scope_layout->scope_identity, scope_layout->scope_identity_size);
        other.at()[scope_layout->scope_identity + scope_layout->scope_identity_size - 1] ^= 1;
        std::memcpy(linked.at() + scope_layout->scope_identity, scopes[0].at() + scope_layout->scope_identity, scope_layout->scope_identity_size);
        put(linked.at() + scope_layout->scope_from, scopes[3].at());
        requests.clear();
        for (unsigned char* scope : {scopes[0].at(), twin.at(), other.at(), linked.at()}) requests.push_back({sites[3]->at(), scope});
        r = update(requests);
        check(r.runs == 3 && r.got == engine_answers(requests) && r.got[0] == r.got[1],
              "hooked: a scope of the same identity is remembered; another identity and another link are evaluated");
    }
    // Two call sites of the same template text are two call sites: each has its own instance and its own answer.
    {
        Site a(77, bool_path, 1, 1), b(77, bool_path, 0, 1);
        requests = {{a.at(), scopes[5].at()}, {b.at(), scopes[5].at()}, {a.at(), scopes[5].at()}, {b.at(), scopes[5].at()}};
        r = update(requests);
        check(r.runs == 2 && r.got == engine_answers(requests) && r.got[0] != r.got[1], "hooked: two call sites are never answered for each other");
    }
    // A scripted trigger whose instance asks another call site: both are kept.
    requests = {{outer, scopes[4].at()}, question(0, 4), {outer, scopes[4].at()}};
    r = update(requests);
    check(r.runs == 2 && r.got == engine_answers(requests), "hooked: a scripted trigger asked inside another is remembered too");
    // Nested call sites whose keys share a set of the memory. Each pair is asked in its own update, so every set starts
    // with no entry of the update; eight pairs per set make it near certain that some pairs share one (a key holds the
    // call site's address, so which pairs do changes from run to run). Both call sites of every pair are kept.
    {
        const std::size_t pairs = 8 * smt::scripted_trigger_sets;
        std::mt19937_64 pair_random(20261206);
        std::vector<std::unique_ptr<Site>> inner, outer_sites;
        for (std::size_t i = 0; i < pairs; ++i) {
            inner.push_back(std::make_unique<Site>(pair_random(), bool_path, 1, 1));
            outer_sites.push_back(std::make_unique<Site>(pair_random(), bool_path, 1, 1));
            outer_sites.back()->instance->nested = inner.back()->at();
        }
        std::size_t lost = 0;
        for (std::size_t i = 0; i < pairs; ++i) {
            requests = {{outer_sites[i]->at(), scopes[4].at()}, {inner[i]->at(), scopes[4].at()}, {outer_sites[i]->at(), scopes[4].at()}};
            r = update(requests);
            check(r.got == engine_answers(requests), "hooked: every nested pair's answers are the engine's");
            lost += r.runs != 2;
        }
        check(lost == 0, "hooked: a scripted trigger asked inside another is kept when both share a set of the memory");
    }
    // More call sites than the memory holds: no question is taken for another.
    {
        std::vector<std::unique_ptr<Site>> crowd;
        for (std::size_t i = 0; i < 3 * smt::scripted_trigger_sets * smt::scripted_trigger_ways / 2; ++i)
            crowd.push_back(std::make_unique<Site>(random(), static_cast<Path>(random() % 3), random() % 2, operators[random() % 7]));
        requests.clear();
        for (auto& site : crowd) requests.push_back({site->at(), scopes[random() % 3].at()});
        const std::size_t once = requests.size();
        for (std::size_t i = 0; i < once; ++i) requests.push_back(requests[(i * 7919) % once]);
        r = update(requests);
        check(r.got == engine_answers(requests) && r.runs >= static_cast<long>(once) && r.runs < static_cast<long>(2 * once),
              "hooked: more call sites than the memory holds are each answered with their own answer");
    }
    // Many scopes that differ only at the end of the key.
    {
        const std::size_t crowd = 1200;
        std::vector<Scope> targets(crowd), holders(crowd);
        requests.clear();
        for (std::size_t i = 0; i < crowd; ++i) {
            put(targets[i].at() + scope_layout->scope_identity + scope_layout->scope_identity_size - 8, static_cast<std::uint64_t>(i + 1));
            put(holders[i].at() + scope_layout->scope_previous, targets[i].at());
            requests.push_back({sites[0]->at(), holders[i].at()});
        }
        r = update(requests);
        check(r.runs == static_cast<long>(crowd) && r.got == engine_answers(requests), "hooked: scopes that differ only at the end of the key are told apart");
    }

    // ---- The differential run: random updates against the engine's answers ----
    const int rounds = 3000;
    long asked = 0, computed = 0, engine_computed = 0;
    for (int round = 0; round < rounds; ++round) {
        world = random();
        requests.clear();
        const std::size_t distinct_sites = 1 + random() % sites.size(), distinct_scopes = 1 + random() % 6;
        for (std::size_t n = 1 + random() % 300; n; --n) requests.push_back(question(random() % distinct_sites, random() % distinct_scopes));
        const long before = instance_runs;
        const std::vector<int> expected = engine_answers(requests);
        engine_computed += instance_runs - before;
        r = update(requests);
        if (r.got != expected) { std::fprintf(stderr, "FAIL: differential round %d: an answer differs from the engine's\n", round); return 1; }
        asked += static_cast<long>(requests.size());
        computed += r.runs;
    }
    check(computed * 2 < engine_computed, "the differential run remembers most repeats");

    // ---- Two threads, each with its own world and its own memory ----
    {
        bool agree[2] = {true, true};
        std::vector<std::thread> threads;
        for (int t = 0; t < 2; ++t)
            threads.emplace_back([&, t] {
                std::vector<unsigned char> own_ai(ai_size);
                own_ai[ai_active] = 1; own_ai[ai_enabled] = 1;
                std::mt19937_64 own(500 + static_cast<unsigned>(t));
                for (int i = 0; i < 400; ++i) {
                    world = own();
                    std::vector<Request> mine;
                    for (int n = 0; n < 30; ++n) mine.push_back(question(own() % sites.size(), own() % 5));
                    const std::vector<int> expected = engine_answers(mine);
                    std::vector<int> got;
                    script = &mine; answers = &got;
                    country_update(own_ai.data());
                    agree[t] &= got == expected;
                }
            });
        for (auto& thread : threads) thread.join();
        check(agree[0] && agree[1], "two threads, each in its own update and world, get the engine's answers");
    }

    // ---- Restored ----
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    world = 9;
    r = update({question(0, 0), question(0, 0), question(4, 1), question(4, 1)});
    check(r.runs == 4, "restored: every question is evaluated again");
    counts = smt::scripted_trigger_counts();
    std::printf("scripted_trigger_cache_test: the engine's scripted trigger evaluation, country AI update and scope constructor on %s; "
                "%d updates with %ld questions equal the engine's, %ld evaluated instead of %ld; the three paths and every operator, "
                "scopes without a key, nested call sites, a crowded memory, the next update, two threads and restore pass; "
                "%llu remembered, %llu evaluated, %llu passed on; %d fingerprint refusals\n",
                argv[1], rounds, asked, computed, engine_computed, static_cast<unsigned long long>(counts.remembered),
                static_cast<unsigned long long>(counts.evaluated), static_cast<unsigned long long>(counts.passed), refused);
    return 0;
}
