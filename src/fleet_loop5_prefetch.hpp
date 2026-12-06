#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include <cstddef>
#include <cstdint>

// Feature fleet_loop5_prefetch (second mask word, bit 13): the micro update's fifth fleet loop reads each fleet's table
// slot and id line a few fleets ahead (research/Offload Framework.md, *The micro update outside strike craft (run O)*).
//
// Ten times a game day the micro update's fifth loop walks the fleet id list and, for each fleet, finds it in the fleet
// table (its slot, then its id at +0x30 checked against the list's) before looking it up in the combat map. In bench run
// O the main thread waited about 2.3 ms a game day on those two loads, serially: nothing read them ahead, since
// fleet_prefetch serves the third loop and micro_prefetch the first and the fourth. The loop's lookup call goes through
// a relay (fleet_loop5_prefetch_relay.S) that keeps every argument register, asks for the lines, and jumps on.
//
// The call is the one combat_map_lean redirects to its own lookup, so the two features share one write: whichever is
// on, the site holds one redirect, chosen once from both settings before anything is written.
//   only combat_map_lean:      the site calls combat_map_lean's lookup, as without this feature;
//   only fleet_loop5_prefetch: the site calls the relay, which jumps to the engine's lookup;
//   both:                      the site calls the relay, which jumps to combat_map_lean's lookup.
// So the order the two install in cannot change the final jump: there is one write, and its target is fixed before it.
//
// The stages, one fleet further ahead each: ahead 2, the fleet's table slot (its address needs no load); ahead 1, the
// fleet from that slot, checked by its id as the loop checks it, and its id line. A prefetch changes no memory and never
// faults; the relay's loads are the list within its count, the table's slot array within its capacity, and the id
// field of the object a slot names. tools/fleet_loop5_prefetch.py proves on both builds that the loop keeps its place in
// r15 and its count in r12, and that nothing in the loop body writes them but its own step.
namespace smt {
namespace fleet_loop5_prefetch_shape {
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20, slot_size = 0x10, slot_object = 0x8, fleet_id = 0x30;
constexpr std::uint32_t slot_mask = 0xffffff;
}

// True when the micro update holds its reviewed bytes and the site the engine's call of its lookup.
bool fleet_loop5_prefetch_routines_match(const unsigned char* base, const FleetLoop5PrefetchLayout& layout) noexcept;
// Arms the relay's list and table and its jump target: the engine's lookup, or `through` (combat_map_lean's lookup)
// when both features are on. Call once before the site is written.
void configure_fleet_loop5_prefetch(unsigned char* base, const FleetLoop5PrefetchLayout& layout,
                                    const void* through = nullptr) noexcept;
// The relay, for combat_map_lean's preparation to redirect the shared site to when both features are on.
const void* fleet_loop5_prefetch_relay_address() noexcept;
constexpr std::size_t fleet_loop5_prefetch_sites = 1;
// Prepares the redirect of the shared site to the relay, when combat_map_lean is off; written with the other
// redirects. 0 on failure.
std::size_t prepare_fleet_loop5_prefetch(unsigned char* base, const FleetLoop5PrefetchLayout& layout,
                                         CallRedirect (&out)[fleet_loop5_prefetch_sites]) noexcept;

// Since start-up (the activity line and the tests). Only the main thread runs the loop.
struct FleetLoop5PrefetchTotals {
    std::uint64_t calls = 0;    // lookups that went through the relay
    std::uint64_t fleets = 0;   // fleets whose id line was asked for (ahead 1)
    std::uint64_t missing = 0;  // stages that found nothing (a slot past the table, an empty or stale slot)
};
FleetLoop5PrefetchTotals fleet_loop5_prefetch_totals() noexcept;
void reset_fleet_loop5_prefetch_for_tests() noexcept;
// For tests: sees every address the relay asks for, in order (null, the default, sees nothing).
using FleetLoop5PrefetchObserver = void (*)(const unsigned char* address) noexcept;
void set_fleet_loop5_prefetch_observer(FleetLoop5PrefetchObserver observer) noexcept;
}

extern "C" {
void smt_fleet_loop5_prefetch_relay();
extern const void* smt_fleet_loop5_prefetch_target;
// Called by the relay with the loop's place (r15) and count (r12).
void smt_fleet_loop5_prefetch_ahead(std::uint64_t index, std::uint64_t count) noexcept;
}
