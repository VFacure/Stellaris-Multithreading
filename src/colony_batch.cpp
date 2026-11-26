#include "colony_batch.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <cstring>
#include <initializer_list>

namespace smt {
NodeRebuild original_node_rebuild = nullptr;
ColonyCachedValues original_colony_cached_values = nullptr;
ColonyMonthlyPass original_colony_monthly_pass = nullptr;
ModifierFlush original_modifier_flush = nullptr;

namespace {
// Written by configure_colony_batch before the hooks are enabled; read-only afterwards.
ColonyBatchLayout batch;
std::uintptr_t cached_returns[colony_batch_max_sites] = {};
std::size_t cached_return_count = 0;
std::uintptr_t group_returns[colony_batch_max_sites] = {};
std::size_t group_return_count = 0;
NodeRebuild clear_node = nullptr;
using InvalidateColony = void (*)(void* colony);
InvalidateColony invalidate_colony = nullptr;

// The colony pass running on this thread. `colony` is null when none runs.
struct Pass {
    void* colony = nullptr;
    void* node = nullptr;
    bool refresh_owed = false;  // a rebuild of the frozen node or a cached-value recomputation was dropped
    std::size_t deferred_count = 0;
    void* deferred[colony_batch_max_deferred];
};
thread_local Pass pass;

std::atomic<std::uint64_t> passes{0}, refreshed{0}, frozen_rebuilds{0}, cached_skipped{0}, groups_deferred{0}, flushes_held{0};

// pop_jobs_node_batch: where the two forced pop group rebuilds of the job assignment return to. Zero while the
// feature is off; no call returns to address zero.
std::uintptr_t job_returns[2] = {0, 0};
std::atomic<std::uint64_t> job_rebuilds_skipped{0};

bool listed(const std::uintptr_t* returns, std::size_t count, std::uintptr_t return_address) noexcept {
    for (std::size_t i = 0; i < count; ++i)
        if (returns[i] == return_address) return true;
    return false;
}

std::size_t bind_sites(std::uintptr_t image, const GuiCallSite* sites, std::size_t count, std::uint32_t call_length,
                       std::uintptr_t* returns) noexcept {
    const std::size_t kept = count < colony_batch_max_sites ? count : colony_batch_max_sites;
    for (std::size_t i = 0; i < kept; ++i) returns[i] = image + sites[i].site + call_length;
    return kept;
}

bool sites_match(const unsigned char* base, const GuiCallSite* sites, std::size_t count) noexcept {
    if (!count || count > colony_batch_max_sites) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const Routine& routine = sites[i].routine;
        if (!routine.size || !expected_code(base + routine.rva, routine.size, routine.sha256)) return false;
    }
    return true;
}

// Ends the thread's pass when the engine's routine returns, however it returns.
struct PassScope {
    ~PassScope() { pass.colony = nullptr; }
};
}

bool colony_batch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& layout = build.colony_monthly_batch;
    for (const Routine* routine : {&layout.monthly_pass, &layout.rebuild, &layout.cached_values, &layout.flush, &layout.clear,
                                   &layout.invalidate, &layout.pass_caller})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    return layout.call_length != 0 && sites_match(base, layout.cached_sites, layout.cached_site_count) &&
           sites_match(base, layout.group_sites, layout.group_site_count);
}

void configure_colony_batch(const unsigned char* base, const ColonyBatchLayout& layout) noexcept {
    batch = layout;
    const auto image = reinterpret_cast<std::uintptr_t>(base);
    cached_return_count = bind_sites(image, layout.cached_sites, layout.cached_site_count, layout.call_length, cached_returns);
    group_return_count = bind_sites(image, layout.group_sites, layout.group_site_count, layout.call_length, group_returns);
    clear_node = reinterpret_cast<NodeRebuild>(image + layout.clear.rva);
    invalidate_colony = reinterpret_cast<InvalidateColony>(image + layout.invalidate.rva);
}

void node_rebuild_entry(void* node) {
    // The hook is entered by a jump, so this is the engine caller's return address.
    const auto caller = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
    if (caller == job_returns[0] || caller == job_returns[1]) {
        job_rebuilds_skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    Pass& running = pass;
    if (running.colony) {
        if (node == running.node) {
            running.refresh_owed = true;
            frozen_rebuilds.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (running.deferred_count < colony_batch_max_deferred && listed(group_returns, group_return_count, caller)) {
            running.deferred[running.deferred_count++] = node;
            groups_deferred.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    original_node_rebuild(node);
}

std::uint64_t colony_cached_values_entry(void* colony, void* modifier) {
    Pass& running = pass;
    if (running.colony == colony &&
        listed(cached_returns, cached_return_count, reinterpret_cast<std::uintptr_t>(__builtin_return_address(0)))) {
        running.refresh_owed = true;
        cached_skipped.fetch_add(1, std::memory_order_relaxed);
        return 0;  // "nothing changed": the invalidation that would follow is made once, when the pass ends
    }
    return original_colony_cached_values(colony, modifier);
}

void modifier_flush_entry(void* manager) {
    if (pass.colony) {
        flushes_held.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    original_modifier_flush(manager);
}

std::uint64_t colony_monthly_pass_entry(void* colony, void* demography, void* randoms, void* unused) {
    Pass& running = pass;
    if (running.colony) return original_colony_monthly_pass(colony, demography, randoms, unused);
    auto* node = static_cast<unsigned char*>(colony) + batch.colony_node;
    // The node the pass's readers will see: as the engine would build it for the pass's first reader.
    original_node_rebuild(node);
    running.colony = colony;
    running.node = node;
    running.refresh_owed = false;
    running.deferred_count = 0;
    passes.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t result;
    {
        const PassScope scope;
        result = original_colony_monthly_pass(colony, demography, randoms, unused);
    }
    // What the pass put off, once, in the engine's order: the new pop groups' nodes, then the colony.
    for (std::size_t i = 0; i < running.deferred_count; ++i) original_node_rebuild(running.deferred[i]);
    if (running.refresh_owed) {
        std::uint32_t flags;
        std::memcpy(&flags, static_cast<unsigned char*>(colony) + batch.colony_flags, sizeof flags);
        if ((flags >> batch.clear_node_bit) & 1) clear_node(node);
        else original_node_rebuild(node);
        original_colony_cached_values(colony, static_cast<unsigned char*>(colony) + batch.colony_modifier);
        // Nodes rebuilt from the frozen node during the pass hold values computed from it. This marks them, and the
        // colony's node, for a rebuild from the pass's final state.
        invalidate_colony(colony);
        refreshed.fetch_add(1, std::memory_order_relaxed);
    }
    return result;
}

bool pop_jobs_node_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& layout = build.pop_jobs_node_batch;
    for (const Routine* routine : {&layout.rebuild, &layout.promotions})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    if (layout.call_length == 0 || layout.source_site == layout.created_site) return false;
    for (const std::uintptr_t site : {layout.source_site, layout.created_site})
        if (site < layout.promotions.rva || site + layout.call_length > layout.promotions.rva + layout.promotions.size) return false;
    return true;
}

void configure_pop_jobs_node_batch(const unsigned char* base, const PopJobsNodeLayout& layout) noexcept {
    const auto image = reinterpret_cast<std::uintptr_t>(base);
    job_returns[0] = image + layout.source_site + layout.call_length;
    job_returns[1] = image + layout.created_site + layout.call_length;
}

std::uint64_t pop_jobs_node_skipped() noexcept { return job_rebuilds_skipped.load(std::memory_order_relaxed); }

ColonyBatchCounts colony_batch_counts() noexcept {
    return {passes.load(std::memory_order_relaxed), refreshed.load(std::memory_order_relaxed),
            frozen_rebuilds.load(std::memory_order_relaxed), cached_skipped.load(std::memory_order_relaxed),
            groups_deferred.load(std::memory_order_relaxed), flushes_held.load(std::memory_order_relaxed)};
}
}
