#include "ai_build_plan.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "smt_api.hpp"
#include <atomic>
#include <cstring>
#include <vector>

namespace smt {
PlanWalk original_plan_walk = nullptr;

namespace {
// Written once by configure_ai_build_plan before any hook is written, then only read.
const unsigned char* image = nullptr;
AiBuildPlanLayout bound{};
std::atomic<std::uint64_t> walks{0}, deferred{0}, kept{0}, skipped{0};

template <class T> T load(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }
template <class T> void store(unsigned char* at, T v) noexcept { std::memcpy(at, &v, sizeof v); }

// The plan's 16-byte item: {CBuildableBase*, weight}.
struct Item { unsigned char* buildable; std::int64_t weight; };
static_assert(sizeof(Item) == 16);

bool site_matches(const unsigned char* base, const MidSite& site) noexcept {
    return site.length >= mid_hook_min_length && site.length <= mid_hook_max_length && site.routine.size &&
           site.site >= site.routine.rva && site.site + site.length <= site.routine.rva + site.routine.size &&
           expected_code(base + site.routine.rva, site.routine.size, site.routine.sha256) &&
           std::memcmp(base + site.site, site.original, site.length) == 0;
}

bool routine_holds(const unsigned char* base, const Routine& r) noexcept {
    return r.size && expected_code(base + r.rva, r.size, r.sha256);
}

const unsigned char* null_buildable() noexcept { return load<const unsigned char*>(image + bound.null_buildable_rva); }

// The item check's own first two tests: the colony resolves and is usable, and builds nothing yet.
bool blocked(unsigned char* buildable) noexcept {
    if (buildable == null_buildable()) return true;
    using Resolve = unsigned char* (*)(unsigned char*);
    using Test = bool (*)(unsigned char*);
    unsigned char* colony = reinterpret_cast<Resolve>(const_cast<unsigned char*>(image + bound.resolve_colony.rva))(buildable);
    if (!colony) return true;
    unsigned char* sub = colony + bound.colony_check_object;
    const auto usable = load<Test>(load<const unsigned char*>(sub) + bound.colony_check_slot);
    if (!usable(sub)) return true;
    return reinterpret_cast<Test>(const_cast<unsigned char*>(image + bound.has_queued.rva))(colony);
}

// The plan array of a minister, or null.
unsigned char* plan_of(void* minister) noexcept {
    auto* strategy = load<unsigned char*>(static_cast<unsigned char*>(minister) + bound.strategy);
    return strategy ? strategy + bound.plan : nullptr;
}
}

bool ai_build_plan_match(const unsigned char* base, const AiBuildPlanLayout& l, std::uint64_t features) noexcept {
    if (!(features & (ai_build_plan_keep | ai_build_plan_skip))) return true;
    if (l.item_size != sizeof(Item)) return false;
    if ((features & ai_build_plan_keep) &&
        (!routine_holds(base, l.walk) || !routine_holds(base, l.clear) || !routine_holds(base, l.check) ||
         !routine_holds(base, l.resolve_colony) || !routine_holds(base, l.has_queued) || !routine_holds(base, l.create_plan) ||
         !site_matches(base, l.keep)))
        return false;
    if ((features & ai_build_plan_skip) && (!routine_holds(base, l.check) || !site_matches(base, l.skip))) return false;
    return true;
}

void configure_ai_build_plan(const unsigned char* base, const AiBuildPlanLayout& layout) noexcept {
    bound = layout;
    image = base;
}

std::size_t ai_build_plan_specs(unsigned char* base, const AiBuildPlanLayout& l, std::uint64_t features, MidHookSpec* out) noexcept {
    std::size_t n = 0;
    const auto spec = [&](const MidSite& site, MidHandler handler) {
        MidHookSpec s;
        s.site = base + site.site;
        s.length = site.length;
        s.original = site.original;
        s.handler = handler;
        return s;
    };
    if (features & ai_build_plan_keep) {
        out[n] = spec(l.keep, &plan_keep_handler);
        out[n].continuations[0] = base + l.keep_resume;
        ++n;
    }
    if (features & ai_build_plan_skip) {
        out[n] = spec(l.skip, &plan_skip_handler);
        out[n].continuations[0] = base + l.skip_passed;
        out[n].continuations[1] = base + l.skip_failed;
        out[n].continuation_count = 2;
        ++n;
    }
    return n;
}

std::size_t defer_blocked_plan_items(void* minister) noexcept {
    if (!image || !minister) return 0;
    unsigned char* plan = plan_of(minister);
    if (!plan) return 0;
    const auto count = load<std::int32_t>(plan + bound.array_count);
    auto* items = load<Item*>(plan + bound.array_data);
    if (count <= 0 || !items) return 0;
    thread_local std::vector<Item> spill;
    try { if (spill.size() < static_cast<std::size_t>(count)) spill.resize(static_cast<std::size_t>(count)); }
    catch (...) { return 0; }  // no memory: the engine's walk as it is
    std::size_t front = 0, back = 0;
    for (std::int32_t i = 0; i < count; ++i) {
        const Item item = items[i];
        if (item.buildable && blocked(item.buildable)) spill[back++] = item;
        else items[front++] = item;
    }
    if (back) std::memcpy(items + front, spill.data(), back * sizeof(Item));
    walks.fetch_add(1, std::memory_order_relaxed);
    deferred.fetch_add(back, std::memory_order_relaxed);
    return back;
}

void plan_walk_entry(void* minister) {
    defer_blocked_plan_items(minister);
    original_plan_walk(minister);
}

// The run: mov rcx,[rsp+SLOT] ; call Clear (the walk's end; its epilogue follows). Keeps what the walk did not order.
void plan_keep_handler(MidContext& c) noexcept {
    auto* plan = load<unsigned char*>(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsp]) + bound.frame_slot);
    c.gpr[MidContext::rcx] = reinterpret_cast<std::uint64_t>(plan);
    const auto count = load<std::int32_t>(plan + bound.array_count);
    auto* items = load<Item*>(plan + bound.array_data);
    const unsigned char* none = null_buildable();
    std::int32_t left = 0;
    for (std::int32_t i = 0; i < count; ++i)
        if (items[i].buildable && items[i].buildable != none) items[left++] = items[i];
    store<std::int32_t>(plan + bound.array_count, left < 0 ? 0 : left);
    kept.fetch_add(static_cast<std::uint64_t>(left), std::memory_order_relaxed);
}

namespace {
// The activity summary (feature_activity.hpp). ai_build_plan_keep: plan items kept at the walk's end and blocked items
// moved behind the rest, over the walks (read from the counts below). ai_build_plan_skip: items passed over, and items
// the walk could order.
void read_keep_activity(std::uint64_t (&t)[activity_slots]) noexcept;
ActivityCounter keep_activity{"ai_build_plan_keep", ai_build_plan_keep,
                              {{activity_work, "plan items kept for the month"},
                               {activity_work, "blocked items moved to the end"},
                               {activity_other, "plan walks"}},
                              &read_keep_activity};
ActivityCounter skip_activity{"ai_build_plan_skip", ai_build_plan_skip,
                              {{activity_work, "items passed over"}, {activity_other, "items the walk could order"}}};
}

// The run: je end (the item check failed when ZF is set). Continuation 1 is the loop's continue.
void plan_skip_handler(MidContext& c) noexcept {
    constexpr std::uint64_t zero_flag = 0x40;
    if (c.rflags & zero_flag) {
        c.continuation = 1;
        skipped.fetch_add(1, std::memory_order_relaxed);
        skip_activity.add(0);
    } else {
        c.continuation = 0;
        skip_activity.add(1);
    }
}

std::uint64_t plan_walks() noexcept { return walks.load(std::memory_order_relaxed); }
std::uint64_t plan_items_deferred() noexcept { return deferred.load(std::memory_order_relaxed); }
std::uint64_t plan_items_kept() noexcept { return kept.load(std::memory_order_relaxed); }
std::uint64_t plan_items_skipped() noexcept { return skipped.load(std::memory_order_relaxed); }
}

namespace smt {
namespace {
void read_keep_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    t[0] = plan_items_kept();
    t[1] = plan_items_deferred();
    t[2] = plan_walks();
}
}
}
