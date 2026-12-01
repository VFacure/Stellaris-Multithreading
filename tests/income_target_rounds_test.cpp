// Feature income_target_rounds (bit 2^30): the engine's CAIEconomicPlan::CalculateIncomeTarget, extracted from the
// installed executable, runs here twice over the same fake plan trees: plainly, and with the production hook between
// it and a stand-in CalcScalingSubplans (the hook's return-site check pointed at the relocated loop). The engine's own
// instructions do the rounds, the recursion into subplans and the optional subplans scaled by the round count.
//
// Checked: every resulting table is the engine's plain result, byte for byte, while the hooked run asks for the scaling
// subplans twice per loop instead of once per round; loops that end at once, after one round or after two, loops where
// no resource grows, negative targets, falling and flat resources, a total that would overflow (the hook must leave
// those to the engine, including a falling total that wraps to positive and ends the engine's loop early), and scaling subplans with loops of their own (nested). A billion-round loop finishes with the
// arithmetic answer. Two threads running at once keep their own loops. A caller that is not the loop passes through.
// Usage: income_target_rounds_test.exe <build-id> <income_target_rounds.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "income_target_rounds.hpp"
#include "relocated_routine.hpp"
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const std::string& message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message.c_str()); std::exit(1); }
}

// ---- the engine world CalculateIncomeTarget touches (4.6.0) --------------------------------------------------------
// A resource table: {inner* at +0; inner = {int64* data +0, int capacity +8, int count +0xc, allocator* +0x10}}, the
// inner block sitting right after the pointer. 0x2d1060(inner, 0, int64* source, int count) fills it from the plan's
// own income (plan+0x88 data, +0x94 count). The allocator global 0x2ac2f40 frees a table's data through its vtable
// +0x10. A subplan list: {allocator +0, plan** data +8, int count +0x14, inline storage +0x18}; the four list builders
// (mandatory 0xc5d3a0, scaling 0xc5ccb0, then 0xc5d150 and the optional 0xc5cf00) fill it and 0x21da1ac frees its data.
const std::uint64_t rva_calculate = P(0xc5c090), rva_fill = P(0x2d1060), rva_mandatory = P(0xc5d3a0), rva_scaling = P(0xc5ccb0),
                        rva_after = P(0xc5d150), rva_optional = P(0xc5cf00), rva_free = P(0x21da1ac), rva_allocator = P(0x2ac2f40),
                        rva_return_site = P(0xc5c249);

struct Plan {
    alignas(16) unsigned char bytes[0x100] = {};
    std::vector<std::int64_t> income;
    std::vector<Plan*> mandatory, scaling, after, optional;
    void bind_income() {
        std::int64_t* data = income.data();
        const int count = static_cast<int>(income.size());
        std::memcpy(bytes + 0x88, &data, 8);
        std::memcpy(bytes + 0x94, &count, 4);
    }
};
static thread_local long scaling_calls = 0, root_calls = 0;  // every scaling request; the root plan's own
static thread_local void* counted_root = nullptr;

static void fill(unsigned char* inner, int, const std::int64_t* source, int count) {
    auto* data = static_cast<std::int64_t*>(std::malloc(sizeof(std::int64_t) * (count ? count : 1)));
    if (count) std::memcpy(data, source, sizeof(std::int64_t) * count);
    std::memcpy(inner, &data, 8);
    std::memcpy(inner + 8, &count, 4);
    std::memcpy(inner + 0xc, &count, 4);
}
static void allocator_free(void*, void* data) { std::free(data); }
static void* allocator_vtable[4] = {nullptr, nullptr, reinterpret_cast<void*>(&allocator_free), nullptr};
static void list_free(void* data) { std::free(data); }
static void* build_list(const std::vector<Plan*>& plans, unsigned char* list) {
    void* data = list + 0x18;
    if (!plans.empty()) {
        data = std::malloc(sizeof(Plan*) * plans.size());
        for (std::size_t i = 0; i < plans.size(); ++i) {
            auto* bytes = plans[i]->bytes;
            std::memcpy(static_cast<unsigned char*>(data) + 8 * i, &bytes, 8);
        }
    }
    const int count = static_cast<int>(plans.size());
    std::memcpy(list + 8, &data, 8);
    std::memcpy(list + 0x14, &count, 4);
    return list;
}
static Plan* plan_of(void* bytes) { return reinterpret_cast<Plan*>(bytes); }  // `bytes` is Plan's first member
static void* mandatory_list(void* plan, unsigned char* list, void*) { return build_list(plan_of(plan)->mandatory, list); }
static void* scaling_list(void* plan, unsigned char* list, void*) {
    ++scaling_calls;
    root_calls += plan == counted_root;
    return build_list(plan_of(plan)->scaling, list);
}
static void* after_list(void* plan, unsigned char* list, void*) { return build_list(plan_of(plan)->after, list); }
static void* optional_list(void* plan, unsigned char* list, void*) { return build_list(plan_of(plan)->optional, list); }

// A resource table the test owns (the target, and the caller's total).
struct Table {
    alignas(16) unsigned char bytes[0x20] = {};
    std::vector<std::int64_t> values;
    explicit Table(std::vector<std::int64_t> v = {}) : values(std::move(v)) {
        unsigned char* inner = bytes + 8;
        std::memcpy(bytes, &inner, 8);
        std::int64_t* data = values.data();
        const int count = static_cast<int>(values.size());
        std::memcpy(inner, &data, 8);
        std::memcpy(inner + 0xc, &count, 4);
    }
    std::vector<std::int64_t> read() const {
        const unsigned char* inner;
        std::memcpy(&inner, bytes, 8);
        std::int64_t* data;
        int count;
        std::memcpy(&data, inner, 8);
        std::memcpy(&count, inner + 0xc, 4);
        return std::vector<std::int64_t>(data, data + count);
    }
};

using Calculate = void* (*)(void* plan, void* out, void* scope, void* target, int flag);
struct Engine {
    relocated::Routine routine;
    Calculate calculate = nullptr;
    Engine(const std::vector<unsigned char>& code, const std::vector<relocated::External>& externals, bool hooked) {
        routine.bind(rva_fill, reinterpret_cast<const void*>(&fill));
        routine.bind(rva_mandatory, reinterpret_cast<const void*>(&mandatory_list));
        routine.bind(rva_scaling, hooked ? reinterpret_cast<const void*>(&smt_income_scaling_entry)
                                         : reinterpret_cast<const void*>(&scaling_list));
        routine.bind(rva_after, reinterpret_cast<const void*>(&after_list));
        routine.bind(rva_optional, reinterpret_cast<const void*>(&optional_list));
        routine.bind(rva_free, reinterpret_cast<const void*>(&list_free));
        void* vtable = allocator_vtable;
        std::memcpy(routine.data(rva_allocator), &vtable, 8);
        calculate = reinterpret_cast<Calculate>(routine.load(code.data(), code.size(), rva_calculate, externals));
        if (hooked) {
            smt::IncomeTargetLayout layout{};
            layout.return_site = rva_return_site;
            smt::configure_income_target_rounds(reinterpret_cast<unsigned char*>(calculate) - rva_calculate, layout);
        }
    }
    // The root's resulting table and how many times the scaling subplans were asked for: the root's own requests (its
    // rounds), or every request when all is set.
    std::pair<std::vector<std::int64_t>, long> run(bool all,Plan& root, const Table& target) {
        alignas(16) unsigned char out[0x40] = {};
        scaling_calls = 0;
        root_calls = 0;
        counted_root = root.bytes;
        calculate(root.bytes, out, nullptr, const_cast<unsigned char*>(target.bytes), 0);
        Table view;
        std::memcpy(view.bytes, out, sizeof(view.bytes));
        auto values = view.read();
        const unsigned char* inner = out + 8;
        void* data;
        std::memcpy(&data, inner, 8);
        std::free(data);
        return {values, all ? scaling_calls : root_calls};
    }
};

// One plan tree: a root with its own income, a few scaling subplans (some with loops of their own), an optional subplan
// the final count scales, and a "after" subplan.
struct Tree {
    std::vector<std::unique_ptr<Plan>> plans;
    Plan* add(std::vector<std::int64_t> income) {
        plans.push_back(std::make_unique<Plan>());
        plans.back()->income = std::move(income);
        plans.back()->bind_income();
        return plans.back().get();
    }
};

static std::string text(const std::vector<std::int64_t>& v) {
    std::string s = "[";
    for (auto x : v) s += std::to_string(x) + " ";
    return s + "]";
}

int main(int argc, char** argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: income_target_rounds_test <build-id> <income_target_rounds.bin>\n"); return 2; }
    const auto* build = smt::find_build_id(argv[1]);
    check(build && build->income_target_rounds.calculate.size, "the build offers income_target_rounds");
    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open fixture");
    char magic[8];
    std::uint32_t size = 0, count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && std::memcmp(magic, "SMTITR01", 8) == 0, "fixture magic");
    check(std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size == build->income_target_rounds.calculate.size,
          "fixture header");
    std::vector<unsigned char> code(size);
    check(std::fread(code.data(), 1, size, input) == size, "fixture bytes");
    check(smt::routine_matches(build->income_target_rounds.calculate, code.data(), code.size()), "the fixture is the reviewed routine");
    std::vector<relocated::External> externals;
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
              std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1, "external");
        externals.push_back(e);
    }
    std::fclose(input);
    smt_income_original_scaling = reinterpret_cast<void*>(&scaling_list);
    Engine plain(code, externals, false), hooked(code, externals, true);

    // The pure count against a brute-force loop of the engine's rule, on small random cases.
    std::mt19937_64 random(20261126);
    for (int trial = 0; trial < 20000; ++trial) {
        const int n = 1 + static_cast<int>(random() % 4);
        std::int64_t t0[4], r[4], target[4];
        for (int i = 0; i < n; ++i) {
            t0[i] = static_cast<std::int64_t>(random() % 61) - 30;
            r[i] = static_cast<std::int64_t>(random() % 13) - 4;
            target[i] = static_cast<std::int64_t>(random() % 401) - 100;
        }
        std::int64_t expected = -1;
        for (std::int64_t c = 0; c < 2000 && expected < 0; ++c)
            for (int i = 0; i < n; ++i) {
                const std::int64_t total = t0[i] + c * r[i];
                if ((target[i] >= 0 || total > 0) && target[i] < total) { expected = c; break; }
            }
        if (expected == 0 || expected == 1) continue;  // the loop ended before round 1: the hook is never asked
        const auto got = smt::income_target_count(t0, r, target, n, 1);
        check(got == expected, "count " + std::to_string(got) + " vs the engine's rule " + std::to_string(expected));
    }

    struct Case { const char* name; std::vector<std::int64_t> root, target; std::vector<std::vector<std::int64_t>> scaling;
                  bool nested; std::vector<std::int64_t> optional; long max_hooked_calls; };
    const std::int64_t big = INT64_MAX - 10;
    const Case cases[] = {
        {"one resource, 201 rounds", {0}, {1000}, {{5}}, false, {7}, 2},
        {"six resources, mixed signs", {10, -40, 0, 500, 3, 0}, {900, -5, 2000, 5000, 77, -1}, {{4, 1, 0, 0, -2, 0}, {3, 0, 7, -9, 0, 0}}, false,
         {1, 2, 3, 4, 5, 6}, 2},
        {"negative target passes when the total turns positive", {-300}, {-50}, {{2}}, false, {9}, 2},
        {"already past the target: no round", {1000}, {10}, {{5}}, false, {3}, 1},
        {"ends after one round", {0}, {4}, {{5}}, false, {3}, 2},
        {"ends after two rounds", {0}, {9}, {{5}}, false, {3}, 3},
        {"no resource grows: the round adds nothing", {0, 0}, {10, 10}, {{-3, 0}}, false, {1, 1}, 2},
        {"a falling resource and a growing one", {500, 0}, {600, 3000}, {{-7, 11}}, false, {2, 2}, 2},
        {"overflow on the way: left to the engine", {big, 0}, {INT64_MAX, 49}, {{3, 1}}, false, {0, 5}, 51},
        {"a falling total wraps positive: left to the engine", {INT64_MIN + 5, 0}, {0, 49}, {{-3, 1}}, false, {0, 5}, 3},
        {"nested scaling loops", {0, 0}, {300, 700}, {{2, 0}}, true, {1, 1}, 0},
    };
    for (const auto& c : cases) {
        auto make = [&](Tree& tree) {
            Plan* root = tree.add(c.root);
            for (const auto& income : c.scaling) {
                Plan* sub = tree.add(income);
                if (c.nested) sub->scaling.push_back(tree.add(std::vector<std::int64_t>(income.size(), 1)));
                root->scaling.push_back(sub);
            }
            root->optional.push_back(tree.add(c.optional));
            root->after.push_back(tree.add(std::vector<std::int64_t>(c.root.size(), 2)));
            return root;
        };
        Tree a, b;
        const Table target(c.target);
        const auto expected = plain.run(c.nested, *make(a), target);
        const auto got = hooked.run(c.nested, *make(b), target);
        check(got.first == expected.first, std::string(c.name) + ": hooked " + text(got.first) + " vs engine " + text(expected.first));
        if (c.max_hooked_calls) check(got.second <= c.max_hooked_calls, std::string(c.name) + ": " + std::to_string(got.second) + " scaling calls");
        else check(got.second < expected.second / 4, std::string(c.name) + ": nested loops shortened (" + std::to_string(got.second) + " vs " +
                                                     std::to_string(expected.second) + ")");
        std::printf("%-55s engine %7ld rounds asked, hooked %3ld; %s\n", c.name, expected.second, got.second, text(expected.first).c_str());
    }

    // Random trees against the engine, flat and nested.
    for (int trial = 0; trial < 60; ++trial) {
        const int n = 1 + static_cast<int>(random() % 5);
        std::vector<std::int64_t> root(n), target(n), optional(n);
        std::vector<std::vector<std::int64_t>> scaling(1 + random() % 3, std::vector<std::int64_t>(n));
        for (int i = 0; i < n; ++i) {
            root[i] = static_cast<std::int64_t>(random() % 200) - 100;
            target[i] = static_cast<std::int64_t>(random() % 4000) - 500;
            optional[i] = static_cast<std::int64_t>(random() % 50);
            for (auto& s : scaling) s[i] = static_cast<std::int64_t>(random() % 9) - 2;
        }
        scaling[0][0] = 1 + static_cast<std::int64_t>(random() % 5);  // something grows, so the engine's loop ends
        const bool nested = trial % 3 == 0;
        auto make = [&](Tree& tree) {
            Plan* r = tree.add(root);
            for (const auto& income : scaling) {
                Plan* sub = tree.add(income);
                if (nested) sub->scaling.push_back(tree.add(std::vector<std::int64_t>(n, 1)));
                r->scaling.push_back(sub);
            }
            r->optional.push_back(tree.add(optional));
            return r;
        };
        Tree a, b;
        const Table t(target);
        const auto expected = plain.run(false, *make(a), t);
        const auto got = hooked.run(false, *make(b), t);
        check(got.first == expected.first, "random tree " + std::to_string(trial) + ": hooked " + text(got.first) + " vs engine " + text(expected.first));
    }

    // A billion-round loop: two scaling calls and the arithmetic answer (the plain engine would take minutes).
    {
        Tree tree;
        Plan* root = tree.add({0, 100});
        root->scaling.push_back(tree.add({5, 0}));
        const Table target({5000000000, 1000});
        const auto got = hooked.run(false, *root, target);
        check(got.second == 2 && got.first[0] == 5000000005 && got.first[1] == 100,
              "a billion-round loop: " + std::to_string(got.second) + " calls, " + text(got.first));
        std::printf("a billion-round loop finished in %ld scaling calls\n", got.second);
    }

    // Two threads at once, each with its own loops, each matching the engine.
    {
        Tree a, b;
        Plan* ra = a.add({0}); ra->scaling.push_back(a.add({3})); ra->optional.push_back(a.add({1}));
        Plan* rb = b.add({0, 0}); Plan* sb = b.add({2, 1}); sb->scaling.push_back(b.add({1, 1})); rb->scaling.push_back(sb);
        const Table ta({3000}), tb({400, 900});
        const auto ea = plain.run(false, *ra, ta), eb = plain.run(false, *rb, tb);
        std::atomic<int> wrong{0};
        auto work = [&](Plan* root, const Table* target, std::vector<std::int64_t> expected) {
            for (int i = 0; i < 200; ++i) if (hooked.run(false, *root, *target).first != expected) ++wrong;
        };
        std::thread one(work, ra, &ta, ea.first), two(work, rb, &tb, eb.first);
        one.join();
        two.join();
        check(wrong == 0, "two threads keep their own loops");
    }

    // A caller that is not the loop passes straight through to the engine's routine.
    {
        Tree tree;
        Plan* plan = tree.add({1});
        plan->scaling.push_back(tree.add({1}));
        alignas(16) unsigned char list[0x40] = {};
        using Scaling = void* (*)(void*, unsigned char*, void*);
        const long before = scaling_calls;
        auto* answered = reinterpret_cast<Scaling>(&smt_income_scaling_entry)(plan->bytes, list, nullptr);
        int listed;
        std::memcpy(&listed, list + 0x14, 4);
        check(answered == list && listed == 1 && scaling_calls == before + 1, "another caller reaches the engine's routine unchanged");
        void* data;
        std::memcpy(&data, list + 8, 8);
        std::free(data);
    }
    std::printf("income target rounds: %llu loops shortened, %llu rounds skipped; every result is the engine's\n",
                static_cast<unsigned long long>(smt::income_target_loops_shortened()),
                static_cast<unsigned long long>(smt::income_target_rounds_skipped()));
    return 0;
}
