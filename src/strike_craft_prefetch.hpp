#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include <cstddef>
#include <cstdint>

// Feature strike_craft_prefetch (second mask word, bit 38): the strike craft pass's per-item loop reads each craft's
// lines, and its ship's, a few craft ahead of the engine.
//
// Ten times a game day the strike craft pass runs every craft's update on every engine thread: each task claims a run
// of the pass's craft ids from one counter and, for each id, looks the craft up in the craft table, looks its ship up
// in the ship table (by the craft's ship id at +0xc0), and calls the craft's update. Each of those lookups is a cache
// miss: in bench run O the workers waited about 17 ms a game day of thread time on the craft table's slot, the craft's
// id line, its ship id line, the ship table's slot, the ship's id line and the craft's +0x130 field (research/Offload
// Framework.md, *The strike craft pass's lookups, read ahead*). The loop's call of the engine's per-item routine
// (0x1d01d90 on 4.6.1, before the lookups) goes through a relay (strike_craft_prefetch_relay.S) that keeps every
// argument register, asks for lines, and jumps to the engine's routine with the loop's own stack and return address.
//
// The lines come in stages, one craft further ahead each, so a stage only reads what an earlier call asked for:
//   ahead 4: the craft's slot in the craft table;
//   ahead 3: the craft (from its slot, checked by its id): its id, ship id and +0x130 lines;
//   ahead 2: the ship's slot (from the craft's ship id);
//   ahead 1: the ship (from its slot, checked by its id): its id line.
// Each stage resolves its place's chain again through the tables, as the engine does for the same craft later in the
// same claim. Every value a stage loads is one the engine itself loads for that craft in this pass, on every engine
// thread at once and without a lock (the tables' slot arrays and capacities, the craft's id and ship id, the ship's id),
// so none of them is written while the pass runs. Only the places of the thread's own claim are read ahead. A prefetch
// changes no memory and never faults. tools/strike_craft_prefetch.py proves on both builds that the loop keeps its
// place, its claim's end and its list in the registers the relay reads, and that nothing in its body writes them.
namespace smt {
namespace strike_craft_prefetch_shape {
// The list holder's array of ids, a table's slot array and capacity, a slot's object (as the loop reads them).
constexpr std::size_t list_ids = 0x10, table_slots = 0x18, table_capacity = 0x20, slot_size = 0x10, slot_object = 0x8;
constexpr std::uint32_t slot_mask = 0xffffff;
// A craft's id, its ship's id and the field the craft's update reads first; a ship's id.
constexpr std::size_t craft_id = 0x8, craft_ship_id = 0xc0, craft_target = 0x130, ship_id = 0x18;
constexpr std::uint64_t stages = 4;
}

// True when the loop's chunk holds its reviewed bytes and the call site its reviewed call.
bool strike_craft_prefetch_routines_match(const unsigned char* base, const StrikeCraftPrefetchLayout& layout) noexcept;
// Arms the relay's target and the tables its stages read; call once before the site is written.
void configure_strike_craft_prefetch(unsigned char* base, const StrikeCraftPrefetchLayout& layout) noexcept;
constexpr std::size_t strike_craft_prefetch_sites = 1;
// Prepares the call redirect into `out`; written with the other redirects. 0 on failure.
std::size_t prepare_strike_craft_prefetch(unsigned char* base, const StrikeCraftPrefetchLayout& layout,
                                          CallRedirect (&out)[strike_craft_prefetch_sites]) noexcept;

// Since start-up (the activity line and the tests). Every engine thread runs the loop, so the counts are kept per
// thread shard and summed when read; two threads that share a shard may lose an add.
struct StrikeCraftPrefetchTotals {
    std::uint64_t calls = 0;      // items that went through the relay
    std::uint64_t crafts = 0;     // crafts whose lines were asked for (ahead 3)
    std::uint64_t ships = 0;      // ships whose line was asked for (ahead 1)
    std::uint64_t missing = 0;    // stages that found nothing (a slot past the table, an empty or stale slot)
};
StrikeCraftPrefetchTotals strike_craft_prefetch_totals() noexcept;
// For tests: the counters start over.
void reset_strike_craft_prefetch_for_tests() noexcept;
// For tests: sees every address the relay asks for, in order (null, the default, sees nothing).
using StrikeCraftPrefetchObserver = void (*)(const unsigned char* address) noexcept;
void set_strike_craft_prefetch_observer(StrikeCraftPrefetchObserver observer) noexcept;
}

extern "C" {
void smt_strike_craft_prefetch_relay();
extern const void* smt_strike_craft_prefetch_target;
// Called by the relay with the loop's place, its claim's end (both 32-bit, as the loop keeps them) and its list holder.
void smt_strike_craft_prefetch_ahead(std::uint32_t index, std::uint32_t end, const unsigned char* holder) noexcept;
}
