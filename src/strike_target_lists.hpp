#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include <cstddef>
#include <cstdint>

// Feature strike_target_lists (second mask word, bit 11): the strike craft target search's two candidate lists, built
// once per fleet before the strike craft pass instead of once per craft that searches.
//
// Ten times a game day the strike craft manager runs the strike craft pass on the worker pool. For every craft the pass
// calls the target check, and a craft that needs a new target calls the target search. The search starts by building
// two lists from its owner's fleet: for every entry of that fleet's combat list (the fleets it is engaged with), the
// listed fleet's first id array (list a) or its second (list b), appended into an engine vector. It scans both for the
// nearest valid candidate and frees them. Every searching craft of a fleet builds the same two lists again; on bench run
// O the two builders and the allocations their appends grow through were about 8% of the pass's worker time.
//
// The feature builds them once. The manager's call of the pass goes to the wrapper, which walks the pass's crafts the way
// the pass will (each craft's owner, and the owner's fleet when the owner is not busy), builds both lists of every fleet
// it meets with the engine's own builders, publishes them, calls the engine's pass and destroys them with the engine's
// vector destructor. The search's two builder calls go to the filler. For a search the target check made (its return
// address, read from the search's frame, is the check's) on a fleet the wrapper built, the filler gives the search's
// vector one allocation of the engine's operator new holding exactly the built list: the vector the engine's builder
// would have left, except its capacity, which nothing reads. Any other search goes to the engine's builder.
//
// Why it is exact (tools/strike_target_lists.py proves the code facts on both builds):
//   - The lists are a function of the owner's fleet's combat list, the fleet table and the fleets' arrays. Nothing runs
//     between the build and the pass: the wrapper is the pass's call. Nothing the pass runs writes them: the routines
//     it reaches through direct calls store to none of those fields and form no pointer to them, and the virtual calls
//     of the target check and the search reach read-only getters (research/private/b84; the decode is in the research
//     notes). The engine itself runs the crafts in parallel over those lists, which a write would race.
//   - The search reads only its vectors' data and size and never grows them. On every exit, and in its unwind actions
//     (the engine's vector destructor), it frees a buffer through the engine's operator delete when it is not null. One
//     operator new allocation per non-empty list, and none for an empty one, is what the engine's builders hand it.
//   - Checked passes (the first 64, then one in 64) give every search the engine's builder and compare its list with
//     the built one, element by element; a checked pass serves nothing. One difference turns the feature off for the
//     session at once, for every worker: the filler reads the switch before anything else (release and acquire), so
//     no list is compared or served after it, in that pass or any later, and the wrapper builds no more. The activity
//     line counts the lists compared equal and different.
//
// The wrapper calls the pass with six arguments: above its home area the pass uses its caller's outgoing area as
// scratch (tools/strike_target_lists.py proves it only writes there, up to PASS_OUTGOING_AREA, which the manager
// reserves too), so the wrapper reserves as much.
//
// An exception the engine raises (an allocation failure in operator new or in a builder's append) unwinds through the
// wrapper and the filler like through any routine with unwind data: neither holds a lock or a destructor. Published lists
// stay published after such an exception, which is harmless: only the target check's searches are served, the target
// check runs only inside the pass, and the wrapper builds and publishes afresh before every pass.
namespace smt {
namespace strike_target_lists_shape {
// The pass's argument points at the manager; the manager holds the pass's craft ids and their count.
constexpr std::size_t manager_ids = 0x10, manager_count = 0x1c;
// An object table (the crafts', the ships', the fleets'): slots at +0x18, 16 bytes each, the object at +8 of a slot, the
// slot count at +0x20. An id's slot is its low 24 bits; the object holds the id at its own offset.
constexpr std::size_t table_slots = 0x18, table_capacity = 0x20, slot_size = 0x10, slot_object = 0x8;
constexpr std::uint32_t slot_mask = 0xffffff;
constexpr std::size_t craft_id = 0x8, craft_owner = 0xc0;
constexpr std::size_t ship_id = 0x18, ship_busy = 0x1078, ship_fleet = 0xa58;
constexpr std::size_t fleet_id = 0x30;
constexpr std::int32_t ship_not_busy = -1;
// An engine id vector, as the builders fill it: its vtable, its buffer, its capacity and its size.
struct EngineIdVector {
    const void* vtable;
    std::int32_t* data;
    std::int32_t capacity;
    std::int32_t size;
};
static_assert(sizeof(EngineIdVector) == 0x18);
// The search's two lists: list a (the fleets' first arrays), list b (their second).
constexpr std::size_t lists = 2;
// Checked passes: the first `checked_first`, then every `check_period`-th.
constexpr std::uint64_t checked_first = 64, check_period = 64;
// The outgoing area the wrapper's call of the pass reserves: six arguments.
constexpr std::uint32_t pass_outgoing_area = 0x30;
}

// True when the routines hold their reviewed bytes, the three call sites their reviewed calls, and the search's return
// address is an instruction boundary of the target check. Checked before anything is written.
bool strike_target_lists_routines_match(const unsigned char* base, const StrikeTargetListsLayout& layout) noexcept;
// Arms the wrapper and the filler (the engine routines they call, the globals the walk reads); call once before the
// sites are written.
void configure_strike_target_lists(unsigned char* base, const StrikeTargetListsLayout& layout) noexcept;
// Prepares the three call redirects (call_redirect.hpp) into `out`: the manager's call of the pass, then the search's
// calls of builder a and builder b. Written with the other redirects. 0 on failure.
constexpr std::size_t strike_target_lists_sites = 3;
std::size_t prepare_strike_target_lists(unsigned char* base, const StrikeTargetListsLayout& layout,
                                        CallRedirect (&out)[strike_target_lists_sites]) noexcept;

// Since start-up (the activity line and the tests).
struct StrikeTargetListsTotals {
    std::uint64_t passes = 0;             // passes through the wrapper
    std::uint64_t built = 0;              // fleets whose two lists the wrapper built
    std::uint64_t served = 0;             // lists the filler served from a build
    std::uint64_t checked_equal = 0;      // lists of checked passes equal to the build
    std::uint64_t checked_different = 0;  // lists of checked passes that differed (the feature is off after the first)
    std::uint64_t other_caller = 0;       // builder calls during a pass from a search the target check did not make
    std::uint64_t not_built = 0;          // builder calls during a pass for a fleet the wrapper did not build
    bool off = false;                     // a checked list differed: no pass is served any more
};
StrikeTargetListsTotals strike_target_lists_totals() noexcept;
// For tests: the counters, the pass count and the off switch start over.
void reset_strike_target_lists_for_tests() noexcept;
}

extern "C" {
// The manager's redirected call of the pass: `argument` is the pass's own (it points at the manager); the other three
// registers are passed on as they came.
std::uint64_t smt_strike_target_lists_pass(void* argument, std::uint64_t rdx, std::uint64_t r8, std::uint64_t r9);
// The search's redirected builder calls reach these relays (strike_target_lists_relay.S), which add the search's own
// return address and the list's number and jump to the filler; the filler returns straight to the search.
void smt_strike_target_lists_fill_a_relay();
void smt_strike_target_lists_fill_b_relay();
// How far above the relay's return address the search's own return address is (the layout's search_return_slot).
extern std::uint64_t smt_strike_target_lists_return_slot;
// The filler: `fleet` and `out` are the builder's arguments, `search_return` the search's return address, `list` 0 for
// list a and 1 for list b. Returns `out`, as the builders do.
void* smt_strike_target_lists_fill(const unsigned char* fleet, smt::strike_target_lists_shape::EngineIdVector* out,
                                   std::uintptr_t search_return, std::uint64_t list);
}
