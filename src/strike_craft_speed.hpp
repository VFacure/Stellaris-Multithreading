#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature strike_craft_speed (second mask word, bit 50): the offload framework's pilot (offload.hpp, shape 1).
//
// Every micro update the strike craft manager runs a serial loop over every strike craft and missile, last first, and
// calls the per-craft update for each one that is alive. The update opens by computing the craft's top speed: it finds
// the craft's ship, takes the ship's modifier container from a getter, scans the container once per speed modifier of
// the craft's type and once more for one fixed modifier, and scales the type's base speed in fixed point. Then it
// limits the craft's speed to one step of acceleration, looks its target up, and returns unless the target is in range.
//
// The top speed reads only the ship's modifier container, the craft's type and the modifier definitions. This feature
// computes it for every craft on the worker pool, right before the loop, and the update takes it from a table:
//   prepare  (manager, the loop's set-up)   one offloaded pass: each craft's speed into the table
//   serve    (update, after the getter)     a craft with a table entry skips the engine's computation
//   check    (update, the speed's first use) a speed the engine computed is compared with the table's
//   hit      (update, a target in range)    marks the pass: from here on the table is watched (below)
//   end      (manager, the epilogue)        ends the pass
//
// What keeps the table equal to the engine's own computation:
//   - the workers run while the main thread waits in the prepare run, between the engine's own parallel pass and its
//     serial loop, and the engine's parallel pass makes the same reads on its own workers (the ship lookup and the
//     container getter);
//   - a served craft must still have the id, the container and the type its entry was computed from;
//   - a craft in range of its target runs the update's second half, which hits ships and can run script, and the loop
//     removes dead craft. Either could change a ship's modifiers under the table. On the canon save's bench year
//     (research/private/bench/runs/G, 2026-12-05) the engine computed every speed after the first hit or removal of a
//     pass, 22.0 million of them, and each equalled the table's. So the table is served after a hit too, and the rule
//     is watched instead: one such craft in strike_recheck_every is left to the engine and compared. The first speed
//     that differs after a hit, for a craft whose container is still the one its entry was computed from, brings the
//     strict rule back for the session, with a log line: from the first hit or removal of a pass, the rest of that
//     pass is the engine's own.
// Two more checks run in the game. The framework computes checked passes both ways, on the workers and serially, and
// compares them. On engine-checked passes (the first passes, then one in strike_check_every) nothing is served: the
// engine computes every speed and each is compared with the table's. A difference before any hit turns the feature
// off for the session, with a log line; the engine's value is the one used.
namespace smt {
// The strike craft manager's and update's instruction shape (tools/strike_craft_speed.py pins it on each build and
// compares every line these were read from).
namespace strike_shape {
constexpr std::size_t manager_ids = 0x10, manager_count = 0x1c;             // the manager: craft id array, its count
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20;            // an object table: slot array, its capacity
constexpr std::size_t slot_size = 16, slot_object = 8;                      // a slot: the object pointer
constexpr std::uint32_t slot_mask = 0xffffff;                               // an id's slot index
constexpr std::size_t craft_id = 8, craft_ship = 0xc0, craft_type = 0x130, craft_speed = 0x80;
constexpr std::size_t craft_dead = 0x154, craft_returned = 0x155;           // either set: the loop does not update it
constexpr std::size_t ship_id = 0x18, ship_modifiers = 0x40, modifiers_getter_slot = 0x90;
constexpr std::size_t container_ids = 0x10, container_count = 0x1c, container_values = 0x38, value_size = 16;
constexpr std::size_t type_modifiers = 0x838, type_modifier_count = 0x844, type_modifier_size = 0x48,
                      type_modifier_id = 0x3c, type_base_speed = 0x1190;
constexpr std::size_t definition_size = 0xb0, definition_flags = 0xa8;
constexpr std::uint32_t definition_clamped_bit = 5;                          // the value is limited to 0..one
constexpr std::int32_t fixed_modifier = 0x1be;                               // the modifier looked up after the type's
constexpr std::int64_t one = 100000, least_divisor = 5000;                   // fixed point: 100000 is 1
constexpr std::int64_t acceleration = 0x2710;
constexpr std::uint64_t multiply_bias = 0xb504f333, multiply_span = 0x16a09e666;
constexpr std::uint64_t divide_bias = 0x53e2d6238da3, divide_span = 0xa7c5ac471b46;
constexpr std::int64_t wide_divisor = 0x2540be400;
constexpr std::uint64_t division_magic = 0x29f16b11c6d1e109;                 // the update keeps it in r12
constexpr std::size_t prepare_spill = 0x70, end_spill = 0x80;                // stack slots the two manager runs use
}
constexpr std::uint32_t strike_check_first = 64, strike_check_every = 64;
constexpr std::uint32_t strike_recheck_every = 16;   // after a hit: one craft in this many is the engine's, compared

// The engine's top speed for a craft of `type` on a ship whose modifier container is `container`, with the modifier
// definitions at `definitions`: the update's own arithmetic, branch for branch. False when the engine's own divisions
// would fault; `speed` is then not written.
bool strike_craft_top_speed(const unsigned char* container, const unsigned char* type, const unsigned char* definitions,
                            std::int64_t& speed) noexcept;

// True when the update and the manager hold their reviewed bytes and each run holds its reviewed original bytes inside
// its routine.
bool strike_craft_speed_routines_match(const unsigned char* base, const StrikeCraftSpeedLayout& layout) noexcept;
// Arms the feature; call once before the runs are written.
void configure_strike_craft_speed(unsigned char* base, const StrikeCraftSpeedLayout& layout) noexcept;
// The five mid-routine hooks, for prepare_mid_hooks.
constexpr std::size_t strike_craft_speed_runs = 5;
std::size_t strike_craft_speed_specs(unsigned char* base, const StrikeCraftSpeedLayout& layout,
                                     MidHookSpec (&specs)[strike_craft_speed_runs]) noexcept;

// Since start-up (the activity line and the tests).
struct StrikeCraftSpeedTotals {
    std::uint64_t served = 0;            // updates that took their speed from the table
    std::uint64_t served_after_hit = 0;  // those of them that came after a hit or a removal in their pass
    std::uint64_t passes = 0;            // passes whose speeds the workers computed
    std::uint64_t passes_declined = 0;   // passes the framework handed back (too few craft, site not active)
    std::uint64_t engine_checked = 0;    // before any hit: updates the engine computed, equal to the table
    std::uint64_t no_entry = 0;          // updates of a craft the table had no usable entry for
    std::uint64_t same_after_hit = 0;    // after a hit, for a usable entry: updates the engine computed, equal to the table
    std::uint64_t stale_after_hit = 0;   // after a hit, for a usable entry: updates the engine computed that differed
    std::uint64_t mismatches = 0;        // before any hit: the engine's speed differed from the table's (the feature ends)
};
StrikeCraftSpeedTotals strike_craft_speed_totals() noexcept;
// Whether the feature still serves (false once a check failed or the framework stepped it aside).
bool strike_craft_speed_active() noexcept;
// Whether the table is still served after a hit or a removal (false once a speed differed there).
bool strike_craft_speed_serves_after_hit() noexcept;
// For tests: the checks' schedule starts over, the site is active again, and the table is served after a hit or not.
void reset_strike_craft_speed_for_tests(std::uint32_t check_first, std::uint32_t check_every, bool serve_after_hit = true) noexcept;
}
