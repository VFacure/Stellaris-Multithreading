// Features rule_cache and opinion_cache: the engine's game rule evaluator, its country AI update and its scope
// constructor, extracted from the installed executable, and a stand-in opinion routine. The country update runs a test
// planner that asks game rules and opinions, as the AI's ministers do. Plain, every question is computed. With the
// production hooks installed through MinHook, a repeat inside one country update is answered from memory, and every
// answer still equals the engine's: for another rule, scope or pair of countries, when a reason is asked, for scopes
// without a key, after the update ends, and on another thread. Outside a country update nothing is remembered.
// Usage: ai_update_caches_test.exe <build-id> <ai_update_caches.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "ai_update_caches.hpp"
#include "ai_weight_cache.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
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
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTAUC01", 8) && std::fread(&routines, 4, 1, input) == 1 && routines == 4,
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
// Fields of the engine's own routines that the hooks do not read. They are in the fixture's instructions.
constexpr std::size_t rule_trigger = 0x8, rule_evaluate_slot = 0x10;
constexpr std::size_t ai_active = 0x378, ai_enabled = 0x379, country_owner = 0x2ee8, owner_flags = 0xc4, country_slot = 0x38;
constexpr std::size_t scope_size = 0x200, ai_size = 0x600, country_size = 0x3600;
// A tooltip mode for which the evaluator builds no tooltip whatever the answer: the instructions build one for modes
// 0 (rule fails), 1 (rule holds) and 2.
constexpr std::uint8_t quiet_mode = 3;

static smt::GameRuleEvaluate volatile game_rule = nullptr;     // called through volatile pointers: each call goes to
static smt::CountryAiUpdate volatile country_update = nullptr;  // the routine's entry, where the hook sits
static void (*construct_scope)(void* scope) = nullptr;

// What the triggers and the opinion read beside their arguments: it stands for the game state.
static thread_local std::uint64_t world = 1;
static std::atomic<long> trigger_runs{0}, opinion_runs{0};

static std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
    a ^= b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2);
    return a * 0xff51afd7ed558ccdull;
}
static std::uint64_t identity_of(const unsigned char* scope) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < scope_layout->scope_identity_size; ++i) value = mix(value, scope[scope_layout->scope_identity + i]);
    return value;
}
// A game rule: its index, then the trigger object the evaluator asks.
struct Rule {
    std::int32_t index = 0;
    std::int32_t pad = 0;
    const void* trigger_table = nullptr;
    std::uint64_t seed = 0;
    Rule* nested = nullptr;  // a trigger that asks another rule with the same scope
};
static bool trigger_holds(void* trigger, unsigned char* scope) {
    ++trigger_runs;
    auto* rule = reinterpret_cast<Rule*>(static_cast<unsigned char*>(trigger) - rule_trigger);
    std::uint64_t value = mix(rule->seed, world);
    value = mix(value, identity_of(scope));
    for (const std::size_t link : {scope_layout->scope_root, scope_layout->scope_from, scope_layout->scope_previous}) {
        const auto* linked = get<const unsigned char*>(scope + link);
        value = mix(value, linked && linked != scope ? 1 + identity_of(linked) : 0);
    }
    const auto* targets = get<const std::uint64_t*>(scope + scope_layout->scope_targets);
    value = mix(value, targets ? *targets : 0);
    value = mix(value, static_cast<std::uint64_t>(get<std::int32_t>(scope + scope_layout->scope_parameter_count)));
    if (rule->nested) value = mix(value, game_rule(rule->nested, scope, nullptr, quiet_mode, 0) ? 3 : 5);
    return (value >> 17) & 1;
}
static const void* trigger_table[12] = {};
static_assert(offsetof(Rule, trigger_table) == rule_trigger, "the trigger object sits where the evaluator reads it");

// The opinion routine: a stand-in behind the production hook. With a reason it also writes the reason.
static volatile std::uint64_t opinion_salt = 0x1234;
__attribute__((noinline)) static std::int32_t opinion_of(const void* country, const void* other, void* reason) {
    ++opinion_runs;
    if (reason) *static_cast<std::uint64_t*>(reason) = 0xabcd;
    asm volatile("");
    return static_cast<std::int32_t>(mix(mix(mix(opinion_salt, world), reinterpret_cast<std::uintptr_t>(country)), reinterpret_cast<std::uintptr_t>(other)) % 2001) - 1000;
}
static const smt::CountryOpinion volatile opinion = &opinion_of;

struct Scope {
    std::unique_ptr<unsigned char[]> block{new unsigned char[scope_size]()};
    Scope() { construct_scope(block.get()); }
    unsigned char* at() { return block.get(); }
};

// ---- The country AI update and the planner it jumps to ----
struct Request {
    Rule* rule;            // a game rule question, or null for an opinion question
    unsigned char* scope;
    const void* country;
    const void* other;
    bool with_reason;
    bool tooltip = false;  // a rule question that asks for its tooltip: with a reason, in a mode that builds one
};
// The evaluator's tooltip path: where it starts the reason text, and what it appends.
static thread_local void* tooltip_reason = nullptr;
static void tooltip_begin(void* reason, int) { tooltip_reason = reason; }
static void tooltip_append(void*, const void*, std::uint64_t) {}
static void tooltip_end(void*) {}
static unsigned char tooltip_text[0x40] = {};
static void* trigger_tooltip(void*, void*, void*, int) { return tooltip_text; }
constexpr std::uint8_t tooltip_mode = 2;
static std::int64_t answer_of(const Request& request) {
    std::uint64_t reason = 0;
    if (request.rule && request.tooltip) {
        tooltip_reason = nullptr;
        const bool holds = game_rule(request.rule, request.scope, &reason, tooltip_mode, 1);
        check(tooltip_reason == &reason, "a rule asked for its tooltip gets the caller's reason text");
        return holds ? 1 : 0;
    }
    if (request.rule) return game_rule(request.rule, request.scope, request.with_reason ? &reason : nullptr, quiet_mode, 1) ? 1 : 0;
    const std::int32_t value = opinion(request.country, request.other, request.with_reason ? &reason : nullptr);
    check(!request.with_reason || reason == 0xabcd, "an opinion asked with a reason writes the reason");
    return value;
}
static thread_local const std::vector<Request>* script = nullptr;
static thread_local std::vector<std::int64_t>* answers = nullptr;
static std::uintptr_t planner(void*) {
    for (const Request& request : *script) answers->push_back(answer_of(request));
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
    check(build && (build->features & smt::rule_cache) && (build->features & smt::opinion_cache) && (build->features & smt::ai_weight_cache),
          "named build offers the rule cache, the opinion cache and the AI weight cache");
    const smt::AiUpdateCachesLayout& reviewed = build->ai_update_caches;
    scope_layout = &build->ai_weight_cache;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const Extracted& rule_code = fixture[0];
    const Extracted& opinion_code = fixture[1];
    const Extracted& update_code = fixture[2];
    const Extracted& scope_code = fixture[3];
    check(rule_code.rva == reviewed.game_rule.rva && smt::routine_matches(reviewed.game_rule, rule_code.code.data(), rule_code.code.size()) &&
          opinion_code.rva == reviewed.country_opinion.rva &&
          smt::routine_matches(reviewed.country_opinion, opinion_code.code.data(), opinion_code.code.size()) &&
          update_code.rva == scope_layout->country_update.rva && scope_code.rva == scope_layout->scope_constructor.rva,
          "each fixture routine is the build's");

    // ---- Fingerprints through the production checks ----
    int refused = 0;
    {
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(image, "image");
        smt::BuildAdapter local = *build;
        std::memcpy(image + 0x100, rule_code.code.data(), rule_code.code.size());
        std::memcpy(image + 0x1000, opinion_code.code.data(), opinion_code.code.size());
        local.ai_update_caches.game_rule.rva = 0x100;
        local.ai_update_caches.country_opinion.rva = 0x1000;
        check(smt::rule_cache_routine_matches(image, local) && smt::opinion_cache_routine_matches(image, local), "the reviewed routines are accepted");
        image[0x100 + rule_code.code.size() / 2] ^= 0x01;
        check(!smt::rule_cache_routine_matches(image, local) && smt::opinion_cache_routine_matches(image, local),
              "a changed rule evaluator is refused, and only by its own feature"); ++refused;
        image[0x100 + rule_code.code.size() / 2] ^= 0x01;
        image[0x1000 + opinion_code.code.size() / 2] ^= 0x01;
        check(smt::rule_cache_routine_matches(image, local) && !smt::opinion_cache_routine_matches(image, local),
              "a changed opinion routine is refused, and only by its own feature"); ++refused;
        smt::BuildAdapter empty = local;
        empty.ai_update_caches.game_rule.size = 0;
        empty.ai_update_caches.country_opinion.size = 0;
        check(!smt::rule_cache_routine_matches(image, empty) && !smt::opinion_cache_routine_matches(image, empty), "a build without the routines is refused");
        refused += 2;
        VirtualFree(image, 0, MEM_RELEASE);
    }

    // ---- The engine routines ----
    relocated::Routine rule_space, update_space, scope_space;
    // The rule evaluator: the script profiler flag stays clear, so nothing it calls beside the trigger is reached.
    // Its tooltip path: begin the reason text, append the trigger's tooltip, end. The three calls are the last three
    // before the profiler's own.
    {
        std::vector<std::uint64_t> targets;
        for (const auto& e : rule_code.externals) if (e.kind == 0) targets.push_back(e.target);
        check(targets.size() >= 4, "the rule evaluator's tooltip calls");
        rule_space.bind(targets[targets.size() - 4], reinterpret_cast<const void*>(&tooltip_begin));
        rule_space.bind(targets[targets.size() - 3], reinterpret_cast<const void*>(&tooltip_append));
        rule_space.bind(targets[targets.size() - 2], reinterpret_cast<const void*>(&tooltip_end));
    }
    unsigned char* rule_entry = rule_space.load(rule_code.code.data(), rule_code.code.size(), rule_code.rva, rule_code.externals);
    game_rule = reinterpret_cast<smt::GameRuleEvaluate>(rule_entry);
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
    trigger_table[rule_evaluate_slot / 8] = reinterpret_cast<const void*>(&trigger_holds);
    trigger_table[0x50 / 8] = reinterpret_cast<const void*>(&trigger_tooltip);  // the virtual the tooltip path asks

    // The scope key comes from the AI weight cache's layout: its scope table is the constructor's stand-in here.
    smt::AiWeightLayout bound = *scope_layout;
    bound.scope_table_rva = reinterpret_cast<std::uintptr_t>(scope_space.data(scope_table_target)) - reinterpret_cast<std::uintptr_t>(rule_entry);
    smt::configure_ai_weight_cache(rule_entry, bound);

    // ---- The world of the test ----
    std::mt19937_64 random(20261126);
    const std::size_t rule_count = 10, scope_count = 24, country_count = 12;
    std::vector<Rule> rules(rule_count);
    for (std::size_t i = 0; i < rule_count; ++i) rules[i] = {static_cast<std::int32_t>(i), 0, trigger_table, random(), nullptr};
    rules[6].nested = &rules[1];
    std::vector<Scope> scopes(scope_count);
    for (std::size_t i = 0; i < scope_count; ++i)
        for (std::size_t b = 0; b < scope_layout->scope_identity_size; ++b)
            scopes[i].at()[scope_layout->scope_identity + b] = static_cast<unsigned char>(random());
    std::vector<std::vector<unsigned char>> countries(country_count, std::vector<unsigned char>(64));
    const auto rule_question = [&](std::size_t rule, std::size_t scope, bool with_reason = false) {
        return Request{&rules[rule], scopes[scope].at(), nullptr, nullptr, with_reason};
    };
    const auto opinion_question = [&](std::size_t a, std::size_t b, bool with_reason = false) {
        return Request{nullptr, nullptr, countries[a].data(), countries[b].data(), with_reason};
    };
    struct Result { long triggers, opinions; std::vector<std::int64_t> got; };
    const auto update = [&](const std::vector<Request>& requests) {
        Result result{trigger_runs, opinion_runs, {}};
        script = &requests; answers = &result.got;
        check(country_update(ai.data()) == 0x51, "the country update returns the planner's value");
        script = nullptr; answers = nullptr;
        result.triggers = trigger_runs - result.triggers;
        result.opinions = opinion_runs - result.opinions;
        return result;
    };
    // The engine's answers: the same questions asked through the routines behind the hooks.
    const auto engine_answers = [&](const std::vector<Request>& requests) {
        std::vector<std::int64_t> expected;
        for (const Request& request : requests) {
            std::uint64_t reason = 0;
            if (request.rule && request.tooltip) expected.push_back(smt::original_game_rule(request.rule, request.scope, &reason, tooltip_mode, 1) ? 1 : 0);
            else if (request.rule) expected.push_back(smt::original_game_rule(request.rule, request.scope, request.with_reason ? &reason : nullptr, quiet_mode, 1) ? 1 : 0);
            else expected.push_back(smt::original_country_opinion(request.country, request.other, request.with_reason ? &reason : nullptr));
        }
        return expected;
    };

    // ---- Plain: every question is computed ----
    Result r = update({rule_question(0, 0), rule_question(0, 0), opinion_question(1, 2), opinion_question(1, 2)});
    check(r.triggers == 2 && r.opinions == 2 && r.got[0] == r.got[1] && r.got[2] == r.got[3] && (r.got[0] == 0 || r.got[0] == 1),
          "plain: two equal rule questions and two equal opinion questions are each computed twice");
    const std::vector<std::int64_t> plain = r.got;

    // ---- Hooked ----
    void* const opinion_target = reinterpret_cast<void*>(&opinion_of);
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(rule_entry, reinterpret_cast<void*>(&smt::game_rule_entry), reinterpret_cast<void**>(&smt::original_game_rule)) == MH_OK &&
          MH_CreateHook(opinion_target, reinterpret_cast<void*>(&smt::country_opinion_entry), reinterpret_cast<void**>(&smt::original_country_opinion)) == MH_OK &&
          MH_CreateHook(update_entry, reinterpret_cast<void*>(&smt::country_ai_update_entry), reinterpret_cast<void**>(&smt::original_country_ai_update)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on the rule evaluator, the opinion routine and the country AI update");
    smt::AiUpdateCacheCounts counts = smt::ai_update_cache_counts();
    check(counts.rules_remembered + counts.rules_evaluated + counts.rules_passed + counts.opinions_remembered + counts.opinions_evaluated +
          counts.opinions_passed == 0, "nothing counted before the first hooked call");

    long triggers = trigger_runs, asked_opinions = opinion_runs;
    check(answer_of(rule_question(0, 0)) == plain[0] && answer_of(rule_question(0, 0)) == plain[0] &&
          answer_of(opinion_question(1, 2)) == plain[2] && answer_of(opinion_question(1, 2)) == plain[2] &&
          trigger_runs - triggers == 2 && opinion_runs - asked_opinions == 2, "hooked: outside a country update every question is computed");
    counts = smt::ai_update_cache_counts();
    check(counts.rules_remembered + counts.rules_evaluated + counts.rules_passed + counts.opinions_remembered + counts.opinions_evaluated +
          counts.opinions_passed == 0, "hooked: nothing is counted outside an update");

    std::vector<Request> requests{rule_question(0, 0), rule_question(0, 0), rule_question(1, 0), rule_question(0, 1), rule_question(0, 0),
                                  opinion_question(1, 2), opinion_question(1, 2), opinion_question(2, 1), opinion_question(1, 3), opinion_question(1, 2)};
    r = update(requests);
    check(r.triggers == 3 && r.opinions == 3 && r.got == engine_answers(requests),
          "hooked: inside an update a repeat is not computed, another rule, scope or pair is, and every answer is the engine's");
    counts = smt::ai_update_cache_counts();
    check(counts.rules_remembered == 2 && counts.rules_evaluated == 3 && counts.rules_passed == 0 && counts.opinions_remembered == 2 &&
          counts.opinions_evaluated == 3 && counts.opinions_passed == 0, "hooked: the update's questions are counted");

    // The memory ends with the update.
    world = 2;
    requests = {rule_question(0, 0), rule_question(0, 0), opinion_question(1, 2), opinion_question(1, 2)};
    r = update(requests);
    check(r.triggers == 1 && r.opinions == 1 && r.got == engine_answers(requests), "hooked: the next update computes again, in the new world");

    // A question with a reason is the engine's every time, and what it computed is not kept.
    requests = {rule_question(2, 2, true), rule_question(2, 2, true), rule_question(2, 2), rule_question(2, 2),
                opinion_question(4, 5, true), opinion_question(4, 5, true), opinion_question(4, 5), opinion_question(4, 5)};
    const smt::AiUpdateCacheCounts kept = smt::ai_update_cache_counts();
    r = update(requests);
    counts = smt::ai_update_cache_counts();
    check(r.triggers == 3 && r.opinions == 3 && r.got == engine_answers(requests) && counts.rules_passed - kept.rules_passed == 2 &&
          counts.opinions_passed - kept.opinions_passed == 2 && counts.rules_remembered - kept.rules_remembered == 1 &&
          counts.opinions_remembered - kept.opinions_remembered == 1,
          "hooked: a question with a reason is computed every time and not kept; the same question without one is kept");

    // A scope without a key (saved targets, parameters, a foreign object) is evaluated every time.
    {
        Scope targeted, with_parameters, foreign;
        std::uint64_t target_data = 5;
        put(targeted.at() + scope_layout->scope_targets, &target_data);
        put(with_parameters.at() + scope_layout->scope_parameter_count, std::int32_t{2});
        put(foreign.at(), static_cast<const void*>(trigger_table));
        requests.clear();
        for (Scope* scope : {&targeted, &with_parameters, &foreign})
            for (int twice = 0; twice < 2; ++twice) requests.push_back({&rules[0], scope->at(), nullptr, nullptr, false});
        const smt::AiUpdateCacheCounts before = smt::ai_update_cache_counts();
        r = update(requests);
        counts = smt::ai_update_cache_counts();
        check(r.triggers == 6 && r.got == engine_answers(requests) && counts.rules_passed - before.rules_passed == 6 &&
              counts.rules_evaluated == before.rules_evaluated, "hooked: a scope without a key is evaluated every time");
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
        for (unsigned char* scope : {scopes[0].at(), twin.at(), other.at(), linked.at()}) requests.push_back({&rules[3], scope, nullptr, nullptr, false});
        r = update(requests);
        check(r.triggers == 3 && r.got == engine_answers(requests) && r.got[0] == r.got[1],
              "hooked: a scope of the same identity is remembered; another identity and another link are evaluated");
    }
    // A rule whose trigger asks another rule: both are kept.
    requests = {rule_question(6, 4), rule_question(1, 4), rule_question(6, 4)};
    r = update(requests);
    check(r.triggers == 2 && r.got == engine_answers(requests), "hooked: a rule asked inside another rule is remembered too");
    // More pairs of countries than the opinion memory holds entries for one place: no pair is taken for another.
    {
        std::vector<std::vector<unsigned char>> crowd(120, std::vector<unsigned char>(8));
        requests.clear();
        for (std::size_t a = 0; a < crowd.size(); ++a)
            for (std::size_t b = 0; b < 30; ++b) requests.push_back({nullptr, nullptr, crowd[a].data(), crowd[(a + b * 7 + 1) % crowd.size()].data(), false});
        const std::size_t once = requests.size();
        for (std::size_t i = 0; i < once; ++i) requests.push_back(requests[i]);
        r = update(requests);
        check(r.got == engine_answers(requests) && r.opinions >= static_cast<long>(once) && r.opinions < static_cast<long>(2 * once),
              "hooked: more pairs than one place holds are each answered with their own opinion");
    }
    // A rule asked for its tooltip inside an update: the engine builds it, with the caller's reason text.
    requests = {rule_question(4, 5), {&rules[4], scopes[5].at(), nullptr, nullptr, true, true}, {&rules[4], scopes[5].at(), nullptr, nullptr, true, true}};
    r = update(requests);
    check(r.triggers == 3 && r.got == engine_answers(requests), "hooked: a rule asked for its tooltip is the engine's every time");
    // Every pair of countries in both orders, one right after the other: an opinion is never answered with the
    // opinion the other way round, wherever the memory keeps it.
    {
        std::vector<std::vector<unsigned char>> crowd(150, std::vector<unsigned char>(8));
        requests.clear();
        for (std::size_t a = 0; a < crowd.size(); ++a)
            for (std::size_t b = a + 1; b < crowd.size(); ++b) {
                requests.push_back({nullptr, nullptr, crowd[a].data(), crowd[b].data(), false});
                requests.push_back({nullptr, nullptr, crowd[b].data(), crowd[a].data(), false});
            }
        r = update(requests);
        check(r.got == engine_answers(requests) && r.opinions == static_cast<long>(requests.size()),
              "hooked: an opinion and the opinion the other way round are two opinions");
    }
    // Many scopes that differ only at the end of the key.
    {
        const std::size_t crowd = 1200;
        std::vector<Scope> targets(crowd), holders(crowd);
        requests.clear();
        for (std::size_t i = 0; i < crowd; ++i) {
            put(targets[i].at() + scope_layout->scope_identity + scope_layout->scope_identity_size - 8, static_cast<std::uint64_t>(i + 1));
            put(holders[i].at() + scope_layout->scope_previous, targets[i].at());
            requests.push_back({&rules[0], holders[i].at(), nullptr, nullptr, false});
        }
        r = update(requests);
        check(r.triggers == static_cast<long>(crowd) && r.got == engine_answers(requests), "hooked: scopes that differ only at the end of the key are told apart");
    }

    // ---- The differential run: random updates against the engine's answers ----
    const int rounds = 3000;
    long asked = 0, computed = 0, engine_computed = 0;
    for (int round = 0; round < rounds; ++round) {
        world = random();
        requests.clear();
        const std::size_t distinct_rules = 1 + random() % rule_count, distinct_scopes = 1 + random() % 6, distinct_countries = 2 + random() % 5;
        for (std::size_t n = 1 + random() % 300; n; --n) {
            const bool with_reason = random() % 16 == 0;
            if (random() % 2) requests.push_back(rule_question(random() % distinct_rules, random() % distinct_scopes, with_reason));
            else requests.push_back(opinion_question(random() % distinct_countries, random() % distinct_countries, with_reason));
        }
        const long before = trigger_runs + opinion_runs;
        const std::vector<std::int64_t> expected = engine_answers(requests);
        engine_computed += trigger_runs + opinion_runs - before;
        r = update(requests);
        if (r.got != expected) { std::fprintf(stderr, "FAIL: differential round %d: an answer differs from the engine's\n", round); return 1; }
        asked += static_cast<long>(requests.size());
        computed += r.triggers + r.opinions;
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
                    for (int n = 0; n < 30; ++n)
                        mine.push_back(own() % 2 ? rule_question(own() % 5, own() % 5) : opinion_question(own() % 4, own() % 4));
                    const std::vector<std::int64_t> expected = engine_answers(mine);
                    std::vector<std::int64_t> got;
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
    r = update({rule_question(0, 0), rule_question(0, 0), opinion_question(1, 2), opinion_question(1, 2)});
    check(r.triggers == 2 && r.opinions == 2, "restored: every question is computed again");
    counts = smt::ai_update_cache_counts();
    std::printf("ai_update_caches_test: the engine's game rule evaluator, country AI update and scope constructor on %s; %d updates with "
                "%ld questions equal the engine's, %ld computed instead of %ld; reasons, scopes without a key, nested rules, crowded "
                "memories, the next update, two threads and restore pass; rules %llu remembered, %llu evaluated, %llu passed on; "
                "opinions %llu, %llu, %llu; %d fingerprint refusals\n",
                argv[1], rounds, asked, computed, engine_computed, static_cast<unsigned long long>(counts.rules_remembered),
                static_cast<unsigned long long>(counts.rules_evaluated), static_cast<unsigned long long>(counts.rules_passed),
                static_cast<unsigned long long>(counts.opinions_remembered), static_cast<unsigned long long>(counts.opinions_evaluated),
                static_cast<unsigned long long>(counts.opinions_passed), refused);
    return 0;
}
