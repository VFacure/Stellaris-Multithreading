// The spam guard (spam_guard.hpp): the governor on stand-in operations, and its first operation, the ethics repair,
// driven through the engine's own repair routine and recount (tools/spam_guard.py --fixture). The game is not launched.
//
//   spam_guard_test.exe <build id> <spam_guard.bin>
#include "relocated_routine.hpp"
#include "game_epoch.hpp"
#include "spam_guard.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "ported.hpp"

static std::string stage = "start";
static void check(bool ok, const std::string& message) {
    if (ok) return;
    std::printf("FAIL (%s): %s\n", stage.c_str(), message.c_str());
    std::exit(1);
}

// ---- The world the governor reads ----------------------------------------------------------------------------------
static std::int32_t today = 100;
static std::vector<std::string> lines;
static std::int64_t test_day_key(void*) { return smt::game_day_key_of(today); }
static void capture(const char* line) { lines.emplace_back(line); }
static void configure(std::uint32_t threshold = 64, std::uint32_t budget = 2, std::uint32_t every_days = 30,
                      bool cut = true) {
    smt::SpamGuardSettings s;
    s.cut = cut;
    s.threshold = threshold;
    s.budget = budget;
    s.every_days = every_days;
    smt::SpamWorld world{};
    world.day_key = &test_day_key;
    world.sink = &capture;
    smt::configure_spam_guard(s, world);
    lines.clear();
}

// ---- Part A: a stand-in operation ----------------------------------------------------------------------------------
// A scope's state: `value` must reach `goal`. Each pass moves value by `step` (0: stuck), up to the engine's limit;
// `outside` stands for something else in the game that the operation reads (part of its inputs).
struct Standin { std::uint32_t id; std::int64_t value, goal, step, outside; std::uint32_t passes_run; };
static std::size_t standin_index = 0;
static constexpr std::uint32_t standin_limit = 1000;
// The engine's routine: a loop that runs passes until the pass routine's result equals the goal.
static std::uintptr_t standin_routine(std::uintptr_t a, std::uintptr_t, std::uintptr_t, std::uintptr_t) {
    auto* s = reinterpret_cast<Standin*>(a);
    for (std::uint32_t pass = 0; pass < standin_limit; ++pass) {
        s->value += s->step;
        ++s->passes_run;
        // The pass routine returns the distance to the goal; the guard sees it behind the pass hook's site check.
        const std::uintptr_t distance = static_cast<std::uintptr_t>(s->goal - s->value);
        if (smt::spam_govern_pass(standin_index, distance) == 0) break;
    }
    return 7;
}
static smt::SpamOperation standin_op(smt::SpamReduction reduction, bool passes) {
    smt::SpamOperation op{};
    op.name = "standin";
    op.reduction = reduction;
    op.engine_limit = standin_limit;
    op.counts_passes = passes;
    op.applies = [](const smt::SpamArgs& a) { return a.a != 0; };
    op.scope = [](const smt::SpamArgs& a) -> std::uint64_t { return reinterpret_cast<Standin*>(a.a)->id; };
    op.inputs = [](const smt::SpamArgs& a) -> std::uint64_t {
        const auto* s = reinterpret_cast<Standin*>(a.a);
        return static_cast<std::uint64_t>(s->goal) * 1000003u ^ static_cast<std::uint64_t>(s->outside) ^
               (static_cast<std::uint64_t>(s->step) << 40);
    };
    op.goal = [](const smt::SpamArgs& a) { const auto* s = reinterpret_cast<Standin*>(a.a); return s->value == s->goal; };
    op.pass_goal = [](const smt::SpamArgs&, std::uintptr_t r) { return r == 0; };
    op.stop = [](const smt::SpamArgs&) -> std::uintptr_t { return 0; };  // the loop's own exit
    op.skip_result = 99;
    return op;
}
static std::size_t add_standin(smt::SpamReduction reduction, bool passes) {
    static int resume_mark;
    const std::size_t i = smt::add_spam_operation(standin_op(reduction, passes), &resume_mark, passes ? &resume_mark : nullptr);
    check(i < smt::spam_operation_capacity, "the stand-in operation registers");
    *smt::spam_entry_original(i) = &standin_routine;
    return i;
}
static std::uintptr_t run(std::size_t index, Standin& s) {
    standin_index = index;
    return smt::spam_govern_call(index, smt::SpamArgs{reinterpret_cast<std::uintptr_t>(&s), 0, 0, 0});
}

static void governor_tests() {
    stage = "heavy valid use";
    // 300 scopes, each converging every day after 1 to 60 passes (just under the threshold), for 90 days: never a trip,
    // and every run identical to the engine's.
    smt::reset_game_epoch_for_tests();
    today = 100;
    configure();
    std::size_t op = add_standin(smt::SpamReduction::pass_budget, true);
    std::vector<Standin> many(300);
    for (std::uint32_t d = 0; d < 90; ++d, ++today) {
        for (std::uint32_t i = 0; i < many.size(); ++i) {
            const std::int64_t passes = 1 + (i * 7 + d) % 60;
            many[i] = Standin{i + 1, 0, passes, 1, 0, 0};
            check(run(op, many[i]) == 7, "the routine's result is returned");
            check(many[i].value == many[i].goal && many[i].passes_run == static_cast<std::uint32_t>(passes),
                  "a valid run is the engine's run");
        }
    }
    auto t = smt::spam_totals(op);
    check(t.trips == 0 && t.cut_calls == 0 && t.skipped == 0 && t.goal_calls == t.calls && t.calls == 300 * 90,
          "heavy valid use never trips (" + std::to_string(t.trips) + " trips)");
    check(t.max_goal_units == 60, "the window knows the longest valid run");
    check(lines.size() == 2 && lines[0].find("trips 0") != std::string::npos && lines[0].find("(30)") != std::string::npos,
          "a line every 30 game days, no trip (" + std::to_string(lines.size()) + ")");

    stage = "spam trips";
    smt::reset_game_epoch_for_tests();
    today = 100;
    configure();
    op = add_standin(smt::SpamReduction::pass_budget, true);
    Standin stuck{42, 0, 5, 0, 0, 0};  // step 0: never reaches the goal
    run(op, stuck);
    check(stuck.passes_run == 64 && smt::spam_scope_cut(op, 42), "64 passes without the goal trip the scope (" +
          std::to_string(stuck.passes_run) + ")");
    check(lines.size() == 1 && lines[0].find("scope 42 tripped after 64 passes") != std::string::npos &&
          lines[0].find("cut to 2 passes a day") != std::string::npos, "the trip is logged");
    for (int d = 0; d < 10; ++d) {
        ++today;
        stuck.passes_run = 0;
        run(op, stuck);
        check(stuck.passes_run == 2, "a cut scope runs its budget of 2 passes a day");
    }
    t = smt::spam_totals(op);
    check(t.trips == 1 && t.cut_calls == 10 && t.cut_units == 20 && t.held_back == (1000 - 64) + 10 * (1000 - 2),
          "counts: one trip, ten cut calls, the passes held back");

    stage = "input change";
    ++today;
    stuck.outside = 1;   // something else changed what the operation reads
    stuck.passes_run = 0;
    run(op, stuck);
    check(stuck.passes_run == 64, "a change of inputs lifts the cut: the full threshold again (" + std::to_string(stuck.passes_run) + ")");
    check(smt::spam_totals(op).lifted == 1 && smt::spam_scope_cut(op, 42), "lifted once, then tripped again (still stuck)");

    stage = "goal under the cut";
    ++today;
    stuck.step = 1;              // now it can progress; the inputs changed too, so the cut lifts at entry
    stuck.value = 0;
    stuck.goal = 3;
    stuck.passes_run = 0;
    run(op, stuck);
    check(stuck.value == 3 && !smt::spam_scope_cut(op, 42), "a scope that can reach its goal again is free");
    // With unchanged inputs: a slow scope keeps moving under the cut, 2 passes a day, until it reaches its goal, which
    // lifts the cut (the inputs alone would not).
    Standin slow{43, 0, 70, 1, 0, 0};                // 70 passes to the goal, inputs constant
    run(op, slow);                                   // 64 passes, then the trip
    check(slow.value == 64 && smt::spam_scope_cut(op, 43), "the slow scope trips at 64 passes");
    const auto lifted_before = smt::spam_totals(op).lifted;
    for (int d = 0; d < 3; ++d) {
        ++today;
        run(op, slow);
    }
    check(slow.value == 70 && !smt::spam_scope_cut(op, 43) && smt::spam_totals(op).lifted == lifted_before + 1,
          "two passes a day reach the goal on the third day, and reaching it lifts the cut");

    stage = "load";
    Standin again{44, 0, 5, 0, 0, 0};
    run(op, again);
    check(smt::spam_scope_cut(op, 44), "scope 44 tripped");
    smt::note_game_replaced();                       // a save is loaded
    ++today;
    again.passes_run = 0;
    run(op, again);
    check(again.passes_run == 64, "after a load every scope starts over (" + std::to_string(again.passes_run) + ")");
    today -= 50;                                     // a load to an earlier date also moves the epoch
    run(op, again);
    again.passes_run = 0;
    ++today;
    run(op, again);
    check(again.passes_run == 2, "tripped again in the new game, then cut");

    stage = "reduction order";
    smt::reset_game_epoch_for_tests();
    today = 100;
    configure(8, 2, 5);
    // pass_budget needs passes: refused for an operation without them.
    static int mark;
    check(smt::add_spam_operation(standin_op(smt::SpamReduction::pass_budget, false), &mark, nullptr) == smt::spam_operation_capacity,
          "a pass budget without passes is refused");
    const std::size_t every = add_standin(smt::SpamReduction::every_n_days, false);
    const std::size_t skip = add_standin(smt::SpamReduction::skip, false);
    // Runs-counted: 8 runs of one scope in a day without the goal trip it.
    Standin r1{7, 0, 5, 0, 0, 0}, r2{8, 0, 5, 0, 0, 0};
    for (int i = 0; i < 8; ++i) { run(every, r1); run(skip, r2); }
    check(smt::spam_scope_cut(every, 7) && smt::spam_scope_cut(skip, 8), "8 runs a day without the goal trip");
    int ran = 0;
    for (int d = 0; d < 10; ++d) {
        ++today;
        r1.passes_run = 0;
        if (run(every, r1) != 99) ++ran;
        check(run(skip, r2) == 99, "a skip operation's cut scope is skipped");
    }
    check(ran == 2, "every 5 days: one run in each 5 (" + std::to_string(ran) + ")");

    stage = "detector";
    // cut = off: a stuck scope runs the engine's whole limit every call, is never cut, and gets one line a day.
    smt::reset_game_epoch_for_tests();
    today = 100;
    configure(64, 2, 30, false);
    op = add_standin(smt::SpamReduction::pass_budget, true);
    const std::size_t runs = add_standin(smt::SpamReduction::skip, false);
    Standin spinning{43, 0, 5, 0, 0, 0}, repeated{44, 0, 5, 0, 0, 0};
    for (int d = 0; d < 3; ++d, ++today)
        for (int i = 0; i < 100; ++i) {
            spinning.passes_run = 0;
            run(op, spinning);
            check(spinning.passes_run == 1000, "cut = off: every call runs the engine's 1,000 passes");
            check(run(runs, repeated) == 7, "cut = off: a runs-counted operation is never skipped");
        }
    t = smt::spam_totals(op);
    check(!smt::spam_scope_cut(op, 43) && !smt::spam_scope_cut(runs, 44) && t.trips == 0 && t.cut_calls == 0,
          "cut = off never cuts");
    std::size_t observed = 0;
    for (const auto& l : lines) observed += l.find("observed, not cut") != std::string::npos;
    check(observed == 6, "one observed line a day per scope (" + std::to_string(observed) + ")");
}

// ---- Part B: the ethics repair, through the engine's routine -------------------------------------------------------
struct Fixture { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
static std::vector<Fixture> read_fixture(const char* path) {
    FILE* f = std::fopen(path, "rb");
    check(f != nullptr, "open the private spam_guard fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, f) == 8 && !std::memcmp(magic, "SMTSPG01", 8), "fixture header");
    std::vector<Fixture> out;
    for (int k = 0; k < 2; ++k) {
        Fixture r;
        std::uint32_t size = 0, count = 0;
        check(std::fread(&r.rva, 8, 1, f) == 1 && std::fread(&size, 4, 1, f) == 1 && std::fread(&count, 4, 1, f) == 1, "routine header");
        r.code.resize(size);
        check(std::fread(r.code.data(), 1, size, f) == size, "routine bytes");
        for (std::uint32_t i = 0; i < count; ++i) {
            relocated::External e{};
            check(std::fread(&e.kind, 4, 1, f) == 1 && std::fread(&e.offset, 4, 1, f) == 1 && std::fread(&e.disp, 4, 1, f) == 1 &&
                  std::fread(&e.target, 8, 1, f) == 1 && e.disp + 4 <= size, "external");
            r.externals.push_back(e);
        }
        out.push_back(std::move(r));
    }
    std::fclose(f);
    return out;
}

// The objects the repair reads, laid out at the offsets the routine uses.
struct alignas(16) EthicObject { unsigned char bytes[0x600]; };
static void* ethic_vtable[4];
static void* sentinel_vtable[4];
static void* container_vtable[16];
static EthicObject ethics_db[6], sentinel, category;
static struct alignas(16) Database { unsigned char bytes[0x80]; } database;
static unsigned char country[0x1a20 + 0x40];
static unsigned char* const container = country + 0x1a20;
static void* held[16];
static bool locked = false;                       // the country's ethics cannot move (removals and additions ignored)
static std::uint32_t draws = 0;                   // random draws, counter-based like the engine's generator
static std::vector<std::uint32_t> draws_at_pass;  // draws seen at each recount, for the prefix check
static std::uint32_t recounts = 0;

template<class T> static void put(void* at, std::size_t offset, T value) { std::memcpy(static_cast<unsigned char*>(at) + offset, &value, sizeof value); }
static std::int32_t held_count() { std::int32_t n; std::memcpy(&n, container + 0x1c, 4); return n; }
static void set_held(const std::vector<int>& which) {
    for (std::size_t i = 0; i < which.size(); ++i) held[i] = &ethics_db[which[i]];
    put<std::int32_t>(container, 0x1c, static_cast<std::int32_t>(which.size()));
}
static bool valid_ethic(void*) { return true; }
static bool invalid_ethic(void*) { return false; }
static void add_ethic(void*, void* ethic) {
    if (locked || ethic == &sentinel) return;
    const std::int32_t n = held_count();
    for (std::int32_t i = 0; i < n; ++i) if (held[i] == ethic) return;
    held[n] = ethic;
    put<std::int32_t>(container, 0x1c, n + 1);
}
static void remove_ethic(void*, void* ethic) {
    if (locked) return;
    const std::int32_t n = held_count();
    for (std::int32_t i = 0; i < n; ++i)
        if (held[i] == ethic) {
            held[i] = held[n - 1];
            put<std::int32_t>(container, 0x1c, n - 1);
            return;
        }
}
// The engine's callees, as stubs.
static void* variant(void* ethic) { return ethic; }                          // 0x4918e0: the ethic itself
static void* downgrade(void*) { return &sentinel; }                          // 0x491810: no other version
static bool foreign_recounts = false;            // script inside a pass reaches the recount from elsewhere
static bool in_foreign = false;
static std::int64_t* weight(void* ethic, std::int64_t* out, void*) {         // 0x490230: a positive script weight
    if (foreign_recounts) {
        // A recount from another call site, inside a governed pass: the guard must neither count it nor change it.
        in_foreign = true;
        const std::uintptr_t sum = smt::spam_pass_detour(0)(reinterpret_cast<std::uintptr_t>(container), 0, 0, 0);
        in_foreign = false;
        check(static_cast<std::int32_t>(sum) == held_count(), "a foreign recount gets the engine's own sum");
    }
    const auto i = static_cast<std::int64_t>(static_cast<EthicObject*>(ethic) - ethics_db);
    *out = 100000 * (1 + i);
    return out;
}
static bool allowed(void*, void*) { return false; }                          // 0x48b5d0
static int compare_names(const char*, const char*) { return 1; }             // 0x21f7a30: not the gestalt ethic
static int random_number(const char*, int) {                                // 0x1c2df80: counter-based
    std::uint32_t x = ++draws * 2654435761u;
    x ^= x >> 15;
    return static_cast<int>(x & 0x7fffffff);
}

static std::int32_t* cap_slot = nullptr;
static smt::SpamRoutine plain_recount = nullptr;
static std::uintptr_t counted_recount(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    if (in_foreign) return plain_recount(a, b, c, d);
    ++recounts;
    draws_at_pass.push_back(draws);
    return plain_recount(a, b, c, d);
}

static void ethics_tests(const char* fixture_path) {
    stage = "ethics fixture";
    const auto routines = read_fixture(fixture_path);
    check(routines[0].rva == P(0x48b8f0) && routines[0].code.size() == 1443 && routines[1].rva == P(0x48b8b0) &&
          routines[1].code.size() == 51, "the fixture holds the repair and the recount");
    relocated::Routine recount_code;
    plain_recount = reinterpret_cast<smt::SpamRoutine>(recount_code.load(routines[1].code.data(), routines[1].code.size(),
                                                                          routines[1].rva, routines[1].externals));
    // Two copies of the repair: one whose recount call goes through the guard's pass detour, one plain (the engine).
    relocated::Routine guarded, plain;
    for (relocated::Routine* r : {&guarded, &plain}) {
        r->bind(P(0x4918e0), reinterpret_cast<const void*>(&variant));
        r->bind(P(0x491810), reinterpret_cast<const void*>(&downgrade));
        r->bind(P(0x490230), reinterpret_cast<const void*>(&weight));
        r->bind(P(0x48b5d0), reinterpret_cast<const void*>(&allowed));
        r->bind(P(0x21f7a30), reinterpret_cast<const void*>(&compare_names));
        r->bind(P(0x1c2df80), reinterpret_cast<const void*>(&random_number));
    }
    plain.bind(P(0x48b8b0), reinterpret_cast<const void*>(&counted_recount));

    // The guard: the ethics operation on the relocated copy. The pass detour checks its return address against the
    // relocated copy's resume point, the same check the game makes against 0x48be5a.
    smt::reset_game_epoch_for_tests();
    today = 1000;
    configure();
    smt::EthicsRepairLayout layout{};
    layout.container_offset = 0x1a20;
    layout.list_offset = 0x10;
    layout.count_offset = 0x1c;
    layout.cost_offset = 0x158;
    layout.country_id_offset = 0x20;
    layout.pass_limit = 1000;
    // Bind the guarded copy's recount to the production pass detour of the slot it will get (the first free one).
    guarded.bind(P(0x48b8b0), reinterpret_cast<const void*>(smt::spam_pass_detour(0)));
    unsigned char* g = guarded.load(routines[0].code.data(), routines[0].code.size(), routines[0].rva, routines[0].externals);
    unsigned char* p = plain.load(routines[0].code.data(), routines[0].code.size(), routines[0].rva, routines[0].externals);
    // One set of globals for both copies: the cap, the ethics database and the sentinel.
    for (relocated::Routine* r : {&guarded, &plain}) {
        put<std::int32_t>(r->data(P(0x3341948)), 0, 5);
        put<void*>(r->data(P(0x333e848)), 0, &database);
        put<void*>(r->data(P(0x333ecc0)), 0, &sentinel);
    }
    cap_slot = reinterpret_cast<std::int32_t*>(guarded.data(P(0x3341948)));
    const std::size_t index = smt::add_spam_operation(smt::ethics_repair_operation(layout, cap_slot), &stage,
                                                      g + (P(0x48be5a) - P(0x48b8f0)));
    check(index == 0, "the ethics operation takes slot 0");
    *smt::spam_entry_original(index) = reinterpret_cast<smt::SpamRoutine>(g);
    *smt::spam_pass_original(index) = &counted_recount;

    // The database: six regular ethics of cost 1, each valid, with a category object at +0x528.
    ethic_vtable[1] = reinterpret_cast<void*>(&valid_ethic);
    sentinel_vtable[1] = reinterpret_cast<void*>(&invalid_ethic);
    container_vtable[0x40 / 8] = reinterpret_cast<void*>(&add_ethic);
    container_vtable[0x50 / 8] = reinterpret_cast<void*>(&remove_ethic);
    static void* db_list[6];
    for (int i = 0; i < 6; ++i) {
        std::memset(&ethics_db[i], 0, sizeof(EthicObject));
        put<void*>(&ethics_db[i], 0, ethic_vtable);
        put<std::uint64_t>(&ethics_db[i], 0x38, 15);        // the name's std::string keeps it inline
        put<std::int32_t>(&ethics_db[i], 0x158, 1);
        put<void*>(&ethics_db[i], 0x528, &category);
        db_list[i] = &ethics_db[i];
    }
    put<void*>(&sentinel, 0, sentinel_vtable);
    put<void*>(&sentinel, 0x528, &category);
    put<void*>(&database, 0x58, db_list);
    put<std::int32_t>(&database, 0x64, 6);
    put<void*>(container, 0, container_vtable);
    put<void*>(container, 0x10, held);
    put<std::uint32_t>(country, 0x20, 16777225u);
    const auto engine_repair = [&](unsigned char* entry) {
        reinterpret_cast<smt::SpamRoutine>(entry)(reinterpret_cast<std::uintptr_t>(container), reinterpret_cast<std::uintptr_t>(country),
                                                  reinterpret_cast<std::uintptr_t>(&sentinel), 0);
    };
    const smt::SpamArgs args{reinterpret_cast<std::uintptr_t>(container), reinterpret_cast<std::uintptr_t>(country),
                             reinterpret_cast<std::uintptr_t>(&sentinel), 0};

    stage = "ethics: a converging repair is the engine's";
    locked = false;
    set_held({0, 1, 2, 3, 4, 5});                            // 6 points, cap 5
    draws = 0; recounts = 0; draws_at_pass.clear();
    engine_repair(p);
    const std::int32_t plain_count = held_count();
    const std::vector<void*> plain_held(held, held + plain_count);
    const std::uint32_t plain_draws = draws, plain_recounts = recounts;
    check(plain_count == 5 && plain_recounts == 1, "the engine repair converges in one pass (" + std::to_string(plain_recounts) + ")");
    set_held({0, 1, 2, 3, 4, 5});
    draws = 0; recounts = 0; draws_at_pass.clear();
    foreign_recounts = true; smt::spam_govern_call(index, args); foreign_recounts = false;
    check(held_count() == plain_count && std::vector<void*>(held, held + held_count()) == plain_held &&
          draws == plain_draws && recounts == plain_recounts, "governed, the same ethics, the same random draws, the same passes");
    check(!smt::spam_scope_cut(index, 16777225u) && smt::spam_totals(index).goal_calls == 1, "no trip");

    stage = "ethics: a repair that cannot finish";
    locked = true;                                            // removals and additions are refused: it spins
    set_held({0, 1, 2, 3, 4, 5});
    draws = 0; recounts = 0; draws_at_pass.clear();
    engine_repair(p);
    check(recounts == 1000, "the engine spins its whole limit (" + std::to_string(recounts) + " passes)");
    const std::vector<std::uint32_t> engine_draws = draws_at_pass;
    draws = 0; recounts = 0; draws_at_pass.clear();
    ++today;
    foreign_recounts = true; smt::spam_govern_call(index, args); foreign_recounts = false;
    check(recounts == 64 && smt::spam_scope_cut(index, 16777225u), "governed: 64 passes, then the country is cut (" +
          std::to_string(recounts) + ")");
    check(std::vector<std::uint32_t>(engine_draws.begin(), engine_draws.begin() + 64) == draws_at_pass,
          "the 64 passes are the engine's first 64, random draws included");
    check(held_count() == 6, "stopped the engine's own way: the ethics are what the last pass left");
    for (int d = 0; d < 5; ++d) {
        ++today;
        recounts = 0;
        foreign_recounts = true; smt::spam_govern_call(index, args); foreign_recounts = false;
        check(recounts == 2, "a cut country runs 2 passes a day (" + std::to_string(recounts) + ")");
    }

    stage = "ethics: other callers";
    // A call from anywhere but the reviewed site runs the engine's routine whole, uncounted.
    recounts = 0;
    const auto calls_before = smt::spam_totals(index).calls;
    smt::spam_entry_detour(index)(args.a, args.b, args.c, args.d);
    check(recounts == 1000 && smt::spam_totals(index).calls == calls_before, "another caller is untouched");

    stage = "ethics: input change";
    locked = false;
    set_held({0, 1, 2, 3, 5, 4});                            // something else reordered the country's ethics
    ++today;
    recounts = 0;
    smt::spam_govern_call(index, args);
    check(held_count() == 5 && !smt::spam_scope_cut(index, 16777225u) && smt::spam_totals(index).lifted == 1,
          "the changed ethics lift the cut, and the repair finishes");

    stage = "ethics: load";
    locked = true;
    set_held({0, 1, 2, 3, 4, 5});
    ++today;
    smt::spam_govern_call(index, args);                       // trips again
    check(smt::spam_scope_cut(index, 16777225u), "tripped");
    smt::note_game_replaced();
    ++today;
    recounts = 0;
    smt::spam_govern_call(index, args);
    check(recounts == 64, "after a load the country is retried in full (" + std::to_string(recounts) + ")");
    std::size_t trip_lines = 0;
    for (const auto& l : lines) trip_lines += l.find("spam_guard ethics_repair") == 0 && l.find("scope 16777225 tripped") != std::string::npos;
    check(trip_lines >= 2, "each trip is logged");
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: spam_guard_test <build id> <spam_guard.bin>");
    governor_tests();
    ethics_tests(argv[2]);
    std::printf("PASS: spam guard: heavy valid use never trips (300 scopes x 90 days); spam trips at 64 passes and is cut to "
                "2 a day; an input change, a reached goal and a load lift the cut; budget, then every N days, then skip; "
                "the engine's ethics repair: a converging call is unchanged (same ethics, draws and passes), a spinning "
                "one runs the engine's first 64 passes then 2 a day, other callers are untouched. Game not launched.\n");
    return 0;
}
