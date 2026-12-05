#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include <cstddef>
#include <cstdint>

// Feature fleet_prefetch (second mask word, bit 57): the micro update's two serial fleet loops read each fleet's lines
// a few fleets ahead of the engine.
//
// Ten times a game day the micro update runs, on the main thread, two loops over every fleet that are mostly waiting on
// memory (bench run I, BENCH_2368, 2,634 fleets):
//   - the movement apply loop (in the movement routine, after its parallel passes): for every fleet's movement record
//     it calls the apply. About 97% of the fleets do not move; for them the apply checks the fleet (its flags, ship
//     count and owner) and resets the record's arrival entry. 5.0 ms a day of the main thread, of which 1.85 stall on
//     the load of the fleet's flags and about 1.7 more on the record and the fleet's other lines.
//   - the micro update's third loop: for every fleet it looks the fleet up, asks whether it is alive, reads its combat
//     part and calls the per-fleet micro step. About 2 ms a day of its own reads stall the same way.
//
// Neither loop can hand its work to the worker pool and stay exact. A moving fleet that arrives in a system fires the
// engine's on-actions in the middle of the apply loop, and script can change any later fleet there; the micro step
// runs every order type and, for a fleet in combat, moves it against the fleets it is engaged with
// (research/Offload Framework.md, item 4). What the main thread waits for is memory, so the feature takes the waiting
// away instead: each loop's call to its per-fleet routine goes through a relay that issues prefetches for the lines the
// engine will read a few fleets later, then jumps to the engine's routine.
//
// The relay is transparent. It keeps the argument registers rcx, rdx, r8, r9 and xmm0 to xmm3, and it jumps to the
// engine's routine with the engine's own stack and return address, so the routine runs exactly as the loop called it.
// A prefetch changes no memory and never faults. The loads the relay itself makes are the loop's own array or list,
// the fleet table's slot, and a record's fleet pointer: memory the engine reads in the same loop, a few fleets later.
// tools/fleet_prefetch.py proves on both builds that the loops keep their index, count and frame in the registers the
// relays read, and that nothing else in a loop's body writes them.
namespace smt {
namespace fleet_prefetch_shape {
// The movement apply loop: `mov rcx, [rbp + 8] ; mov rcx, [rcx + rbx*8] ; call apply ; inc rbx ; cmp rbx, r15 ; jl`.
constexpr std::size_t frame_records = 0x8;     // the loop's array of movement records, in the routine's frame
constexpr std::size_t record_fleet = 0x8;      // a record's fleet
// What the apply reads first: the record's fleet pointer and its state and arrival entry, then the fleet's flags, ship
// counts, kind and owner (the check), and the flags again.
constexpr std::size_t record_fields[] = {0x8, 0x180, 0x19f};
constexpr std::size_t apply_fleet_fields[] = {0x1268, 0x32c, 0x1340, 0x1280, 0x44c};
// The micro update's third loop: `mov rax, [list] ; mov r8d, [rax + rdi*4]` ... `call step` ... `inc rdi ; cmp rdi, r15`.
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20, slot_size = 0x10, slot_object = 0x8, fleet_id = 0x30;
constexpr std::uint32_t slot_mask = 0xffffff;
// What the loop and the step read of a fleet: its id and vtable, its ship count, its combat part (the engagement list
// and its count, the fleet's own pointer), its orders, and its flags.
constexpr std::size_t step_fleet_fields[] = {0x30, 0x32c, 0x7b4, 0x810, 0x1224, 0x1268};
// How many fleets ahead the fleet's lines are asked for; a record's line is asked for twice as far ahead, so its fleet
// pointer is in the cache when the fleet's lines are asked for.
constexpr std::uint64_t distance = 4;
}

// True when the four routines hold their reviewed bytes and each call site holds its reviewed call.
bool fleet_prefetch_routines_match(const unsigned char* base, const FleetPrefetchLayout& layout) noexcept;
// Arms the relays' targets and the globals the step loop's relay reads; call once before the sites are written.
void configure_fleet_prefetch(unsigned char* base, const FleetPrefetchLayout& layout) noexcept;
// Prepares the two call redirects (call_redirect.hpp) into `out`; written with the other redirects. 0 on failure.
constexpr std::size_t fleet_prefetch_sites = 2;
std::size_t prepare_fleet_prefetch(unsigned char* base, const FleetPrefetchLayout& layout,
                                   CallRedirect (&out)[fleet_prefetch_sites]) noexcept;

// Since start-up (the activity line and the tests). Written by the main thread only.
struct FleetPrefetchTotals {
    std::uint64_t apply_calls = 0;      // apply calls that went through the relay
    std::uint64_t apply_ahead = 0;      // of them, calls that asked for a later fleet's lines
    std::uint64_t step_calls = 0;       // micro step calls that went through the relay
    std::uint64_t step_ahead = 0;       // of them, calls that asked for a later fleet's lines
    std::uint64_t step_missing = 0;     // calls whose later fleet was not in the table (nothing asked)
};
FleetPrefetchTotals fleet_prefetch_totals() noexcept;
// For tests: the counters start over.
void reset_fleet_prefetch_for_tests() noexcept;
// For tests: sees every address a relay asks for, in order (null, the default, sees nothing).
using FleetPrefetchObserver = void (*)(const unsigned char* address) noexcept;
void set_fleet_prefetch_observer(FleetPrefetchObserver observer) noexcept;
}

// The relays (fleet_prefetch_relay.S) and what they call. The relays are entered by the loops' redirected calls.
extern "C" {
void smt_fleet_prefetch_apply_relay();
void smt_fleet_prefetch_step_relay();
// What the relays jump to once the prefetches are issued: the engine's apply and micro step.
extern const void* smt_fleet_prefetch_apply_target;
extern const void* smt_fleet_prefetch_step_target;
// Called by the relays with the loop's index and count (and, for the apply loop, the routine's frame pointer).
void smt_fleet_prefetch_apply_ahead(std::uint64_t index, std::uint64_t count, const unsigned char* frame) noexcept;
void smt_fleet_prefetch_step_ahead(std::uint64_t index, std::uint64_t count) noexcept;
}
