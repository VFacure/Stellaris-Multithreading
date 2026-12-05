#include "cursor_path_cache.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "weekly_ai.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>

namespace smt {
CalcCanMoveTo original_calc_can_move_to = nullptr;

namespace {
// A selection of many fleets asks once per fleet; a larger selection only costs misses.
constexpr std::size_t slot_bits = 6, slot_count = std::size_t{1} << slot_bits;

std::uint64_t tick_ms() { return GetTickCount64(); }

// Written by configure_cursor_path_cache before the hook is enabled; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout date{};
CursorPathCacheLayout bound{};
GuiSites sites;
PathClock clock_ms = &tick_ms;

struct Entry { const void* manager; const void* target; std::uint64_t built; std::int32_t day; bool result; bool valid; };
Entry table[slot_count];    // only the GUI thread touches it
std::atomic<std::uint64_t> kept{0}, computed{0}, passed{0}, gui_passed{0};

__attribute__((noinline)) bool answer(const void* manager, const void* target, void* ai_cache, void* reason, std::uintptr_t from) {
    std::int32_t day = -1;
    const bool gui_site = sites.contains(from);
    if (!manager || ai_cache || reason || !gui_site || (day = engine_day(image, date)) < 0 || !on_gui_thread()) {
        passed.fetch_add(1, std::memory_order_relaxed);
        if (gui_site) gui_passed.fetch_add(1, std::memory_order_relaxed);
        return original_calc_can_move_to(manager, target, ai_cache, reason);
    }
    const std::uint64_t now = clock_ms();
    const auto key = reinterpret_cast<std::uintptr_t>(manager) ^ (reinterpret_cast<std::uintptr_t>(target) * 0x9e3779b97f4a7c15ull);
    Entry& e = table[static_cast<std::size_t>((key * 0x9e3779b97f4a7c15ull) >> (64 - slot_bits))];
    if (e.valid && e.manager == manager && e.target == target && e.day == day && now >= e.built && now - e.built < bound.max_age_ms) {
        kept.fetch_add(1, std::memory_order_relaxed);
        return e.result;
    }
    const bool result = original_calc_can_move_to(manager, target, ai_cache, reason);
    computed.fetch_add(1, std::memory_order_relaxed);
    e = {manager, target, now, day, result, true};
    return result;
}
}

bool cursor_path_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& cache = build.cursor_path_cache;
    return cache.can_move.size && cache.max_age_ms &&
           expected_code(base + cache.can_move.rva, cache.can_move.size, cache.can_move.sha256) &&
           gui_sites_match(base, cache.sites, cache.site_count, cache.can_move.rva);
}

void configure_cursor_path_cache(const unsigned char* base, const WeeklyAiLayout& date_layout, const CursorPathCacheLayout& layout,
                                 PathClock clock) noexcept {
    image = base;
    date = date_layout;
    bound = layout;
    sites.bind(base, layout.sites, layout.site_count);
    clock_ms = clock ? clock : &tick_ms;
    for (auto& e : table) e.valid = false;
    kept = 0; computed = 0; passed = 0; gui_passed = 0;
}

bool calc_can_move_to_entry(const void* manager, const void* target, void* ai_cache, void* reason) {
    return answer(manager, target, ai_cache, reason, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

std::uint64_t cursor_path_cache_kept() noexcept { return kept.load(std::memory_order_relaxed); }
std::uint64_t cursor_path_cache_computed() noexcept { return computed.load(std::memory_order_relaxed); }
std::uint64_t cursor_path_cache_passed() noexcept { return passed.load(std::memory_order_relaxed); }
std::uint64_t cursor_path_cache_gui_passed() noexcept { return gui_passed.load(std::memory_order_relaxed); }
}

// The activity summary's view of the counts above (feature_activity.hpp). Only the reviewed GUI sites' calls are the
// feature's chances: the AI's and the simulation's path checks are never its to answer, so they are not counted here.
// A run without a player at the mouse gives it few chances.
namespace {
void read_cursor_path_cache_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::cursor_path_cache_kept();
    t[1] = smt::cursor_path_cache_computed();
    t[2] = smt::cursor_path_cache_gui_passed();
}
smt::ActivityCounter cursor_path_cache_activity{"cursor_path_cache", smt::cursor_path_cache,
                                    {{smt::activity_work, "GUI can-move answers kept"},
                                     {smt::activity_other, "computed and kept"},
                                     {smt::activity_declined, "GUI call left to the engine (another thread, an AI cache or reason; no game date)"}},
                                    &read_cursor_path_cache_activity};
}
