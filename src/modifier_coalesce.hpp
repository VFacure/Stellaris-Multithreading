#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature modifier_coalesce (Melchior, backlog task C4), built on Caspar's modifier_cascade_gate (2^22). An AI
// country's modifier node is invalidated many times a day at the gate's held sites, and the gate rebuilds it at
// every one of them. With this feature, the first held invalidation of an AI country's node on a game day goes
// through the gate as before. Every later one that day is left to the engine as it stands at that moment: the site
// has set the node's dirty byte and then enqueues it, so the engine rebuilds it once, when the flush or a reader
// needs it. However many times the node is invalidated that day, it is rebuilt once more, not once per invalidation.
//
// What the children see. The gate's cascade is skipped for those later invalidations, so a child built from the
// country (planet, fleet, ship, ...) may keep content from earlier in the day; the engine's own rebuild still sends
// its category-masked cascades to the children. On the next held invalidation of a later day, the gate compares the
// rebuilt content not only with the content just before it but also with the content the children were last left
// with, and cascades when either differs. So a child is at most about a day behind its AI country, and only when
// the country's modifier changed after its first invalidation of the day. Human countries, nodes that do not belong
// to a country in the registry, and unknown dates keep the gate's behaviour exactly (owner, 2026-11-25: only the
// player's empire needs day-by-day precision).
//
// Where the country is: each held site's routine sets the node from the country by `lea rbx,[rcx+X]` or
// `add rbx,X` before `mov rcx,rbx ; call cascade`. The gate pins those routines' bytes by hash, so the offsets are
// read from them at start-up; tools/modifier_coalesce.py finds the same offsets on the executable.
namespace smt {
// The node's offset inside its country for each held site, read from the site routine's reviewed bytes
// (`code` is the routine, `site` the call's offset in it). Zero when the pattern is not there.
std::size_t coalesce_node_offset(const unsigned char* code, std::size_t size, std::size_t site) noexcept;

// Binds the feature to the running image. False (and nothing is bound) when a held site's offset cannot be read.
bool configure_modifier_coalesce(const unsigned char* base, const BuildAdapter& build) noexcept;

// The gate asks this for a held invalidation at held site `site`, before it reads anything. True: the node belongs to
// an AI country and was settled by the gate earlier today; the gate returns and leaves the node to the engine.
bool coalesce_defer(const void* node, std::size_t site) noexcept;

// The gate asks this after its rebuild. `same` is its own verdict (content readable and unchanged); `after` the
// rebuilt content when `readable`. Returns the verdict to act on: for an AI country's node, `same` only when `after`
// also equals the content the children were last left with. Records today's settlement.
bool coalesce_settle(const void* node, std::size_t site, bool same, bool readable, std::uint64_t after) noexcept;

// Forgets every recorded settlement and unbinds (tests; the multiplayer latch disables the gate's hook itself).
void reset_modifier_coalesce() noexcept;

struct CoalesceCounts {
    std::uint64_t deferred;    // held invalidations left to the engine: already settled today
    std::uint64_t settled;     // gate rebuilds of AI country nodes recorded
    std::uint64_t caught_up;   // of those, the gate saw no change but the children were behind: cascaded
};
CoalesceCounts coalesce_counts() noexcept;
}
