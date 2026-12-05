#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature planet_icon_resources (second mask word, bit 51): the GUI's first offload (offload.hpp, shape 1).
//
// In the system view every drawn frame updates one icon per planet of the shown system. The icon's update calls the
// planet's resource virtual with the viewing country and three tables of one 64-bit amount per country, compares the
// tables with the copies the icon keeps, and rebuilds its resource items only when they differ. The virtual walks every
// deposit of the planet and, per deposit, scans every country: planets x deposits x countries, every frame
// (research/Offload Framework.md, *GUI and render preparation, decoded*).
//
// This feature computes those tables on the worker pool, right before the icons' serial update loop, and the loop's call
// takes them from that pass:
//   fork   (helper, after the prepare job)  one offloaded pass: each planet's three tables
//   serve  (resources, before the call)      a planet with a result of this pass skips the engine's call
//   check  (resources, after the call)       on engine-checked passes the engine's tables are compared with the pass's
//   end    (helper, the loop's step)         the last step ends the pass
//
// The pass is used only while nothing the workers read can have changed since they read it: the workers run while the
// main thread waits in the fork, and the loop between the fork and the end only updates icons (the update writes the
// icon's widgets and the tables it owns). A served planet must still be the object with the id, the viewing country and
// the country count its result was computed for. The fork computes only the planets whose icon reached the call in the
// previous pass, so the main thread never waits for tables the loop will not ask for (the engine skips the call for a
// planet the viewer cannot see).
//
// Two checks watch that rule in the running game. The framework computes checked passes both ways, on the workers and
// serially, and compares them. On engine-checked passes (the first passes, then one in planet_check_every) nothing is
// served: the engine computes every table and each is compared with the pass's. A difference turns the feature off for
// the session, with a log line; the engine's tables are the ones used.
namespace smt {
// The helper's and the resources routine's instruction shape (tools/planet_icon_resources.py pins it on each build and
// compares every line these were read from).
namespace planet_icon_shape {
constexpr std::size_t list_entries = 0x8, list_count = 0x14;                 // the helper's entry list and its count
constexpr std::size_t entry_shown = 0x8c, entry_planet_id = 0x708;           // an icon: shown byte, its planet's id
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20;             // an object table: slot array, capacity
constexpr std::size_t slot_size = 16, slot_object = 8;                       // a slot: the object pointer
constexpr std::uint32_t slot_mask = 0xffffff;                                // an id's slot index
constexpr std::size_t planet_id = 0x18;                                      // a planet's id
constexpr std::size_t planet_resources = 0x20, resources_slot = 0xc8;        // the subobject and its resource virtual
constexpr std::size_t country_count = 0x64;                                  // the country table's count
constexpr std::size_t frame_first = 0xa8, frame_second = 0x38, frame_third = 0x70;  // the tables in the routine's frame
// A table as the routine makes it: a pointer to its header, the header (data, two counts), a pointer to its allocator,
// the allocator (the vtable, the data, the count). Both counts and the allocator's are the country count.
constexpr std::size_t header_pointer = 0x0, header_data = 0x8, header_count = 0x10, header_capacity = 0x14,
                      allocator_pointer = 0x18, allocator_vtable = 0x20, allocator_data = 0x28, allocator_count = 0x30,
                      table_size = 0x38;
constexpr std::int32_t country_limit = 1 << 16;                              // a count above this is not trusted
}
constexpr std::uint32_t planet_check_first = 32, planet_check_every = 64;

// True when the helper and the resources routine hold their reviewed bytes and each run holds its reviewed original
// bytes inside its routine.
bool planet_icon_resources_routines_match(const unsigned char* base, const PlanetIconResourcesLayout& layout) noexcept;
// Arms the feature; call once before the runs are written.
void configure_planet_icon_resources(unsigned char* base, const PlanetIconResourcesLayout& layout) noexcept;
// The four mid-routine hooks, for prepare_mid_hooks.
constexpr std::size_t planet_icon_resources_runs = 4;
std::size_t planet_icon_resources_specs(unsigned char* base, const PlanetIconResourcesLayout& layout,
                                        MidHookSpec (&specs)[planet_icon_resources_runs]) noexcept;

// Since start-up (the activity line and the tests).
struct PlanetIconResourcesTotals {
    std::uint64_t served = 0;           // calls that took the pass's tables
    std::uint64_t passes = 0;           // passes whose tables the workers computed
    std::uint64_t planets = 0;          // tables computed on the workers
    std::uint64_t passes_declined = 0;  // passes the framework handed back, or with nothing to compute
    std::uint64_t engine_checked = 0;   // calls the engine made on an engine-checked pass, equal to the pass
    std::uint64_t no_entry = 0;         // calls during a pass for a planet the pass has no usable result for
    std::uint64_t mismatches = 0;       // the engine's tables differed from the pass's (the feature ends)
};
PlanetIconResourcesTotals planet_icon_resources_totals() noexcept;
// Whether the feature still serves (false once a check failed or the framework stepped it aside).
bool planet_icon_resources_active() noexcept;
// For tests: the checks' schedule starts over, the remembered planets are forgotten, and the site is active again.
void reset_planet_icon_resources_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;
}
