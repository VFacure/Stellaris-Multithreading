#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Features path_day_cache (bit 2^44), cursor_eta_throttle (bit 2^45), path_keep_days (second word, bit 22) and
// route_line_throttle (second word, bit 23), Balthazar, B5, C9, B-32 and B-33 (research/Fleet Performance.md,
// research/Main Thread GUI.md).
//
// The engine's general path request (build `request`, 1,336 bytes, 12 callers) computes a fleet's path from one
// position to another straight through the galaxy search, without the engine's own path cache: it builds the search
// context from the fleet (build `context`), searches, and appends one 0x30-byte waypoint per step to the caller's
// fresh path object with the engine's waypoint append (build `insert`). It writes nothing else, and no caller reads
// what it returns. One detour on it serves all four features; each call is told apart by its return address.
//
// path_day_cache: calls from the eleven reviewed fleet sites (`sites`: movement, AI and the fleet views) for a fleet
// whose owner no human plays are answered per thread from a cache. The key is everything the request reads: both
// positions' fields, the search context the engine's own builder makes from the fleet (pointer, owner, flags, type,
// home system and the rest), the fourth argument and its validity, the fleet's id, the mode, the game day, and the
// path epoch. A human's fleets, a call from any other site, and a path longer than `max_waypoints` always get the
// engine's computation, so the player's own movement is exact.
//
// The epoch moves at each entry of the engine's all-pairs table builder (build `builder`: every hyperlane edit, at the
// next tick) and of a system's owner-change handler (build `owner_changed`: every border change, called only when a
// system's owner really changes). Both entries are naked: one locked increment, then the engine's routine, untouched.
// Without path_keep_days the day in the key covers wars and cosmic storms: an AI fleet's path can be up to one day
// behind a war declared or a storm moved that day.
//
// path_keep_days (B-32): the day leaves the key, so a kept path lasts until something the search reads changes. What
// the search reads, and what keeps the key true to it:
//   - the search parameters the engine builds from the fleet (build `params`; the owner's war count is in them, and
//     the fleet's order state): the engine's own builder is called and its bytes are keyed;
//   - the owner's three path tables the search reads (passability per lane, hostile presence per system, relations
//     per country), which only the engine's rebuilders write (`rebuild_nodes`, `rebuild_systems`,
//     `rebuild_relations`: daily, and at once on set_hostile, relation creation and country creation). Each
//     rebuilder's naked entry moves a table sequence; the owner's tables are hashed again when it has moved;
//   - every country's relation table (other owners' systems are crossed): hashed again when the sequence has moved;
//   - the owner's intel table and its remembered-system list, which have no writer the static map could pin: hashed
//     at every request;
//   - the owner's country flags, the intel debug byte and the rule global a systems-table fallback reads: keyed;
//   - each system's cosmic storm, written only by the storm's add and remove virtuals (`storm_add`, `storm_remove`)
//     and the game-load fixup (`load_fixup`), whose naked entries move the path epoch; the storm table (storms made
//     and removed) is hashed at every request;
//   - hyperlanes and borders: the path epoch, as above.
// The search also reads live state no writer bounds: the hostile-fleet scans of a system and the out-of-range
// fallbacks of the tables (`live`). Each has a naked entry that marks the calling thread; a path whose computation
// reached one keeps the day in its key, exactly as without path_keep_days. So does a path for an owner whose flags
// switch the intel rules (`intel_override_bit`), and one whose tables were rebuilt while they were being hashed.
//
// route_line_throttle (B-33): every drawn frame, the map's route renderer walks the player's selection and asks for each
// of the player's selected fleets' route (`route_sites`, two of the fleet sites), only to draw its line. On the GUI
// thread, a human's fleet's route is kept per (fleet, its id, goal position, fourth argument and its validity, mode)
// for at most `eta_max_age_ms` and drawn again; the line can lag the fleet's own movement by that long. AI fleets at
// those sites, and any call off the GUI thread, go on as before (the day cache, or the engine).
//
// cursor_eta_throttle: the cursor's ETA text (`eta_sites`) asks for the selected fleet's path to the hovered system
// every frame. On the GUI thread its path is kept per (fleet, its id, target system, mode, fourth argument) for at
// most `eta_max_age_ms`, then computed again; another fleet or another target computes at once. The kept path is drawn
// again, so the text never flickers; it can lag the fleet's own movement by that long.
namespace smt {
using PathClock = std::uint64_t (*)();

// True when every hooked and called routine holds exactly its reviewed bytes, every site's routine holds its reviewed
// bytes and the site is a call to the request, and the layout fits the hook's fixed buffers.
bool path_cache_routines_match(const unsigned char* base, const PathCacheLayout& layout) noexcept;
// The same for path_keep_days: the parameter builder, the rebuilders, the storm writers, the load fixup and every live
// routine hold their reviewed bytes, and the layout fits.
bool path_keep_routines_match(const unsigned char* base, const PathCacheLayout& layout) noexcept;
// Binds the hooks to the running image and turns each part on. Call before enabling the hooks. keep_days needs
// day_cache and is ignored without it. Returns false only when keep_days was asked for with day_cache and the thread
// marker has no inline TLS slot: the day cache then keeps the day, and the caller installs none of keep_days' hooks.
bool configure_path_cache(const unsigned char* base, const WeeklyAiLayout& weekly, const PathCacheLayout& layout,
                          bool day_cache, bool eta_throttle, PathClock clock = nullptr, bool keep_days = false,
                          bool route_throttle = false) noexcept;
// True when the layout names the two route sites, each one of the fleet sites.
bool path_route_sites_match(const unsigned char* base, const PathCacheLayout& layout) noexcept;

// The path request: (out path, start position, goal position, fourth argument, fleet, mode). MinHook fills the
// trampoline.
using PathRequest = void (*)(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode);
extern PathRequest original_path_request;
void path_request_entry(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode);

// What the calling thread's requests did since its counters were last read (for the tests): paths served from the day
// cache, paths the engine computed and the cache kept, a human's fleet, paths too long to keep, and calls the day
// cache does not serve (other sites, no game day, no fleet). With path_keep_days: hits on a path kept on an earlier
// day (`carried`, inside `hits`), and kept computations that reached live state and so last one day (`tainted`,
// inside `misses`).
struct PathCounts { std::uint64_t hits, misses, human, oversize, passed, carried, tainted; };
PathCounts path_cache_thread_counts() noexcept;
// The ETA throttle's counts since configure_path_cache: paths drawn again, paths computed.
std::uint64_t eta_paths_kept() noexcept;
std::uint64_t eta_paths_computed() noexcept;
// The route throttle's counts since configure_path_cache: routes drawn again, routes computed for a human's fleet.
std::uint64_t route_paths_kept() noexcept;
std::uint64_t route_paths_computed() noexcept;
std::uint64_t path_epoch() noexcept;
// The table sequence the three rebuilders move (path_keep_days).
std::uint64_t path_table_sequence() noexcept;
// The day cache slot a request would use, built exactly as the hook builds its key; the tests use it to make two
// requests share a slot. False when the request is not one the day cache keeps.
bool path_cache_slot(const void* from, const void* to, const void* via, void* fleet, std::int32_t mode, std::size_t* slot) noexcept;
}

extern "C" {
// Filled by MinHook; the naked entries jump through them.
extern void* smt_path_original_builder;
extern void* smt_path_original_owner_changed;
// path_keep_days: the three rebuilders, then the storm add, storm remove and load fixup; then the live routines.
extern void* smt_path_original_rebuild[3];
extern void* smt_path_original_storm[3];
extern void* smt_path_original_live[smt::PathCacheLayout::max_live];
void smt_path_builder_entry();
void smt_path_owner_changed_entry();
// The naked entries, in the order of the originals above.
extern void (*const smt_path_rebuild_entries[3])();
extern void (*const smt_path_storm_entries[3])();
extern void (*const smt_path_live_entries[smt::PathCacheLayout::max_live])();
}
