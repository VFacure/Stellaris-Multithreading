#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature ship_step_skip (second mask word, bit 52): an offload of shape 1 (offload.hpp) in the micro update.
//
// Every micro update runs a serial loop over every live ship. For a ship whose fleet is alive and whose step flags
// allow it, the loop calls the per-ship step. The step finds the ship's fleet, notes whether the fleet is in combat,
// and walks the ship's component groups: in combat it fires each group's weapons, and always it calls the hangar update
// on each of the group's hangars. For a ship out of combat whose groups hold no hangar the step changes nothing: with
// the combat byte clear it writes only its own stack, and its one call is inside the loop over a group's hangars
// (tools/ship_step_skip.py proves both on the step's instructions). Its cost is the walk itself: the fleet, the
// fleet's combat part and every group, each a cache miss.
//
// The feature makes that walk on the worker pool, right before the loop, for every ship in the loop's list, and the
// loop skips the step call for a ship the walk found out of combat and without a hangar:
//   prepare  (the loop's set-up)          one offloaded pass: each ship's fleet, combat state and hangar count
//   serve    (the last flag test before the step call)
//                                         a ship whose entry says "no hangar, out of combat", and whose fleet is still
//                                         out of combat now, skips the call
//
// What keeps an entry valid from the walk to the call:
//   - the workers run while the main thread waits in the prepare run, after the engine's own per-ship pass has
//     joined, and they only read;
//   - combat can begin inside the loop (an earlier ship's weapons), so serve reads the fleet's combat state again at
//     the call, from lines the loop has just loaded;
//   - nothing in the loop changes a ship's groups or their hangar counts. Engine-checked passes watch that rule in the
//     running game: on them nothing is skipped, and at each call the main thread walks the ship again and compares the
//     hangar count with the entry's. A difference turns the feature off for the session, with a log line.
// The framework's own check compares the workers' entries with a serial run of the same walk on its checked passes.
namespace smt {
// The loop's and the step's instruction shape (tools/ship_step_skip.py pins it on each build and compares every line
// these were read from).
namespace ship_step_shape {
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20;            // an object table: slot array, its capacity
constexpr std::size_t slot_size = 16, slot_object = 8;                      // a slot: the object pointer
constexpr std::uint32_t slot_mask = 0xffffff;                               // an id's slot index
constexpr std::size_t ship_fleet_id = 0xa58, ship_groups = 0xa70, ship_group_count = 0xa7c;
constexpr std::size_t fleet_id = 0x30, fleet_combat = 0x810, fleet_engaged = 0x7b4, combat_participants = 0x32c;
constexpr std::size_t group_hangar_count = 0x7c;
// The loop's own reads of a ship and its fleet: the workers load them too, so the loop finds them in the shared cache.
constexpr std::size_t ship_kind = 0x20, ship_flags = 0x510, ship_counter = 0xb1c, fleet_kind = 0x18;
}
constexpr std::uint32_t ship_step_check_first = 64, ship_step_check_every = 64;

// What the walk found for one ship (the same as the step would find).
enum class ShipStepState : std::uint32_t { unknown = 0, no_op = 1, in_combat = 2, hangars = 3 };
// The walk: the step's own reads, without its writes. `fleets` is the fleet table, `null_fleet` the engine's stand-in.
ShipStepState classify_ship_step(const unsigned char* ship, const unsigned char* fleets, const unsigned char* null_fleet) noexcept;

// True when the micro update and the step hold their reviewed bytes and each run holds its reviewed original bytes
// inside the micro update.
bool ship_step_skip_routines_match(const unsigned char* base, const ShipStepSkipLayout& layout) noexcept;
// Arms the feature; call once before the runs are written.
void configure_ship_step_skip(unsigned char* base, const ShipStepSkipLayout& layout) noexcept;
// The two mid-routine hooks, for prepare_mid_hooks.
constexpr std::size_t ship_step_skip_runs = 2;
std::size_t ship_step_skip_specs(unsigned char* base, const ShipStepSkipLayout& layout,
                                 MidHookSpec (&specs)[ship_step_skip_runs]) noexcept;

// Since start-up (the activity line and the tests).
struct ShipStepSkipTotals {
    std::uint64_t skipped = 0;          // step calls skipped: out of combat, no hangar
    std::uint64_t passes = 0;           // passes whose ships the workers walked
    std::uint64_t passes_declined = 0;  // passes the framework handed back (too few ships, site not active)
    std::uint64_t engine_checked = 0;   // steps the engine ran on an engine-checked pass, the walk equal to the entry's
    std::uint64_t in_combat = 0;        // steps the engine ran: the fleet was in combat at the call
    std::uint64_t hangars = 0;          // steps the engine ran: the ship holds a hangar
    std::uint64_t combat_began = 0;     // entries "out of combat" whose fleet was in combat at the call
    std::uint64_t no_entry = 0;         // steps of a ship without a usable entry (another ship, another pass, none)
    std::uint64_t mismatches = 0;       // engine-checked: the walk at the call differed from the entry (the feature ends)
};
ShipStepSkipTotals ship_step_skip_totals() noexcept;
// Whether the feature still skips (false once a check failed or the framework stepped it aside).
bool ship_step_skip_active() noexcept;
// For tests: the checks' schedule starts over and the site is active again.
void reset_ship_step_skip_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;
}
