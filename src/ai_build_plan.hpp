#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// The AI build plan pair (Melchior, M-59; backlog P4). Adopted from stellaris-engine-fixes by Anodarai (MIT,
// https://github.com/Anodarai/stellaris-engine-fixes: build_plan_keep, build_plan_skip_unaffordable) and re-implemented
// on the reviewed 4.6.0 sites (tools/ai_build_plan.py). They change how the AI builds, never a save.
//
// The AI's weekly update walks the build plan its monthly update made (CAIInteriorMinister::
// BuildAndUpgradeDistrictsAndBuildings): it orders items from the top until one fails its check, then deletes every
// item left, so the plan lasts one week of a month and one unaffordable item blocks everything below it.
//
// - ai_build_plan_keep: before the walk, items whose colony is unusable or already builds something go to the end of
//   the plan, in their order (tested with the engine's own ResolveColony, usable virtual and HasQueued). The walk's
//   closing `mov rcx,[rsp+SLOT] ; call Clear` is a mid-routine run: its handler drops what the walk ordered (the null
//   slots) and the null buildable and keeps the rest for the next week, instead of deleting it. The monthly
//   CreateBuildPlan clears the plan before it makes a new one, so nothing outlives the AI's month.
// - ai_build_plan_skip: the walk's `je end` taken when an item fails its check is a mid-routine run that continues at
//   the loop's own continue instead, so the walk passes over that item.
namespace smt {
// True when every routine the requested features name holds its reviewed bytes and each run its original bytes.
bool ai_build_plan_match(const unsigned char* base, const AiBuildPlanLayout& layout, std::uint64_t features) noexcept;
// Binds the layout. Call before ai_build_plan_specs and before the walk is hooked.
void configure_ai_build_plan(const unsigned char* base, const AiBuildPlanLayout& layout) noexcept;
// The mid hooks of the requested features (keep: 1, skip: 1), in `out` (room for 2); their count.
std::size_t ai_build_plan_specs(unsigned char* base, const AiBuildPlanLayout& layout, std::uint64_t features, MidHookSpec* out) noexcept;

// The handlers (tests run them through real stubs).
void plan_keep_handler(MidContext& context) noexcept;
void plan_skip_handler(MidContext& context) noexcept;

// The walk's entry (ai_build_plan_keep only): defers the blocked items, then runs the engine's walk. MinHook fills the
// trampoline.
using PlanWalk = void (*)(void* minister);
extern PlanWalk original_plan_walk;
void plan_walk_entry(void* minister);
// Moves the minister's blocked items to the end of its plan, in their order; how many moved.
std::size_t defer_blocked_plan_items(void* minister) noexcept;

// Diagnostics: walks seen, items deferred, items kept past a walk, items the walk passed over.
std::uint64_t plan_walks() noexcept;
std::uint64_t plan_items_deferred() noexcept;
std::uint64_t plan_items_kept() noexcept;
std::uint64_t plan_items_skipped() noexcept;
}
