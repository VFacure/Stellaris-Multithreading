#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>

// Feature daily_ship_prefetch (second mask word, bit 41): the day's ship loop reads each ship's lines, and its fleet's,
// combat part's and owner country's, a few ships ahead of the engine (research/Offload Framework.md, row 5 of *What is
// left in 1.4.6*).
//
// Once a game day the daily update walks every ship of the game state (about 5,500 on the canon save) and calls the
// ship's serial daily update for it, on the main thread. The update asks the ship whether it is dead (its flags line),
// and its repair core (behind fleet_hibernate's sleep test) looks up the ship's fleet, the fleet's combat part and the
// fleet's owner country. Each of those is a cache miss: in bench run M the sleep test alone waits about 1.3 ms a game day
// on the fleet's slot and line, the combat part and the country, and the update about 0.4 on the ship's flags line.
// Nothing in the loop can move to the worker pool and stay exact (each ship's update writes it, and its events may move
// any fleet), so the feature takes the waiting away instead, as fleet_prefetch and micro_prefetch do in the micro update:
// the loop's call of the ship's update goes through a relay (daily_ship_prefetch_relay.S) that keeps every argument
// register, asks for lines, and jumps to the engine's routine with the loop's own stack and return address.
//
// The lines come in stages, one ship further ahead each, so a stage only reads what an earlier call asked for:
//   ahead 6: the ship's slot in the ship table;
//   ahead 5: the ship (from its slot): its flags line and its fleet id line;
//   ahead 4: the fleet's slot (from the ship's fleet id);
//   ahead 3: the fleet (from its slot, checked by its id): its id, owner, flags and combat lines;
//   ahead 2: the combat part's count line (from the fleet), and the owner country's slot (from the owner id);
//   ahead 1: the country (from its slot, checked by its id): its id line.
// Each stage resolves its place's chain again through the tables (the ship its id names, the ship's fleet checked by
// its id, the owner country checked by its id), so every object it reads is one a slot names at that moment, alive;
// nothing found in an earlier call is kept (a ship's update may destroy others). The earlier links are in the cache,
// since an earlier call asked for them. A prefetch changes no memory and never faults; the relay's own loads are the
// loop's list within its count, the tables' slot arrays within their capacity, and fields of the objects the slots
// name, at the offsets the engine reads. tools/daily_ship_prefetch.py proves on both builds that the loop
// keeps its place, count and frame in the registers the relay reads, and that nothing else in its body writes them.
namespace smt {
namespace daily_ship_prefetch_shape {
// The list's place in the loop's frame, and an object table's slot array and capacity (as the loop reads them).
constexpr std::size_t list_in_frame = 0x4c0, table_slots = 0x18, table_capacity = 0x20, slot_size = 0x10, slot_object = 0x8;
constexpr std::uint32_t slot_mask = 0xffffff;
// A ship's id, its flags (the dead test at +0x510) and its fleet id; a fleet's id; its combat part's count field.
constexpr std::size_t ship_id = 0x18, ship_flags = 0x510;
constexpr std::uint64_t stages = 6;
}

// True when the daily update holds its reviewed bytes and the call site its reviewed call.
bool daily_ship_prefetch_routines_match(const unsigned char* base, const DailyShipPrefetchLayout& layout) noexcept;
// Arms the relay's target and the layouts its stages read (the ship daily layout's fleet table and fields, the weekly AI
// layout's country table); call once before the site is written.
void configure_daily_ship_prefetch(unsigned char* base, const DailyShipPrefetchLayout& layout, const ShipDailyLayout& ships,
                                   const WeeklyAiLayout& countries, std::size_t fleet_flags) noexcept;
constexpr std::size_t daily_ship_prefetch_sites = 1;
// Prepares the call redirect into `out`; written with the other redirects. 0 on failure.
std::size_t prepare_daily_ship_prefetch(unsigned char* base, const DailyShipPrefetchLayout& layout,
                                        CallRedirect (&out)[daily_ship_prefetch_sites]) noexcept;

// Since start-up (the activity line and the tests). Written by the main thread only.
struct DailyShipPrefetchTotals {
    std::uint64_t calls = 0;      // ship updates that went through the relay
    std::uint64_t ships = 0;      // ships whose lines were asked for (ahead 5)
    std::uint64_t fleets = 0;     // fleets whose lines were asked for (ahead 3)
    std::uint64_t countries = 0;  // countries whose line was asked for (ahead 1)
    std::uint64_t missing = 0;    // stages that found nothing (an empty or stale slot, a null object)
};
DailyShipPrefetchTotals daily_ship_prefetch_totals() noexcept;
// For tests: the counters start over.
void reset_daily_ship_prefetch_for_tests() noexcept;
// For tests: sees every address the relay asks for, in order (null, the default, sees nothing).
using DailyShipPrefetchObserver = void (*)(const unsigned char* address) noexcept;
void set_daily_ship_prefetch_observer(DailyShipPrefetchObserver observer) noexcept;
}

extern "C" {
void smt_daily_ship_prefetch_relay();
extern const void* smt_daily_ship_prefetch_target;
// Called by the relay with the loop's place, its count and its frame.
void smt_daily_ship_prefetch_ahead(std::uint64_t index, std::uint64_t count, const unsigned char* frame) noexcept;
}
