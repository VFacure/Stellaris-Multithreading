#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature colony_monthly_batch (Caspar; adopted from stellaris-perf by Yidhar, MIT: colony_monthly_batch, their
// default mode). A colony's monthly pass applies growth, migration, assembly and decline one pop group at a time. The
// amounts were computed before the pass. Every change invalidates the colony's modifier node, and the next reader
// rebuilds it: the triggers of the events the change fires, the refresh the engine forces after each change, a new pop
// group's refresh. The modifier manager's flush also runs inside the pass.
//
// With the batch, while a colony's pass runs on a thread:
//
// - the colony's own node is frozen. It is rebuilt once when the pass begins, and every later rebuild request for it
//   on that thread is dropped, so each reader inside the pass sees the node as it was when the pass began;
// - the cached values the engine recomputes after each change (at the reviewed call sites) are left alone;
// - the modifier manager's flush is held. Its pending mark stays set, so the next flush after the pass does the work.
//
// Every other node, a pop group's included, is rebuilt when the engine asks, from the frozen colony node. When the
// pass ends, if anything of the colony's was dropped, its node is rebuilt, its cached values are recomputed, and the
// colony is invalidated, so what was built from the frozen node inside the pass is rebuilt from the fresh one.
//
// After the engine's call for an object returns, the batch names no object but the colony. An earlier version put a
// pop group's rebuild off to the end of the pass and named the group's node by address then, so a group freed inside
// the pass was rebuilt from freed memory (I11, research/I11 Crash.md). The reviewed pop group sites stay in the layout
// and stay hash-checked: the test runs the engine's add-size and move-size routines that hold them, and the batch
// must leave their rebuilds where the engine puts them.
//
// What differs from the engine: a reader inside the pass sees the colony's modifier and cached values from the start
// of the pass, not from after the pass's latest change.
//
// Hooks: the pass, the node rebuild routine, the cached-values routine and the manager's flush. A pass that starts
// while another runs on the same thread runs as the engine's. Other threads are never affected.
namespace smt {
// The most call sites of one kind a build may list.
constexpr std::size_t colony_batch_max_sites = 4;

// True when every routine the batch hooks or calls, and every routine that holds a reviewed site, has its reviewed
// bytes.
bool colony_batch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the hooks to the running image. Call once, before the hooks are enabled.
void configure_colony_batch(const unsigned char* base, const ColonyBatchLayout& layout) noexcept;

using NodeRebuild = void (*)(void* node);
using ColonyCachedValues = std::uint64_t (*)(void* colony, void* modifier);
// The pass takes three arguments; the fourth register travels on untouched.
using ColonyMonthlyPass = std::uint64_t (*)(void* colony, void* demography, void* randoms, void* unused);
using ModifierFlush = void (*)(void* manager);
extern NodeRebuild original_node_rebuild;
extern ColonyCachedValues original_colony_cached_values;
extern ColonyMonthlyPass original_colony_monthly_pass;
extern ModifierFlush original_modifier_flush;
void node_rebuild_entry(void* node);
std::uint64_t colony_cached_values_entry(void* colony, void* modifier);
std::uint64_t colony_monthly_pass_entry(void* colony, void* demography, void* randoms, void* unused);
void modifier_flush_entry(void* manager);

// Feature pop_jobs_node_batch (Caspar; adopted from stellaris-perf by Yidhar, MIT: pop_jobs_node_batch, their default
// mode). When the pop-job assignment promotes pops into a pop group it had to create, the engine rebuilds the source
// group's node and the new group's node at once. Each of those rebuilds the colony's and the planet's node first.
// With this feature the two rebuild calls at the reviewed sites are skipped. The nodes stay dirty, and their next
// reader rebuilds them, as it does for any node the engine invalidates.
//
// It shares the node rebuild hook with the colony batch: a call that returns to one of the two reviewed sites is
// dropped, whatever the thread; every other call is untouched by this feature.
//
// True when the rebuild routine and the routine that holds both sites have their reviewed bytes.
bool pop_jobs_node_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the two sites to the running image. Call once, before the rebuild hook is enabled.
void configure_pop_jobs_node_batch(const unsigned char* base, const PopJobsNodeLayout& layout) noexcept;
// Rebuild calls skipped at the two sites since start-up.
std::uint64_t pop_jobs_node_skipped() noexcept;

// What the batch did since start-up.
struct ColonyBatchCounts {
    std::uint64_t passes;           // colony passes run with the batch
    std::uint64_t refreshed;        // of those, passes that ended with the colony's one refresh
    std::uint64_t frozen_rebuilds;  // rebuild requests for the frozen node, dropped
    std::uint64_t cached_skipped;   // cached-value recomputations left to the end of the pass
    std::uint64_t flushes_held;     // manager flushes held during a pass
};
ColonyBatchCounts colony_batch_counts() noexcept;
}
