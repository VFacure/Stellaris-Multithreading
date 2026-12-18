// Feature ai_weight_cache: the engine's weight factor routine, its country AI update and its scope constructor,
// extracted from the installed executable. The country update runs a test planner that asks for weights, as the AI's
// ministers do. Plain, every evaluation runs every modifier. With the production hooks installed through MinHook, a
// repeat inside one country update is answered from memory, and every answer still equals the engine's: for another
// weight, for a scope that differs in any identity byte or in any linked scope, for scopes with saved targets or
// parameters, after the update ends, and on another thread. The scopes are built by the engine's own constructor;
// the weights, modifiers, AI and country are test objects laid out as the instructions say.
// Usage: ai_weight_cache_test.exe <build-id> <ai_weight_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "ai_weight_cache.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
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
#include <tuple>
#include <utility>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTAIW01", 8) && std::fread(&routines, 4, 1, input) == 1 && routines == 3,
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

static const smt::AiWeightLayout* layout = nullptr;
// Fields of the engine's own routines that the hooks do not read. They are in the fixture's instructions.
constexpr std::size_t weight_base = 0x10, weight_modifiers = 0x20, weight_modifier_count = 0x2c, modifier_slot = 0x20;
constexpr std::size_t ai_active = 0x378, ai_enabled = 0x379, owner_flags = 0xc4, country_slot = 0x38;
const std::size_t country_owner = country_field(0x2ee8);
// The country stand-in holds every field the update reads on each build (human players at +0x361c on 4.6.2).
constexpr std::size_t scope_size = 0x200, ai_size = 0x600, country_size = 0x3700;

// ---- The engine routines ----
static smt::WeightFactor volatile weight_factor = nullptr;   // called through volatile pointers: each call goes to the
static smt::CountryAiUpdate volatile country_update = nullptr;  // routine's entry, where the hook sits
static void (*construct_scope)(void* scope) = nullptr;

// ---- Test objects ----
// What the modifiers read beside the scope: it stands for the game state, which changes only between updates.
static thread_local std::uint64_t world = 1;
static std::atomic<long> modifier_runs{0};

static std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
    a ^= b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2);
    return a * 0xff51afd7ed558ccdull;
}
static std::uint64_t identity_of(const unsigned char* scope) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < layout->scope_identity_size; ++i) value = mix(value, scope[layout->scope_identity + i]);
    return value;
}
struct Weight;
struct Modifier {
    const void* table;
    std::uint64_t seed;
    Weight* nested;  // a modifier that asks for another weight with the same scope
};
struct Weight {
    unsigned char block[0x40] = {};
    std::vector<Modifier> modifiers;
    std::vector<Modifier*> list;
    void bind(std::uint64_t base) {
        list.clear();
        for (Modifier& modifier : modifiers) list.push_back(&modifier);
        put(block + weight_base, base);
        put(block + weight_modifiers, list.data());
        put(block + weight_modifier_count, static_cast<std::int32_t>(list.size()));
    }
};
// A modifier scales the factor by everything a scripted trigger could read: the scope's identity, the scopes it links
// to, its saved targets and parameters, and the world.
static void scale(Modifier* modifier, std::uint64_t* out, const unsigned char* scope) {
    ++modifier_runs;
    std::uint64_t value = mix(*out, modifier->seed);
    value = mix(value, world);
    value = mix(value, identity_of(scope));
    for (const std::size_t link : {layout->scope_root, layout->scope_from, layout->scope_previous}) {
        const auto* linked = get<const unsigned char*>(scope + link);
        value = mix(value, linked && linked != scope ? 1 + identity_of(linked) : 0);
    }
    const auto* targets = get<const std::uint64_t*>(scope + layout->scope_targets);
    value = mix(value, targets ? *targets : 0);
    value = mix(value, static_cast<std::uint64_t>(get<std::int32_t>(scope + layout->scope_parameter_count)));
    if (modifier->nested) {
        std::uint64_t inner = 0;
        check(weight_factor(modifier->nested->block, &inner, scope) == &inner, "a nested weight returns its buffer");
        value = mix(value, inner);
    }
    *out = value;
}
static const void* modifier_table[8] = {};

struct Scope {
    std::unique_ptr<unsigned char[]> block{new unsigned char[scope_size]()};
    Scope() { construct_scope(block.get()); }
    unsigned char* at() { return block.get(); }
};
static std::uint64_t ask(Weight& weight, unsigned char* scope) {
    std::uint64_t out = 0xdeadbeef;
    check(weight_factor(weight.block, &out, scope) == &out, "the weight routine returns its buffer");
    return out;
}

// ---- The country AI update: what it calls, and the planner it jumps to ----
struct Request { Weight* weight; unsigned char* scope; };
static thread_local const std::vector<Request>* script = nullptr;
static thread_local std::vector<std::uint64_t>* answers = nullptr;
static thread_local int nested_updates = 0;
static thread_local unsigned char* current_ai = nullptr;
static std::uintptr_t planner(void* ai) {
    check(ai == current_ai, "the planner gets the AI");
    if (nested_updates > 0) {  // an update that starts inside an update, after the outer one asked its first weight
        --nested_updates;
        answers->push_back(ask(*script->front().weight, script->front().scope));
        country_update(ai);
    }
    for (const Request& request : *script) answers->push_back(ask(*request.weight, request.scope));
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
    check(build && (build->features & smt::ai_weight_cache), "named build offers the AI weight cache");
    const smt::AiWeightLayout& reviewed = build->ai_weight_cache;
    layout = &reviewed;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const smt::Routine* named[3] = {&reviewed.weight_factor, &reviewed.country_update, &reviewed.scope_constructor};
    for (std::size_t i = 0; i < 3; ++i)
        check(fixture[i].rva == named[i]->rva && smt::routine_matches(*named[i], fixture[i].code.data(), fixture[i].code.size()),
              "each fixture routine is the build's");
    check(reviewed.scope_identity_size <= smt::ai_weight_identity_limit && reviewed.scope_parameter_count + 4 <= scope_size,
          "the scope fields fit the test");

    // ---- Fingerprints through the production check ----
    int refused = 0;
    {
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(image, "image");
        smt::BuildAdapter local = *build;
        smt::Routine* placed[3] = {&local.ai_weight_cache.weight_factor, &local.ai_weight_cache.country_update,
                                   &local.ai_weight_cache.scope_constructor};
        for (std::size_t i = 0; i < 3; ++i) {
            std::memcpy(image + 0x100 + i * 0x400, fixture[i].code.data(), fixture[i].code.size());
            placed[i]->rva = 0x100 + i * 0x400;
        }
        check(smt::ai_weight_routines_match(image, local), "the reviewed routines are accepted");
        for (std::size_t i = 0; i < 3; ++i) {
            image[0x100 + i * 0x400 + fixture[i].code.size() / 2] ^= 0x01;
            check(!smt::ai_weight_routines_match(image, local), "a changed routine is refused"); ++refused;
            image[0x100 + i * 0x400 + fixture[i].code.size() / 2] ^= 0x01;
        }
        smt::BuildAdapter broken = local;
        broken.ai_weight_cache.scope_identity_size = 0;
        check(!smt::ai_weight_routines_match(image, broken), "a scope without identity bytes is refused"); ++refused;
        broken.ai_weight_cache.scope_identity_size = smt::ai_weight_identity_limit + 1;
        check(!smt::ai_weight_routines_match(image, broken), "more identity bytes than the cache keeps are refused"); ++refused;
        broken.ai_weight_cache.scope_identity_size = smt::ai_weight_identity_limit;
        check(smt::ai_weight_routines_match(image, broken), "as many identity bytes as the cache keeps are accepted");
        VirtualFree(image, 0, MEM_RELEASE);
    }

    // ---- The engine routines ----
    const Extracted& weight_code = fixture[0];
    const Extracted& update_code = fixture[1];
    const Extracted& scope_code = fixture[2];
    relocated::Routine weight_space, update_space, scope_space;
    check(weight_code.externals.empty(), "the weight routine calls nothing but the modifiers");
    unsigned char* weight_entry = weight_space.load(weight_code.code.data(), weight_code.code.size(), weight_code.rva, weight_code.externals);
    weight_factor = reinterpret_cast<smt::WeightFactor>(weight_entry);
    // The scope constructor: its two tables are stand-ins, and its one call finishes an empty parameter array.
    std::uint64_t scope_table_target = 0;
    for (const auto& e : scope_code.externals) {
        if (e.kind == 0) scope_space.bind(e.target, reinterpret_cast<const void*>(&scope_built));
        if (e.kind == 2 && e.target == reviewed.scope_table_rva) scope_table_target = e.target;
    }
    check(scope_table_target != 0, "the scope constructor stores the reviewed scope table");
    construct_scope = reinterpret_cast<void (*)(void*)>(
        scope_space.load(scope_code.code.data(), scope_code.code.size(), scope_code.rva, scope_code.externals));
    const unsigned char* scope_table = scope_space.data(scope_table_target);
    // The country update: its calls in order (clear the day's scratch, is the country valid, the player's country in two
    // steps) and its jump to the planner; its globals (no registry, so the fallback country; the AI is switched on).
    std::vector<relocated::External> calls, globals;
    std::uint64_t planner_target = 0;
    for (const auto& e : update_code.externals) {
        if (e.kind == 0) calls.push_back(e);
        if (e.kind == 1) planner_target = e.target;
        if (e.kind == 2) globals.push_back(e);
    }
    check(calls.size() == 4 && planner_target && globals.size() == 6 && globals[2].target == globals[5].target, "the country update's externals are the ones the test provides");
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
    put(update_space.data(globals[1].target), country.data());  // the fallback country
    *update_space.data(globals[4].target) = 1;                   // the AI is switched on
    unsigned char* update_entry = update_space.load(update_code.code.data(), update_code.code.size(), update_code.rva, update_code.externals);
    country_update = reinterpret_cast<smt::CountryAiUpdate>(update_entry);
    modifier_table[modifier_slot / 8] = reinterpret_cast<const void*>(&scale);

    smt::AiWeightLayout bound = reviewed;
    bound.scope_table_rva = reinterpret_cast<std::uintptr_t>(scope_table) - reinterpret_cast<std::uintptr_t>(weight_entry);
    smt::configure_ai_weight_cache(weight_entry, bound);

    // ---- The world of the test ----
    std::mt19937_64 random(20261126);
    const std::size_t weight_count = 12, scope_count = 40;
    std::vector<Weight> weights(weight_count);
    for (std::size_t i = 0; i < weight_count; ++i) {
        for (std::size_t m = 0; m < i % 4 + 1; ++m) weights[i].modifiers.push_back({modifier_table, random(), nullptr});
        weights[i].bind(random());
    }
    weights[7].modifiers[0].nested = &weights[2];  // a weight whose modifier asks for another weight
    std::vector<Scope> scopes(scope_count);
    for (std::size_t i = 0; i < scope_count; ++i) {
        for (std::size_t b = 0; b < reviewed.scope_identity_size; ++b)
            scopes[i].at()[reviewed.scope_identity + b] = static_cast<unsigned char>(i < 8 ? i * (b + 1) : random());
        check(get<const void*>(scopes[i].at()) == scope_table && get<unsigned char*>(scopes[i].at() + reviewed.scope_root) == scopes[i].at() &&
              get<unsigned char*>(scopes[i].at() + reviewed.scope_from) == scopes[i].at() &&
              get<unsigned char*>(scopes[i].at() + reviewed.scope_previous) == scopes[i].at() &&
              get<void*>(scopes[i].at() + reviewed.scope_targets) == nullptr && get<std::int32_t>(scopes[i].at() + reviewed.scope_parameter_count) == 0,
              "the engine's constructor builds a plain scope: its table, three links to itself, no targets, no parameters");
    }
    // One country update that asks the requests in order; the answers it got.
    const auto update = [&](const std::vector<Request>& requests) {
        std::vector<std::uint64_t> got;
        script = &requests; answers = &got; current_ai = ai.data();
        country_update(ai.data());
        script = nullptr; answers = nullptr;
        return got;
    };
    const auto engine_answers = [&](const std::vector<Request>& requests) {
        std::vector<std::uint64_t> expected;
        for (const Request& request : requests) {
            std::uint64_t out = 0;
            smt::original_weight_factor(request.weight->block, &out, request.scope);
            expected.push_back(out);
        }
        return expected;
    };
    const auto runs_of = [&](const std::vector<Request>& requests) {
        const long before = modifier_runs;
        const std::vector<std::uint64_t> got = update(requests);
        return std::pair<long, std::vector<std::uint64_t>>(modifier_runs - before, got);
    };
    Weight& one = weights[0];   // one modifier
    Weight& three = weights[2]; // three modifiers
    unsigned char* s0 = scopes[0].at();
    unsigned char* s1 = scopes[1].at();

    // ---- Plain: every evaluation runs every modifier ----
    auto [plain_runs, plain_answers] = runs_of({{&three, s0}, {&three, s0}, {&three, s0}});
    check(plain_runs == 9 && plain_answers.size() == 3 && plain_answers[0] == plain_answers[1] && plain_answers[1] == plain_answers[2] &&
          plain_answers[0] != 0xdeadbeef, "plain: three evaluations of one weight run its three modifiers three times, with one answer");

    // ---- Hooked ----
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(weight_entry, reinterpret_cast<void*>(&smt::weight_factor_entry), reinterpret_cast<void**>(&smt::original_weight_factor)) == MH_OK &&
          MH_CreateHook(update_entry, reinterpret_cast<void*>(&smt::country_ai_update_entry),
                        reinterpret_cast<void**>(&smt::original_country_ai_update)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on the weight routine and the country AI update");
    smt::AiWeightCounts counts = smt::ai_weight_counts();
    check(counts.updates == 0 && counts.remembered == 0 && counts.evaluated == 0 && counts.passed == 0, "nothing counted before the first hooked call");

    long before = modifier_runs;
    check(ask(three, s0) == plain_answers[0] && ask(three, s0) == plain_answers[0] && modifier_runs - before == 6,
          "hooked: outside a country update every evaluation is the engine's");
    counts = smt::ai_weight_counts();
    check(counts.remembered == 0 && counts.evaluated == 0 && counts.passed == 0, "hooked: nothing is counted outside an update");

    auto [runs, got] = runs_of({{&three, s0}, {&three, s0}, {&three, s0}, {&one, s0}, {&three, s1}, {&three, s0}});
    check(runs == 3 + 1 + 3 && got == engine_answers({{&three, s0}, {&three, s0}, {&three, s0}, {&one, s0}, {&three, s1}, {&three, s0}}),
          "hooked: inside an update a repeat runs no modifier, another weight or scope runs its own, and every answer is the engine's");
    counts = smt::ai_weight_counts();
    check(counts.updates == 1 && counts.remembered == 3 && counts.evaluated == 3 && counts.passed == 0, "hooked: the update's evaluations are counted");

    // The memory ends with the update: the world changes between updates, and the next update sees the new one.
    world = 2;
    std::tie(runs, got) = runs_of({{&three, s0}, {&three, s0}});
    check(runs == 3 && got == engine_answers({{&three, s0}, {&three, s0}}) && got[0] != plain_answers[0],
          "hooked: the next update evaluates again and gets the new world's answer");

    // Every identity byte tells two scopes apart.
    for (std::size_t b = 0; b < reviewed.scope_identity_size; ++b) {
        std::vector<Request> requests{{&three, s0}};
        Scope twin;
        std::memcpy(twin.at() + reviewed.scope_identity, s0 + reviewed.scope_identity, reviewed.scope_identity_size);
        requests.push_back({&three, twin.at()});  // the same identity in another object: one scope, remembered
        Scope other;
        std::memcpy(other.at() + reviewed.scope_identity, s0 + reviewed.scope_identity, reviewed.scope_identity_size);
        other.at()[reviewed.scope_identity + b] ^= 0x10;
        requests.push_back({&three, other.at()});
        std::tie(runs, got) = runs_of(requests);
        check(runs == 6 && got == engine_answers(requests) && got[0] == got[1] && got[0] != got[2],
              "hooked: a scope with the same identity is remembered, and one that differs in any identity byte is evaluated");
    }
    // Every link tells two scopes apart: to itself, to another scope, to a scope of another identity.
    for (const std::size_t link : {reviewed.scope_root, reviewed.scope_from, reviewed.scope_previous}) {
        Scope plain, linked, relinked, same_link;
        for (Scope* scope : {&plain, &linked, &relinked, &same_link})
            std::memcpy(scope->at() + reviewed.scope_identity, s0 + reviewed.scope_identity, reviewed.scope_identity_size);
        put(linked.at() + link, scopes[3].at());
        put(relinked.at() + link, scopes[4].at());
        put(same_link.at() + link, scopes[3].at());
        const std::vector<Request> requests{{&three, plain.at()}, {&three, linked.at()}, {&three, relinked.at()}, {&three, same_link.at()}};
        std::tie(runs, got) = runs_of(requests);
        check(runs == 9 && got == engine_answers(requests) && got[0] != got[1] && got[1] != got[2] && got[1] == got[3],
              "hooked: a link to another scope, and to a scope of another identity, are told apart; the same link is remembered");
    }
    {
        // The same other scope on two different links gives two scopes.
        Scope by_root, by_from;
        put(by_root.at() + reviewed.scope_root, scopes[3].at());
        put(by_from.at() + reviewed.scope_from, scopes[3].at());
        const std::vector<Request> requests{{&three, by_root.at()}, {&three, by_from.at()}};
        std::tie(runs, got) = runs_of(requests);
        check(runs == 6 && got == engine_answers(requests), "hooked: one scope linked in two different places gives two scopes");
        // Two scopes that share one link and differ in another are two scopes.
        Scope first_pair, second_pair;
        put(first_pair.at() + reviewed.scope_root, scopes[3].at());
        put(first_pair.at() + reviewed.scope_previous, scopes[5].at());
        put(second_pair.at() + reviewed.scope_root, scopes[4].at());
        put(second_pair.at() + reviewed.scope_previous, scopes[5].at());
        const std::vector<Request> pairs{{&three, first_pair.at()}, {&three, second_pair.at()}};
        std::tie(runs, got) = runs_of(pairs);
        check(runs == 6 && got == engine_answers(pairs) && got[0] != got[1], "hooked: scopes that differ in one of two links are told apart");
        // Many scopes that differ only in the scope their last link points to: the whole key is compared, so none of
        // them is taken for another, however the memory places them.
        const std::size_t crowd = 1500;
        std::vector<Scope> targets(crowd), holders(crowd);
        std::vector<Request> many;
        for (std::size_t i = 0; i < crowd; ++i) {
            put(targets[i].at() + reviewed.scope_identity + reviewed.scope_identity_size - 8, static_cast<std::uint64_t>(i + 1));
            put(holders[i].at() + reviewed.scope_previous, targets[i].at());
            many.push_back({&one, holders[i].at()});
        }
        std::tie(runs, got) = runs_of(many);
        check(runs == static_cast<long>(crowd) && got == engine_answers(many), "hooked: scopes that differ only at the end of the key are told apart");
        // A linked scope whose identity is all zero is still a link.
        Scope blank, links_blank, links_nothing;
        std::memset(blank.at() + reviewed.scope_identity, 0, reviewed.scope_identity_size);
        put(links_blank.at() + reviewed.scope_from, blank.at());
        const std::vector<Request> zero{{&three, links_nothing.at()}, {&three, links_blank.at()}};
        std::tie(runs, got) = runs_of(zero);
        check(runs == 6 && got == engine_answers(zero) && got[0] != got[1], "hooked: a link to a scope without identity is told from no link");
    }

    // Scopes the cache leaves to the engine: saved targets, parameters, a foreign object, a foreign link.
    const smt::AiWeightCounts kept = smt::ai_weight_counts();
    {
        Scope targeted;
        std::uint64_t target_data = 5;
        put(targeted.at() + reviewed.scope_targets, &target_data);
        std::vector<Request> requests{{&one, targeted.at()}, {&one, targeted.at()}};
        std::tie(runs, got) = runs_of(requests);
        check(runs == 2 && got == engine_answers(requests), "hooked: a scope with saved targets is evaluated every time");
        Scope with_parameters;
        put(with_parameters.at() + reviewed.scope_parameter_count, std::int32_t{2});
        requests = {{&one, with_parameters.at()}, {&one, with_parameters.at()}};
        std::tie(runs, got) = runs_of(requests);
        check(runs == 2 && got == engine_answers(requests), "hooked: a scope with parameters is evaluated every time");
        Scope foreign;
        put(foreign.at(), static_cast<const void*>(modifier_table));
        requests = {{&one, foreign.at()}, {&one, foreign.at()}};
        std::tie(runs, got) = runs_of(requests);
        check(runs == 2 && got == engine_answers(requests), "hooked: an object that is not a plain scope is evaluated every time");
        Scope links_foreign;
        put(links_foreign.at() + reviewed.scope_previous, foreign.at());
        requests = {{&one, links_foreign.at()}, {&one, links_foreign.at()}};
        std::tie(runs, got) = runs_of(requests);
        check(runs == 2 && got == engine_answers(requests), "hooked: a scope that links to a foreign object is evaluated every time");
        Weight bare;  // no modifier: the engine never looks at the scope
        bare.bind(77);
        requests = {{&bare, nullptr}, {&bare, nullptr}};
        std::tie(runs, got) = runs_of(requests);
        check(runs == 0 && got == std::vector<std::uint64_t>{77, 77}, "hooked: an evaluation without a scope is the engine's");
    }
    counts = smt::ai_weight_counts();
    check(counts.passed - kept.passed == 10 && counts.remembered == kept.remembered && counts.evaluated == kept.evaluated,
          "hooked: the evaluations left to the engine are counted, and nothing of them is kept");

    // A weight whose modifier asks for another weight: both are kept, and both answers are the engine's.
    std::tie(runs, got) = runs_of({{&weights[7], s1}, {&weights[2], s1}, {&weights[7], s1}});
    check(runs == static_cast<long>(weights[7].modifiers.size()) + 3 &&
          got == engine_answers({{&weights[7], s1}, {&weights[2], s1}, {&weights[7], s1}}),
          "hooked: a weight evaluated inside another weight is remembered too");
    // Nested weights whose keys share a set of the memory. Each pair is asked in its own update, so every set starts
    // with no entry of the update; eight pairs per set make it near certain that some pairs share one (a key holds the
    // weight's address, so which pairs do changes from run to run). Both weights of every pair are kept.
    {
        const std::size_t pairs = 8 * smt::ai_weight_sets;
        std::mt19937_64 pair_random(20261206);
        std::vector<Weight> inner(pairs), outer(pairs);
        for (std::size_t i = 0; i < pairs; ++i) {
            inner[i].modifiers.push_back({modifier_table, pair_random(), nullptr});
            inner[i].bind(pair_random());
            outer[i].modifiers.push_back({modifier_table, pair_random(), &inner[i]});
            outer[i].bind(pair_random());
        }
        std::size_t lost = 0;
        for (std::size_t i = 0; i < pairs; ++i) {
            const std::vector<Request> asked{{&outer[i], s1}, {&inner[i], s1}, {&outer[i], s1}};
            std::tie(runs, got) = runs_of(asked);
            check(got == engine_answers(asked), "hooked: every nested pair's answers are the engine's");
            lost += runs != 2;
        }
        check(lost == 0, "hooked: a weight evaluated inside another weight is kept when both share a set of the memory");
    }
    // An update that starts inside an update shares its memory and leaves it open.
    nested_updates = 1;
    std::tie(runs, got) = runs_of({{&three, s0}, {&three, s0}});
    check(runs == 3 && got.size() == 5 && got[0] == got[4], "hooked: an update inside an update keeps the outer update's memory");

    // ---- The differential run: random updates against the engine's answers ----
    const int rounds = 3000;
    long asked = 0, modifier_calls = 0, engine_calls = 0;
    for (int round = 0; round < rounds; ++round) {
        world = random();
        std::vector<Request> requests;
        const std::size_t distinct_weights = 1 + random() % weight_count, distinct_scopes = 1 + random() % 8;
        for (std::size_t n = 1 + random() % 400; n; --n)
            requests.push_back({&weights[random() % distinct_weights], scopes[random() % distinct_scopes].at()});
        if (round % 7 == 0) put(scopes[random() % scope_count].at() + reviewed.scope_from, scopes[random() % scope_count].at());
        const long engine_before = modifier_runs;
        const std::vector<std::uint64_t> expected = engine_answers(requests);
        engine_calls += modifier_runs - engine_before;
        std::tie(runs, got) = runs_of(requests);
        if (got != expected) { std::fprintf(stderr, "FAIL: differential round %d: an answer differs from the engine's\n", round); return 1; }
        asked += static_cast<long>(requests.size());
        modifier_calls += runs;
    }
    check(modifier_calls * 2 < engine_calls, "the differential run remembers most repeats");

    // ---- Two threads, each with its own world and its own memory ----
    {
        bool agree[2] = {true, true};
        std::vector<std::thread> threads;
        for (int t = 0; t < 2; ++t)
            threads.emplace_back([&, t] {
                std::vector<unsigned char> own_ai(ai_size);
                own_ai[ai_active] = 1; own_ai[ai_enabled] = 1;
                std::mt19937_64 own(1000 + static_cast<unsigned>(t));
                for (int i = 0; i < 400; ++i) {
                    world = own();
                    std::vector<Request> requests;
                    for (int n = 0; n < 30; ++n) requests.push_back({&weights[own() % 6], scopes[own() % 10].at()});
                    std::vector<std::uint64_t> expected, mine;
                    for (const Request& request : requests) {
                        std::uint64_t out = 0;
                        smt::original_weight_factor(request.weight->block, &out, request.scope);
                        expected.push_back(out);
                    }
                    script = &requests; answers = &mine; current_ai = own_ai.data();
                    country_update(own_ai.data());
                    agree[t] &= mine == expected;
                }
            });
        for (auto& thread : threads) thread.join();
        check(agree[0] && agree[1], "two threads, each in its own update and world, get the engine's answers");
    }

    // ---- Restored ----
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    world = 9;
    std::tie(runs, got) = runs_of({{&three, s0}, {&three, s0}});
    check(runs == 6, "restored: every evaluation runs every modifier again");
    counts = smt::ai_weight_counts();
    std::printf("ai_weight_cache_test: the engine's weight routine, country AI update and scope constructor on %s; %d updates with %ld "
                "evaluations equal the engine's, %ld modifier runs instead of %ld; every identity byte and link, saved targets, "
                "parameters, foreign objects, nested weights and updates, two threads and restore pass; %llu remembered, %llu "
                "evaluated, %llu passed on; %d fingerprint refusals\n",
                argv[1], rounds, asked, modifier_calls, engine_calls, static_cast<unsigned long long>(counts.remembered),
                static_cast<unsigned long long>(counts.evaluated), static_cast<unsigned long long>(counts.passed), refused);
    return 0;
}
