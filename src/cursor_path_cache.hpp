#pragma once
#include "build_adapter.hpp"
#include "gui_cache.hpp"
#include <cstdint>

// Feature cursor_path_cache (bit 2^40; adopted from stellaris-perf by Yidhar, MIT: cursor_path_cache).
// With fleets selected, the mouse cursor (CInGameIdler's cursor update) and the map's hover indicator ask every frame,
// for each selected fleet, whether it can move to what lies under the mouse: CFleetMovementManager::CalcCanMoveTo,
// a path query against the galaxy.
//
// The hook keeps those answers for a short while. Only calls that return into the two reviewed GUI call sites, on the
// GUI thread (gui_cache.hpp), with no AI cache and no reason string, are answered from the cache. Every other caller
// (orders, the AI, the simulation, the fleet window's own checks) gets the engine's computation. A kept answer is
// reused for the same movement manager and target, on the same game day, for at most `max_age_ms`.
// Display only: the cursor or the hover indicator can be up to `max_age_ms` behind a change in the galaxy.
namespace smt {
using PathClock = std::uint64_t (*)();

// True when CalcCanMoveTo and every reviewed site's routine hold exactly their reviewed bytes, and each site is a call
// to CalcCanMoveTo.
bool cursor_path_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
void configure_cursor_path_cache(const unsigned char* base, const WeeklyAiLayout& date, const CursorPathCacheLayout& layout,
                                 PathClock clock = nullptr) noexcept;

// CalcCanMoveTo(movement manager, target galactic object, AI path cache or null, reason CString or null) -> bool.
using CalcCanMoveTo = bool (*)(const void* manager, const void* target, void* ai_cache, void* reason);
extern CalcCanMoveTo original_calc_can_move_to;
bool calc_can_move_to_entry(const void* manager, const void* target, void* ai_cache, void* reason);

// Since start-up: GUI calls answered from the cache, GUI calls computed by the engine, every call passed to the engine,
// and of those the calls from a reviewed GUI site (the feature's own chances it could not take).
std::uint64_t cursor_path_cache_kept() noexcept;
std::uint64_t cursor_path_cache_computed() noexcept;
std::uint64_t cursor_path_cache_passed() noexcept;
std::uint64_t cursor_path_cache_gui_passed() noexcept;
}
