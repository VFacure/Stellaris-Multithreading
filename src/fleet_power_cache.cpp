#include "fleet_power_cache.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "gui_cache.hpp"
#include "weekly_ai.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>

namespace smt {
CalcMilitaryPower original_calc_military_power = nullptr;

namespace {
constexpr std::size_t slot_bits = 11, slot_count = std::size_t{1} << slot_bits;

std::uint64_t tick_ms() { return GetTickCount64(); }

// Written by configure_fleet_power_cache before the hook is enabled; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout date{};
std::size_t ships_offset = 0, ship_count_offset = 0;
std::uint64_t max_age_ms = 0;
GuiSites sites;
PowerClock clock_ms = &tick_ms;

// Only the GUI thread reads or writes the table (on_gui_thread), so it needs no lock.
// One entry per fleet slot for each type (0 or 1) and flag (0 or 1), the values every reviewed site passes.
struct Entry {
    const void* fleet; std::uint64_t ships; std::uint64_t built; std::int64_t value;
    std::int32_t count; std::int32_t day; bool valid;
};
Entry table[slot_count][2][2];
std::atomic<std::uint64_t> kept{0}, computed{0}, passed{0}, gui_passed{0};

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

std::size_t slot_of(const void* fleet) noexcept {
    return static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(fleet) * 0x9e3779b97f4a7c15ull) >> (64 - slot_bits));
}

// The policy, given where the call returns to. Kept out of line so the entry's return address is the caller's.
__attribute__((noinline)) std::int64_t* answer(const void* fleet, std::int64_t* out, std::uint64_t type_register,
                                               std::uint64_t cached_register, std::uintptr_t from) {
    std::int32_t day = -1;
    const auto type = static_cast<std::uint32_t>(type_register);
    const auto cached = static_cast<std::uint8_t>(cached_register);
    const bool gui_site = sites.contains(from);
    if (!fleet || type > 1 || cached > 1 || !gui_site || (day = engine_day(image, date)) < 0 || !on_gui_thread()) {
        passed.fetch_add(1, std::memory_order_relaxed);
        if (gui_site) gui_passed.fetch_add(1, std::memory_order_relaxed);
        return original_calc_military_power(fleet, out, type_register, cached_register);
    }
    const auto* object = static_cast<const unsigned char*>(fleet);
    const std::uint64_t ships = load<std::uint64_t>(object + ships_offset);
    const std::int32_t count = load<std::int32_t>(object + ship_count_offset);
    const std::uint64_t now = clock_ms();
    Entry& e = table[slot_of(fleet)][type][cached];
    if (e.valid && e.fleet == fleet && e.ships == ships && e.count == count && e.day == day && now >= e.built && now - e.built < max_age_ms) {
        kept.fetch_add(1, std::memory_order_relaxed);
        *out = e.value;
        return out;
    }
    std::int64_t* result = original_calc_military_power(fleet, out, type_register, cached_register);
    computed.fetch_add(1, std::memory_order_relaxed);
    e = Entry{fleet, ships, now, *result, count, day, true};
    return result;
}
}

bool fleet_power_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& cache = build.fleet_power_cache;
    return cache.power.size && cache.max_age_ms &&
           expected_code(base + cache.power.rva, cache.power.size, cache.power.sha256) &&
           gui_sites_match(base, cache.sites, cache.site_count, cache.power.rva);
}

void configure_fleet_power_cache(const unsigned char* base, const WeeklyAiLayout& date_layout, const FleetPowerCacheLayout& layout,
                                 PowerClock clock) noexcept {
    image = base;
    date = date_layout;
    ships_offset = layout.ships_offset;
    ship_count_offset = layout.ship_count_offset;
    max_age_ms = layout.max_age_ms;
    sites.bind(base, layout.sites, layout.site_count);
    clock_ms = clock ? clock : &tick_ms;
    for (auto& slot : table) for (auto& by_type : slot) for (auto& e : by_type) e.valid = false;
    kept = 0; computed = 0; passed = 0; gui_passed = 0;
}

std::int64_t* calc_military_power_entry(const void* fleet, std::int64_t* out, std::uint64_t type, std::uint64_t cached) {
    return answer(fleet, out, type, cached, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

std::uint64_t fleet_power_cache_kept() noexcept { return kept.load(std::memory_order_relaxed); }
std::uint64_t fleet_power_cache_computed() noexcept { return computed.load(std::memory_order_relaxed); }
std::uint64_t fleet_power_cache_passed() noexcept { return passed.load(std::memory_order_relaxed); }
std::uint64_t fleet_power_cache_gui_passed() noexcept { return gui_passed.load(std::memory_order_relaxed); }
}

// The activity summary's view of the counts above (feature_activity.hpp). Only the reviewed GUI sites' calls are the
// feature's chances: the AI's and the simulation's calls are never its to answer, so they are not counted here. A run
// without a player at the mouse gives it few chances.
namespace {
void read_fleet_power_cache_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::fleet_power_cache_kept();
    t[1] = smt::fleet_power_cache_computed();
    t[2] = smt::fleet_power_cache_gui_passed();
}
smt::ActivityCounter fleet_power_cache_activity{"fleet_power_cache", smt::fleet_power_cache,
                                    {{smt::activity_work, "GUI fleet power answers kept"},
                                     {smt::activity_other, "computed and kept"},
                                     {smt::activity_declined, "GUI call left to the engine (another thread, type or flag; no game date)"}},
                                    &read_fleet_power_cache_activity};
}
