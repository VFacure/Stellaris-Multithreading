#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <atomic>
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
// A group's hangars (an array of pointers; the count is group_hangar_count). The hangar update reads a hangar only below
// hangar_size and stores its stock and its launch progress (tools/hangar_refill.py).
constexpr std::size_t group_hangars = 0x70, hangar_size = 0x30, hangar_stock = 0x20, hangar_progress = 0x28;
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

// Feature hangar_refill (second mask word, bit 60), on ship_step_skip: a second offloaded pass in the same prepare run.
//
// For a ship out of combat the step's only work is the hangar update on each hangar: it refills the hangar's stock and
// launch progress from the hangar, its type, the ship's modifiers and the capacity, and writes nothing else
// (tools/hangar_refill.py proves it on the update's instructions, with its capacity routine). The walk tells which
// ships those are. For each of them the workers run the engine's own update on a copy of each hangar, with the step's
// context and its combat byte clear, and keep the two values the update stored in the copy:
//   prepare  (after the ship walk)        one more offloaded pass: every hangar of every ship out of combat
//   serve    (the step call)              a ship whose fleet is still out of combat takes its hangars' two values and
//                                         skips the step
//
// What keeps the values valid from the pass to the call: the update reads the hangar, its type, the ship's modifiers
// and the game rules, and nothing in the loop before the ship's own step writes them. Engine-checked passes watch that
// rule in the running game: the step runs, and at the next ship the main thread compares every hangar's two fields with
// the pass's values. A difference ends the refill for the session, with a log line; the walk's skip goes on.
constexpr std::uint32_t hangar_refill_check_first = 64, hangar_refill_check_every = 64;
// Hangars of one ship the pass refills; a ship with more keeps the engine's step.
constexpr std::size_t hangar_refill_max = 8;
// The step's context, the update's second argument: the ship, its fleet, the combat byte.
struct HangarContext { const unsigned char* ship; const unsigned char* fleet; std::uint8_t combat, unused[7]; };
static_assert(sizeof(HangarContext) == 0x18, "the step's context: ship, fleet, combat byte at +0x10");
using HangarUpdate = void (*)(unsigned char* hangar, const HangarContext* context);

// True when the update and the capacity hold their reviewed bytes and the step calls the update where reviewed.
bool hangar_refill_routines_match(const unsigned char* base, const HangarRefillLayout& layout) noexcept;
// Arms the refill; call after configure_ship_step_skip.
void configure_hangar_refill(unsigned char* base, const HangarRefillLayout& layout) noexcept;

// Since start-up (the activity line and the tests).
struct HangarRefillTotals {
    std::uint64_t refilled = 0;         // steps skipped: the ship's hangars took the pass's values
    std::uint64_t hangars = 0;          // hangars stored that way
    std::uint64_t passes = 0;           // refill passes run on the workers
    std::uint64_t declined = 0;         // refill passes the framework handed back
    std::uint64_t too_many = 0;         // ships out of combat with more hangars than one entry holds
    std::uint64_t engine_checked = 0;   // ships whose step ran on an engine-checked pass, every hangar equal
    std::uint64_t mismatches = 0;       // a hangar the step left otherwise (the refill ends)
};
HangarRefillTotals hangar_refill_totals() noexcept;
bool hangar_refill_active() noexcept;
// For tests: the refill's checks start over, its site is active again, and the refill is disarmed until configured.
void reset_hangar_refill_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;

// Feature micro_prefetch's part in the ship loop (micro_prefetch.hpp), on ship_step_skip. The loop's own reads of each
// ship and its fleet wait on memory (about 6 ms a game day in bench run M, besides the step). The walk's entry names
// the ship and the fleet it found, so at each ship's serve run the lines of the ships up to the distance ahead are
// asked for, each ship once a pass, and its fleet's unless the ship before it asked for the same fleet. A prefetch
// changes no memory; the serve run reads only the pass's own table.
namespace ship_prefetch_shape {
// The ship: the kind the loop asks whether it is alive, its flags, its fleet id, and its timer (whose line also holds
// what the alive question reads).
constexpr std::size_t ship_fields[] = {0x20, 0x510, 0xa58, 0xb00};
// The fleet: the line of its kind and id, which the loop compares (1.0 ms a day of waiting in run M). The serve run's
// own reads of the fleet's combat part and engaged count wait about 0.1 ms in all, so they are not asked for: each line
// asked for takes a fill buffer the loop's own misses need (the relays of fleet_prefetch wait on their prefetches).
constexpr std::size_t fleet_fields[] = {0x18};
constexpr std::uint64_t distance = 8;
}
// Arms the read-ahead with the counter it adds every ship asked for to (null disarms it).
void configure_ship_prefetch(std::atomic<std::uint64_t>* asked) noexcept;
// For tests: sees every address the read-ahead asks for, in order (null, the default, sees nothing).
using ShipPrefetchObserver = void (*)(const unsigned char* address) noexcept;
void set_ship_prefetch_observer(ShipPrefetchObserver observer) noexcept;
}
