#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Features path_day_cache (bit 2^44) and cursor_eta_throttle (bit 2^45), Balthazar, B5 and C9
// (research/Fleet Performance.md).
//
// The engine's general path request (build `request`, 1,336 bytes, 12 callers) computes a fleet's path from one
// position to another straight through the galaxy search, without the engine's own path cache: it builds the search
// context from the fleet (build `context`), searches, and appends one 0x30-byte waypoint per step to the caller's
// fresh path object with the engine's waypoint append (build `insert`). It writes nothing else, and no caller reads
// what it returns. One detour on it serves both features; each call is told apart by its return address.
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
// Wars and cosmic storms have no writer the static map could pin (research/Fleet Performance.md), so the day in the
// key covers them: an AI fleet's path can be up to one day behind a war declared or a storm moved that day.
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
// Binds the hooks to the running image and turns each part on. Call before enabling the hooks.
void configure_path_cache(const unsigned char* base, const WeeklyAiLayout& weekly, const PathCacheLayout& layout,
                          bool day_cache, bool eta_throttle, PathClock clock = nullptr) noexcept;

// The path request: (out path, start position, goal position, fourth argument, fleet, mode). MinHook fills the
// trampoline.
using PathRequest = void (*)(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode);
extern PathRequest original_path_request;
void path_request_entry(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode);

// What the calling thread's requests did since its counters were last read (for the tests): paths served from the day
// cache, paths the engine computed and the cache kept, a human's fleet, paths too long to keep, and calls the day
// cache does not serve (other sites, no game day, no fleet).
struct PathCounts { std::uint64_t hits, misses, human, oversize, passed; };
PathCounts path_cache_thread_counts() noexcept;
// The ETA throttle's counts since configure_path_cache: paths drawn again, paths computed.
std::uint64_t eta_paths_kept() noexcept;
std::uint64_t eta_paths_computed() noexcept;
std::uint64_t path_epoch() noexcept;
// The day cache slot a request would use, built exactly as the hook builds its key; the tests use it to make two
// requests share a slot. False when the request is not one the day cache keeps.
bool path_cache_slot(const void* from, const void* to, const void* via, void* fleet, std::int32_t mode, std::size_t* slot) noexcept;
}

extern "C" {
// Filled by MinHook; the naked entries jump through them.
extern void* smt_path_original_builder;
extern void* smt_path_original_owner_changed;
void smt_path_builder_entry();
void smt_path_owner_changed_entry();
}
