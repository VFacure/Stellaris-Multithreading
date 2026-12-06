#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>

// Feature micro_prefetch (second mask word, bit 62): the micro update's other serial loops read their fleets' and ships'
// lines a few items ahead of the engine, as fleet_prefetch does for its two loops.
//
// Ten times a game day the micro update runs, on the main thread, loops over every fleet and every ship that mostly
// wait on memory (bench run M, BENCH_2368, 1.4.6; ms per game day of the main thread):
//   - the first loop, engagements (about 3 to 4): for every fleet it looks the fleet up, asks whether it is alive, reads
//     its flags and ship counts and calls the engagement update, which reads the fleet's combat state and returns at
//     once for a fleet that is not engaged;
//   - the list of alive ships (about 2): for every ship id of the game state it looks the ship up, asks whether it is
//     alive and pushes it on the list the ship loop walks;
//   - the ship loop (about 6 of its own, besides the step): for every ship it reads the ship's fleet, asks the fleet and
//     the ship whether they are alive, reads the ship's flags and calls the step, then counts the ship's timer down.
//     With ship_step_skip on, the skip's serve run sits right before the step call and reads the fleet again.
// None of these can be handed to the worker pool and stay exact: the engagement update changes the engaged fleets and
// the list the next loop works through, and the ship loop's ships in combat fire and launch craft in the engine's order.
// What the main thread waits for is memory, so the feature takes the waiting away:
//   - the first loop's call of the engagement update and the alive list's call of its push go through relays
//     (micro_prefetch_relay.S) that issue prefetches and jump to the engine's routine, as fleet_prefetch's relays do;
//   - in the ship loop, the skip's serve run asks for the lines of the ship the distance ahead and of its fleet, from the
//     walk's entry (ship_step_skip.hpp, configure_ship_prefetch); it needs ship_step_skip.
// Each relay asks in two stages, so it never waits itself: the table slot of the item twice the distance ahead (its
// address needs no load the relay has not made earlier), and the object of the item the distance ahead, read from the
// slot it asked for a distance earlier.
//
// The relays are transparent: they keep rcx, rdx, r8, r9 and xmm0 to xmm3, and jump to the engine's routine with the
// engine's own stack and return address. A prefetch changes no memory and never faults. The relays' own loads are the
// loop's id list, the table object and its slot array: memory the engine reads in the same loop, a few items later.
// tools/micro_prefetch.py proves on both builds that the loops keep their index and count (or cursor and end) in the
// registers the relays read, and that nothing else in a loop's body writes them.
namespace smt {
namespace micro_prefetch_shape {
// The first loop: `mov rax, [list] ; mov r8d, [rax + rdi*4]` ... `call engage` ... `inc rdi ; cmp rdi, r15 ; jl`.
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20, slot_size = 0x10, slot_object = 0x8;
constexpr std::uint32_t slot_mask = 0xffffff;
// What the loop and the engagement update wait for of a fleet (run M's samples): its ship counts, its combat state
// (the engagement update reads the state at +0x690 of the fleet its combat part names, which is the fleet itself unless
// the fleet is merged), the combat part's pointer and its reinforcement counts. The lines of its kind, id and flags are
// read too, but the fleet list's pass has just loaded them (one sample each in run M): every line asked for takes a
// fill buffer the loop's own misses need, so they are not asked for.
constexpr std::size_t engage_fleet_fields[] = {0x32c, 0x690, 0x810, 0x1340};
// The alive list's loop: `mov eax, [rdi]` ... `call push` ... `add rdi, 4 ; cmp rdi, r15 ; jne`. A ship's id and kind.
constexpr std::size_t alive_ship_fields[] = {0x18};
// How many items ahead an object's lines are asked for; its slot is asked for twice as far ahead.
constexpr std::uint64_t distance = 4;
}

// True when the micro update holds its reviewed bytes and each call site holds its reviewed call.
bool micro_prefetch_routines_match(const unsigned char* base, const MicroPrefetchLayout& layout) noexcept;
// Arms the relays' targets and the globals they read; call once before the sites are written.
void configure_micro_prefetch(unsigned char* base, const MicroPrefetchLayout& layout) noexcept;
// Prepares the two call redirects (call_redirect.hpp) into `out`; written with the other redirects. 0 on failure.
constexpr std::size_t micro_prefetch_sites = 2;
std::size_t prepare_micro_prefetch(unsigned char* base, const MicroPrefetchLayout& layout,
                                   CallRedirect (&out)[micro_prefetch_sites]) noexcept;
// The ship loop's count of ships read ahead, which ship_step_skip's serve run adds to (configure_ship_prefetch).
std::atomic<std::uint64_t>* micro_prefetch_ship_counter() noexcept;

// Since start-up (the activity line and the tests). Written by the main thread only.
struct MicroPrefetchTotals {
    std::uint64_t engage_calls = 0;     // engagement update calls that went through the relay
    std::uint64_t engage_ahead = 0;     // of them, calls that asked for a later fleet's lines
    std::uint64_t alive_calls = 0;      // alive list pushes that went through the relay
    std::uint64_t alive_ahead = 0;      // of them, calls that asked for a later ship's lines
    std::uint64_t missing = 0;          // calls whose later item was not in its table (its slot alone was asked for)
    std::uint64_t ships_ahead = 0;      // ships of the ship loop read ahead by the serve run
};
MicroPrefetchTotals micro_prefetch_totals() noexcept;
// For tests: the counters start over.
void reset_micro_prefetch_for_tests() noexcept;
// For tests: sees every address a relay asks for, in order (null, the default, sees nothing).
using MicroPrefetchObserver = void (*)(const unsigned char* address) noexcept;
void set_micro_prefetch_observer(MicroPrefetchObserver observer) noexcept;
}

// The relays (micro_prefetch_relay.S) and what they call. The relays are entered by the loops' redirected calls.
extern "C" {
void smt_micro_prefetch_engage_relay();
void smt_micro_prefetch_alive_relay();
// What the relays jump to once the prefetches are issued: the engine's engagement update and the list's push.
extern const void* smt_micro_prefetch_engage_target;
extern const void* smt_micro_prefetch_alive_target;
// Called by the relays with the first loop's index and count, and with the alive list loop's cursor and end.
void smt_micro_prefetch_engage_ahead(std::uint64_t index, std::uint64_t count) noexcept;
void smt_micro_prefetch_alive_ahead(const std::uint32_t* cursor, const std::uint32_t* end) noexcept;
}
