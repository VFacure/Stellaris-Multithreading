// The AI build plan pair (features ai_build_plan_keep 2^62 and ai_build_plan_skip 2^63; from stellaris-engine-fixes by
// Anodarai, MIT, re-implemented). Usage:
//     ai_build_plan_test <build-id> <ai_build_plan.bin>
//
// The engine's walk (BuildAndUpgradeDistrictsAndBuildings), the plan's Clear, the item check, ResolveColony and HasQueued
// are laid out at their own RVAs in a reserved fake image, so the instructions that run are the engine's own. After the
// production code has checked them, the walk's callees are replaced by test thunks at their RVAs: the item check (the
// test's model decides), ResolveColony and HasQueued (the test's colonies), and the five routines of the ordering path
// (the order is recorded). The walk itself and the plan's Clear stay the engine's.
//
// Over random months (a new plan, then four weekly walks, colonies and affordability changing between weeks), the walk
// runs plain, with keep, with skip and with both, and after each walk the items ordered, the items deleted and the plan
// left must equal a model of the engine:
// - plain: from the top, order each item whose check passes, stop at the first that fails or after an item whose kind
//   ends the walk, then delete every item left;
// - skip: pass over a failing item instead of stopping;
// - keep: first move the blocked items (null buildable, colony unusable or already building) to the end in their order;
//   at the end drop the ordered slots and the null buildable and keep the rest.
// Four walkers on their own threads run at once. Deliberate mutations of the layout and of the runs must be caught.
#include <windows.h>
#include "ai_build_plan.hpp"
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "smt_api.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); } }

namespace {
constexpr std::size_t page = 0x1000;
struct Image {
    unsigned char* base = nullptr;
    explicit Image(std::size_t size) {
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "reserve the fake image");
    }
    unsigned char* commit(std::uintptr_t rva, std::size_t bytes, DWORD protect = PAGE_EXECUTE_READWRITE) {
        const std::uintptr_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
        check(VirtualAlloc(base + low, high - low, MEM_COMMIT, protect) == base + low, "commit fake image pages");
        return base + rva;
    }
};
Image* image = nullptr;

void thunk(std::uintptr_t rva, const void* target) {
    unsigned char code[14] = {0xff, 0x25, 0, 0, 0, 0};
    const auto address = reinterpret_cast<std::uint64_t>(target);
    std::memcpy(code + 6, &address, 8);
    std::memcpy(image->commit(rva, sizeof code), code, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), image->base + rva, sizeof code);
}

// ---- the world the walk sees ------------------------------------------------------------------------------------
// The walk's own key strings (lea'd, never read), the kind query's vtable slot and the colony's fields.
std::uintptr_t first_kind_key = 0;
constexpr std::size_t kind_slot = 0xa8 / 8, colony_size = 0x1100, colony_planet = 0x10f8;

struct Buildable;
struct Colony {
    unsigned char bytes[colony_size]{};
    bool usable = true, queued = false;
};
struct Buildable {
    void** vtable;
    int id;
    int colony;
    bool affordable;
    bool continues;  // the kind that lets the walk go on after ordering it
};
struct Item { Buildable* buildable; std::int64_t weight; };

struct World {
    std::vector<Colony*> colonies;
    std::vector<int> ordered, deleted;
    std::mutex lock;
};
thread_local World* world = nullptr;
std::atomic<int> live{0};
Buildable* null_object = nullptr;

void destroy(Buildable* b, unsigned flags) {
    check(flags == 1 && b != null_object, "Clear deletes a real buildable with flag 1");
    world->deleted.push_back(b->id);
    delete b;
    --live;
}
bool kind_query(Buildable* b, const void* key, void*) { return reinterpret_cast<std::uintptr_t>(key) == first_kind_key && b->continues; }
void* buildable_vtable[32] = {};

Colony* colony_of_sub(unsigned char* sub) { return reinterpret_cast<Colony*>(sub - 8); }
bool usable_slot(unsigned char* sub) { return colony_of_sub(sub)->usable; }
bool inverse_slot(unsigned char* sub) { return !colony_of_sub(sub)->usable; }
void* colony_vtable[4] = {nullptr, reinterpret_cast<void*>(&usable_slot), reinterpret_cast<void*>(&inverse_slot), nullptr};

// Thunked engine routines.
Colony* resolve_colony(Buildable* b) { return world->colonies.at(static_cast<std::size_t>(b->colony)); }
bool has_queued(Colony* c) { return c->queued; }
bool never_queued(Colony*) { return false; }
bool item_check(void*, Item* item) {
    Buildable* b = item->buildable;
    if (b == null_object) return false;
    const Colony* c = world->colonies.at(static_cast<std::size_t>(b->colony));
    return c->usable && !c->queued && b->affordable;
}
unsigned char p_object[0x40] = {}, r_object[0x100] = {}, queue_object[0x40] = {};
void* country_of(void*) { return p_object; }
void* planet_info(void*) { return r_object; }
void* make_command(unsigned char* command, std::uint32_t, std::uint32_t, Buildable** holder) {
    world->ordered.push_back((*holder)->id);
    delete *holder;
    --live;
    *holder = nullptr;
    std::memset(command + 0x20, 0, 8);
    return command;
}
void queue_command(void* queue, void*) { check(queue == queue_object, "the order goes to the minister's queue"); }
void drop_command(void*) {}

// The minister and its strategy.
bool has_plan(void*) { return true; }
void* queue_of(void*) { return queue_object; }
void* plan_owner_vtable[4] = {nullptr, reinterpret_cast<void*>(&has_plan)};
void* queue_owner_vtable[8] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&queue_of)};
struct Minister {
    unsigned char bytes[0x100]{};
    unsigned char strategy[0x200]{};  // the walk reads a flag and a second array, zero here, up to +0x120 (4.6.2)
    void* plan_owner = plan_owner_vtable;
    void* queue_owner = queue_owner_vtable;
    std::vector<Item> data;
};
const smt::AiBuildPlanLayout* L = nullptr;

void bind(Minister& m) {
    auto* sp = m.strategy;
    unsigned char* sp_ptr = sp;
    std::memcpy(m.bytes + L->strategy, &sp_ptr, 8);
    void* po = &m.plan_owner;
    std::memcpy(sp + 8, &po, 8);
    void* qo = &m.queue_owner;
    std::memcpy(m.bytes + 8, &qo, 8);
}
std::int32_t& count_of(Minister& m) { return *reinterpret_cast<std::int32_t*>(m.strategy + L->plan + L->array_count); }
void set_plan(Minister& m, const std::vector<Buildable*>& items) {
    m.data.assign(items.size() + 1, Item{nullptr, 0});
    for (std::size_t i = 0; i < items.size(); ++i) m.data[i] = Item{items[i], static_cast<std::int64_t>(100 - i)};
    Item* data = m.data.data();
    std::memcpy(m.strategy + L->plan + L->array_data, &data, 8);
    count_of(m) = static_cast<std::int32_t>(items.size());
}
std::vector<Buildable*> plan_of(Minister& m) {
    std::vector<Buildable*> out;
    for (std::int32_t i = 0; i < count_of(m); ++i) out.push_back(m.data[static_cast<std::size_t>(i)].buildable);
    return out;
}

// ---- the model -----------------------------------------------------------------------------------------------------
struct Outcome { std::vector<int> ordered, deleted, left; };
bool model_blocked(const World& w, const Buildable* b) {
    if (b == null_object) return true;
    const Colony* c = w.colonies[static_cast<std::size_t>(b->colony)];
    return !c->usable || c->queued;
}
bool model_check(const World& w, const Buildable* b) {
    if (b == null_object) return false;
    const Colony* c = w.colonies[static_cast<std::size_t>(b->colony)];
    return c->usable && !c->queued && b->affordable;
}
int id_of(const Buildable* b) { return b == null_object ? -1 : b ? b->id : 0; }
Outcome model_walk(const World& w, std::vector<Buildable*> items, bool keep, bool skip) {
    Outcome o;
    if (items.empty()) return o;
    if (keep) std::stable_partition(items.begin(), items.end(), [&](Buildable* b) { return !b || !model_blocked(w, b); });
    for (auto& b : items) {
        if (!b) continue;
        if (!model_check(w, b)) { if (skip) continue; break; }
        o.ordered.push_back(b->id);
        const bool go_on = b->continues;
        b = nullptr;
        if (!go_on) break;
    }
    for (Buildable* b : items) {
        if (!b) continue;
        if (keep) { if (b != null_object) o.left.push_back(b->id); }
        else if (b != null_object) o.deleted.push_back(b->id);
    }
    return o;
}

using Walk = void (*)(void*);
Walk engine_walk = nullptr;

// Runs one walk the way the configuration says and returns what it did.
Outcome real_walk(Minister& m, bool keep_entry) {
    world->ordered.clear();
    world->deleted.clear();
    if (keep_entry) smt::plan_walk_entry(m.bytes);
    else engine_walk(m.bytes);
    Outcome o{world->ordered, world->deleted, {}};
    for (Buildable* b : plan_of(m)) o.left.push_back(id_of(b));
    return o;
}

struct Scenario {
    std::mt19937 rng;
    int next_id = 1;
    explicit Scenario(unsigned seed) : rng(seed) {}
    int pick(int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); }
    Buildable* make(World& w, bool allow_null_object) {
        if (allow_null_object && pick(12) == 0) return null_object;
        auto* b = new Buildable{buildable_vtable, next_id++, pick(static_cast<int>(w.colonies.size())), pick(3) != 0, pick(4) != 0};
        ++live;
        return b;
    }
    void churn(World& w) {
        for (Colony* c : w.colonies) {
            if (pick(4) == 0) c->usable = pick(5) != 0;
            if (pick(3) == 0) c->queued = pick(3) == 0;
        }
    }
};

void free_plan(Minister& m) {
    for (Buildable* b : plan_of(m))
        if (b && b != null_object) { delete b; --live; }
    count_of(m) = 0;
}

// One month: a new plan, then four weeks. False at the first walk that differs from the model.
bool month(Minister& m, Scenario& s, bool keep, bool skip, bool null_objects, std::uint64_t* walks_compared, bool entry) {
    World& w = *world;
    free_plan(m);  // CreateBuildPlan's own Clear of the old plan
    std::vector<Buildable*> plan;
    const int n = s.pick(13);
    for (int i = 0; i < n; ++i) plan.push_back(s.make(w, null_objects));
    set_plan(m, plan);
    for (int week = 0; week < 4; ++week) {
        for (Buildable* b : plan_of(m))
            if (b && b != null_object && s.pick(4) == 0) b->affordable = !b->affordable;
        const Outcome want = model_walk(w, plan_of(m), keep, skip);
        const Outcome got = real_walk(m, entry);
        ++*walks_compared;
        if (got.ordered != want.ordered || got.deleted != want.deleted || got.left != want.left) return false;
        s.churn(w);
    }
    return true;
}

World* make_world(unsigned seed) {
    auto* w = new World;
    std::mt19937 rng(seed);
    for (int i = 0; i < 6; ++i) {
        auto* c = new Colony;
        void* vt = colony_vtable;
        std::memcpy(c->bytes + 8, &vt, 8);
        void* planet = c;
        std::memcpy(c->bytes + colony_planet, &planet, 8);
        c->usable = rng() % 5 != 0;
        c->queued = rng() % 4 == 0;
        w->colonies.push_back(c);
    }
    return w;
}

// Runs `months` months on a fresh minister and world; false when any walk differs from the model.
// `entry` (default: as `keep`) says whether the walk runs through the hooked entry.
bool run(bool keep, bool skip, bool null_objects, int months, unsigned seed, std::uint64_t* walks, int entry = -1) {
    World* w = make_world(seed);
    world = w;
    Minister m;
    bind(m);
    Scenario s(seed);
    bool same = true;
    for (int i = 0; i < months && same; ++i) same = month(m, s, keep, skip, null_objects, walks, entry < 0 ? keep : entry != 0);
    free_plan(m);
    for (Colony* c : w->colonies) delete c;
    delete w;
    world = nullptr;
    return same;
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: ai_build_plan_test <build-id> <ai_build_plan.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const auto& l = build->ai_build_plan;
    L = &l;
    constexpr std::uint64_t both = smt::ai_build_plan_keep | smt::ai_build_plan_skip;
    check((build->features & both) == both && l.keep.length == 10 && l.skip.length == 6 && l.item_size == 16,
          "build offers both fixes");

    std::ifstream file(argv[2], std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTBPL01", 8) == 0, "fixture header");
    Image fake(0x3400000);
    image = &fake;
    std::uint32_t routines = 0;
    std::memcpy(&routines, data.data() + 8, 4);
    std::size_t at = 12;
    for (std::uint32_t i = 0; i < routines; ++i) {
        std::uint32_t rva, size;
        std::memcpy(&rva, data.data() + at, 4);
        std::memcpy(&size, data.data() + at + 4, 4);
        at += 8;
        check(at + size <= data.size(), "routine bytes");
        std::memcpy(fake.commit(rva, size), data.data() + at, size);
        at += size;
    }
    check(at == data.size() && routines == 6, "six routines, nothing else");
    for (const smt::Routine* r : {&l.walk, &l.clear, &l.check, &l.resolve_colony, &l.has_queued, &l.create_plan})
        check(smt::routine_matches(*r, fake.base + r->rva, r->size), "the reviewed routines");
    fake.commit(l.null_buildable_rva, 8, PAGE_READWRITE);
    null_object = new Buildable{buildable_vtable, -1, 0, false, false};
    std::memcpy(fake.base + l.null_buildable_rva, &null_object, 8);

    // The production checks, on the engine's bytes.
    check(smt::ai_build_plan_match(fake.base, l, both), "the routines and runs hold their reviewed bytes");
    check(!smt::ai_build_plan_match(fake.base + 1, l, smt::ai_build_plan_keep), "a moved image is refused");
    {
        smt::AiBuildPlanLayout wrong = l;
        wrong.item_size = 24;
        check(!smt::ai_build_plan_match(fake.base, wrong, smt::ai_build_plan_skip), "another item size is refused");
        wrong = l;
        wrong.keep.original[9] ^= 1;
        check(!smt::ai_build_plan_match(fake.base, wrong, smt::ai_build_plan_keep), "a keep run that does not hold its bytes is refused");
        wrong = l;
        wrong.skip.original[2] ^= 1;
        check(!smt::ai_build_plan_match(fake.base, wrong, smt::ai_build_plan_skip), "a skip run that does not hold its bytes is refused");
        unsigned char& byte = fake.base[l.create_plan.rva + 3];
        byte ^= 0x10;
        check(!smt::ai_build_plan_match(fake.base, l, smt::ai_build_plan_keep), "a changed CreateBuildPlan turns keep off");
        check(smt::ai_build_plan_match(fake.base, l, smt::ai_build_plan_skip), "skip does not depend on CreateBuildPlan");
        byte ^= 0x10;
        check(smt::ai_build_plan_match(fake.base, l, 0), "no feature, nothing checked");
    }
    smt::configure_ai_build_plan(fake.base, l);
    smt::MidHookSpec specs[2];
    check(smt::ai_build_plan_specs(fake.base, l, both, specs) == 2, "two runs");
    check(specs[1].continuation_count == 2 && specs[1].continuations[0] == fake.base + l.skip_passed &&
          specs[1].continuations[1] == fake.base + l.skip_failed, "skip continues where the check passed or at the loop's continue");
    smt::MidHook hooks[2];
    check(smt::prepare_mid_hooks(specs, 2, hooks), "prepare the stubs near the image");
    // A mutated skip: its continuations swapped.
    smt::MidHookSpec swapped = specs[1];
    std::swap(swapped.continuations[0], swapped.continuations[1]);
    smt::MidHook swapped_hook;
    check(smt::prepare_mid_hooks(&swapped, 1, &swapped_hook), "prepare the mutated skip");

    // The walk's callees become thunks (after the production checks, which saw the engine's bytes).
    engine_walk = reinterpret_cast<Walk>(fake.base + l.walk.rva);
    smt::original_plan_walk = engine_walk;
    first_kind_key = reinterpret_cast<std::uintptr_t>(fake.base) + P(0x2ad8b70);
    {
        // The first kind query's key: the walk's `lea rdx,[rip+key]` right before its `call r9`.
        const unsigned char* w = fake.base + l.walk.rva;
        bool found = false;
        for (std::size_t i = 0; i + 10 <= l.walk.size && !found; ++i)
            if (w[i] == 0x48 && w[i + 1] == 0x8d && w[i + 2] == 0x15 && w[i + 7] == 0x41 && w[i + 8] == 0xff && w[i + 9] == 0xd1) {
                std::int32_t rel;
                std::memcpy(&rel, w + i + 3, 4);
                found = l.walk.rva + i + 7 + static_cast<std::intptr_t>(rel) == P(0x2ad8b70);
            }
        check(found, "the walk's first kind query uses the key the test answers");
    }
    buildable_vtable[0] = reinterpret_cast<void*>(&destroy);
    buildable_vtable[kind_slot] = reinterpret_cast<void*>(&kind_query);
    thunk(l.check.rva, reinterpret_cast<const void*>(&item_check));
    thunk(l.resolve_colony.rva, reinterpret_cast<const void*>(&resolve_colony));
    thunk(l.has_queued.rva, reinterpret_cast<const void*>(&has_queued));
    struct Callee { std::uintptr_t rva; const void* to; };
    // The ordering path's routines, found from the walk's own call instructions.
    std::vector<std::uintptr_t> direct;
    {
        const unsigned char* w = fake.base + l.walk.rva;
        for (std::size_t i = 0; i + 5 <= l.walk.size; ++i)
            if (w[i] == 0xe8) {
                std::int32_t rel;
                std::memcpy(&rel, w + i + 1, 4);
                direct.push_back(l.walk.rva + i + 5 + static_cast<std::intptr_t>(rel));
            }
    }
    const Callee callees[] = {{P(0xcb7fa0), reinterpret_cast<const void*>(&country_of)}, {P(0xde29c0), reinterpret_cast<const void*>(&planet_info)},
                              {P(0xbd4690), reinterpret_cast<const void*>(&make_command)}, {P(0xcf7b00), reinterpret_cast<const void*>(&queue_command)},
                              {P(0xbd48b0), reinterpret_cast<const void*>(&drop_command)}};
    for (const Callee& c : callees) {
        check(std::find(direct.begin(), direct.end(), c.rva) != direct.end(), "the walk calls each ordering routine");
        thunk(c.rva, c.to);
    }
    constexpr std::uintptr_t never_queued_rva = 0x10000;  // a free page of the fake image
    thunk(never_queued_rva, reinterpret_cast<const void*>(&never_queued));

    std::uint64_t walks = 0;
    // Plain: the engine's walk.
    check(run(false, false, true, 300, 1, &walks), "plain: the engine's walk orders, stops and deletes as the model says");
    const int plain_live = live.load();
    check(plain_live == 0, "plain: every buildable is ordered or deleted");
    // Keep: the walk's entry and the Clear run.
    check(smt::apply_mid_hooks(&hooks[0], 1), "write the keep run");
    check(run(true, false, true, 300, 2, &walks), "keep: blocked items wait at the end and the rest outlives the walk");
    check(smt::apply_mid_hooks(&hooks[0], 1, true), "restore the keep run");
    // Skip only.
    check(smt::apply_mid_hooks(&hooks[1], 1), "write the skip run");
    check(run(false, true, true, 300, 3, &walks), "skip: the walk passes over an item it cannot order");
    // Both, also on four threads at once.
    check(smt::apply_mid_hooks(&hooks[0], 1), "write the keep run again");
    check(run(true, true, true, 300, 4, &walks), "keep and skip together");
    {
        std::atomic<int> failures{0};
        std::vector<std::thread> walkers;
        std::atomic<std::uint64_t> shared_walks{0};
        for (unsigned t = 0; t < 4; ++t)
            walkers.emplace_back([&, t] {
                std::uint64_t mine = 0;
                if (!run(true, true, true, 150, 100 + t, &mine)) ++failures;
                shared_walks += mine;
            });
        for (auto& t : walkers) t.join();
        check(failures == 0, "four walkers at once each match the model");
        walks += shared_walks;
    }
    check(live.load() == 0, "no buildable is leaked or freed twice");
    check(smt::plan_items_deferred() > 0 && smt::plan_items_kept() > 0 && smt::plan_items_skipped() > 0,
          "the scenarios defer, keep and skip items");
    check(run(true, true, true, 300, 4, &walks), "the same months again: the same answers");

    // ---- mutations: each must be caught -----------------------------------------------------------------------------
    int caught = 0, tried = 0;
    auto expect_caught = [&](bool same, const char* what) {
        ++tried;
        if (!same) ++caught;
        else std::fprintf(stderr, "mutation survived: %s\n", what);
        // Free what a failed scenario left behind is done by run(); the leak counter must stay balanced.
    };
    auto with_layout = [&](const smt::AiBuildPlanLayout& mutated, const char* what) {
        smt::configure_ai_build_plan(fake.base, mutated);
        std::uint64_t ignored = 0;
        expect_caught(run(true, true, true, 120, 7, &ignored), what);
        smt::configure_ai_build_plan(fake.base, l);
    };
    {
        smt::AiBuildPlanLayout m = l;
        m.colony_check_slot = 0x10;  // another virtual of the colony's sub-object
        with_layout(m, "the usable test's slot");
        m = l;
        m.has_queued.rva = never_queued_rva;  // another routine for HasQueued
        with_layout(m, "the HasQueued routine");
        m = l;
        m.null_buildable_rva = l.null_buildable_rva + 0x10000;  // another global for the null buildable
        fake.commit(m.null_buildable_rva, 8, PAGE_READWRITE);
        with_layout(m, "the null buildable global");
        m = l;
        m.strategy += 8;  // another field for the strategy: the minister's queue owner, which has no plan
        with_layout(m, "the minister's strategy field");
    }
    {
        // The skip run with its continuations swapped.
        check(smt::apply_mid_hooks(&hooks[1], 1, true) && smt::apply_mid_hooks(&swapped_hook, 1), "write the swapped skip");
        std::uint64_t ignored = 0;
        expect_caught(run(true, true, true, 120, 8, &ignored), "the skip continuations swapped");
        check(smt::apply_mid_hooks(&swapped_hook, 1, true) && smt::apply_mid_hooks(&hooks[1], 1), "restore the skip");
        // Keep without its run: the walk's entry alone.
        check(smt::apply_mid_hooks(&hooks[0], 1, true), "remove the keep run");
        expect_caught(run(true, true, true, 120, 9, &ignored), "keep without the Clear run");
        check(smt::apply_mid_hooks(&hooks[0], 1), "write the keep run");
        // Keep without its entry: the Clear run alone.
        expect_caught(run(true, true, true, 120, 10, &ignored, 0), "keep without its walk entry");
    }
    check(caught == tried, "every mutation is caught");
    check(smt::apply_mid_hooks(hooks, 2, true), "restore both runs");
    check(std::memcmp(fake.base + l.keep.site, l.keep.original, 10) == 0 && std::memcmp(fake.base + l.skip.site, l.skip.original, 6) == 0,
          "the runs hold their original bytes again");
    std::printf("ai_build_plan_test: passed (%llu walks against the model; %llu items deferred, %llu kept, %llu skipped; %d of %d mutations caught)\n",
                static_cast<unsigned long long>(walks), static_cast<unsigned long long>(smt::plan_items_deferred()),
                static_cast<unsigned long long>(smt::plan_items_kept()), static_cast<unsigned long long>(smt::plan_items_skipped()),
                caught, tried);
    return 0;
}
