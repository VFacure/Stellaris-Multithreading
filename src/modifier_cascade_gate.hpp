#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature modifier_cascade_gate (Caspar; adopted from stellaris-perf by Yidhar, MIT: modifier_cascade_gate). When a
// country's modifier node is invalidated, the engine marks every node built from it dirty at once: the country's
// planets, pop groups, fleets, ships, armies, starbases and leaders, all rebuilt by the next flush. Most of the time
// the country's rebuilt modifier is the same as before, so those rebuilds change nothing.
//
// With the gate, an invalidation that comes from a reviewed call site is held: the node is rebuilt at once on the
// calling thread by the engine's own rebuild routine, and its children are invalidated the engine's way only when the
// rebuilt content differs from the content they were built from. Content is the modifier's entries (value and type)
// and its parent records (multiplier, category and the source name's own hash), compared as sets, because a rebuild
// may list the same records in another order.
//
// Hook: the cascade routine's entry. Every call that does not return to a reviewed site reaches the engine unchanged,
// with one exception: cascades of the node the gate is rebuilding on this thread are dropped. The engine makes those
// while it rebuilds, and in its own flow they find no child, because the invalidation unlinked every child first.
//
// The gate falls back to the engine's cascade whenever it cannot decide: the node's lock is taken, or its content
// cannot be read.
namespace smt {
// The most call sites one build may hold.
constexpr std::size_t cascade_gate_max_sites = 8;

// True when the routines the gate relies on, and every routine that holds a reviewed site, have their reviewed bytes.
bool cascade_gate_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the hook to the running image. Call once, before the hook is enabled.
void configure_cascade_gate(const unsigned char* base, const BuildAdapter& build) noexcept;

using InvalidateChildren = void (*)(void* node, std::uint32_t categories);
extern InvalidateChildren original_invalidate_children;
void invalidate_children_entry(void* node, std::uint32_t categories);

// The content of a node's modifier as one number; equal content gives equal numbers whatever the record order.
// False when the modifier cannot be read safely. The caller holds the node's lock.
bool cascade_gate_content(const void* node, std::uint64_t& content) noexcept;

// What the gate did since start-up. held = released + suppressed.
struct CascadeGateCounts {
    std::uint64_t held;        // invalidations held at a reviewed site
    std::uint64_t released;    // of those, the content changed: the engine's cascade ran after the rebuild
    std::uint64_t suppressed;  // of those, the content was the same: no cascade
    std::uint64_t dropped;     // cascades made by a held node's own rebuild
    std::uint64_t undecided;   // reviewed-site invalidations passed to the engine: lock taken or content unreadable
};
CascadeGateCounts cascade_gate_counts() noexcept;

// Feature modifier_coalesce (Melchior, C4; modifier_coalesce.hpp) plugs in here. Null: the gate exactly as
// described above. Set: `defer` is asked at every held invalidation before anything is read (true: return and
// leave the node to the engine), and `settle` turns the gate's verdict after its rebuild into the one acted on.
struct CascadeCoalescer {
    bool (*defer)(const void* node, std::size_t site);
    bool (*settle)(const void* node, std::size_t site, bool same, bool readable, std::uint64_t after);
};
extern const CascadeCoalescer* volatile cascade_gate_coalescer;
}
