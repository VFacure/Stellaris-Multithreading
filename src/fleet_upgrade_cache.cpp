#include "fleet_upgrade_cache.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "weekly_ai.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cstring>

namespace smt {
CanAffordUpgrade original_can_afford_upgrade = nullptr;

namespace {
// One entry per selected fleet's button; a selection larger than this only costs misses.
constexpr std::size_t slot_bits = 4, slot_count = std::size_t{1} << slot_bits;
// A longer reason is left to the engine every time.
constexpr std::size_t max_reason = 1024;

std::uint64_t tick_ms() { return GetTickCount64(); }

using Append = void* (*)(void* cstring, const char* chars, std::size_t length);

// Written by configure_fleet_upgrade_cache before the hook is enabled; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout date{};
FleetUpgradeCacheLayout bound{};
Append append = nullptr;
GuiSites sites;
UpgradeClock clock_ms = &tick_ms;
GuiInputSampler input_now = &sample_gui_input;

struct Entry {
    const void* fleet; std::uint64_t ships; std::uint64_t built; std::uint64_t epoch;
    std::int32_t count; std::int32_t day; bool result; bool valid;
    std::size_t length; char reason[max_reason];
};
// Per fleet slot, one entry for calls with a reason string and one for calls without.
Entry table[slot_count][2];
std::atomic<std::uint64_t> kept{0}, computed{0}, passed{0};

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

// The engine's CString keeps an MSVC string at `reason_text_offset`: 16 bytes of inline text or a pointer, then the
// size and the capacity. The text is inline while the capacity is below 16.
std::size_t text_size(const void* reason) noexcept {
    return load<std::size_t>(static_cast<const unsigned char*>(reason) + bound.reason_text_offset + 0x10);
}
const char* text_data(const void* reason) noexcept {
    const auto* text = static_cast<const unsigned char*>(reason) + bound.reason_text_offset;
    return load<std::size_t>(text + 0x18) >= 16 ? load<const char*>(text) : reinterpret_cast<const char*>(text);
}

__attribute__((noinline)) bool answer(const void* fleet, void* reason, std::uintptr_t from) {
    std::int32_t day = -1;
    if (!fleet || !sites.contains(from) || (reason && text_size(reason) != 0) || (day = engine_day(image, date)) < 0 ||
        !on_gui_thread()) {
        passed.fetch_add(1, std::memory_order_relaxed);
        return original_can_afford_upgrade(fleet, reason);
    }
    const auto* object = static_cast<const unsigned char*>(fleet);
    const std::uint64_t ships = load<std::uint64_t>(object + bound.ships_offset);
    const std::int32_t count = load<std::int32_t>(object + bound.ship_count_offset);
    const std::uint64_t now = clock_ms();
    const GuiInput input = input_now(now);
    const bool settled = input.changed_ms == 0 || now - input.changed_ms >= bound.settle_ms;
    const auto slot = static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(fleet) * 0x9e3779b97f4a7c15ull) >> (64 - slot_bits));
    Entry& e = table[slot][reason ? 1 : 0];
    // Nothing is stored while unsettled, and an entry from before the last input carries an older epoch.
    if (e.valid && e.fleet == fleet && e.ships == ships && e.count == count && e.day == day &&
        e.epoch == input.epoch && now >= e.built && now - e.built < bound.max_age_ms) {
        if (reason && e.length) append(reason, e.reason, e.length);
        kept.fetch_add(1, std::memory_order_relaxed);
        return e.result;
    }
    const bool result = original_can_afford_upgrade(fleet, reason);
    computed.fetch_add(1, std::memory_order_relaxed);
    const std::size_t length = reason ? text_size(reason) : 0;
    e.valid = settled && length <= max_reason;
    if (!e.valid) return result;
    e.fleet = fleet; e.ships = ships; e.count = count; e.day = day;
    e.epoch = input.epoch; e.built = now; e.result = result; e.length = length;
    if (length) std::memcpy(e.reason, text_data(reason), length);
    return result;
}
}

bool fleet_upgrade_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& cache = build.fleet_upgrade_cache;
    return cache.afford.size && cache.append.size && cache.max_age_ms &&
           expected_code(base + cache.afford.rva, cache.afford.size, cache.afford.sha256) &&
           expected_code(base + cache.append.rva, cache.append.size, cache.append.sha256) &&
           gui_sites_match(base, cache.sites, cache.site_count, cache.afford.rva);
}

void configure_fleet_upgrade_cache(const unsigned char* base, const WeeklyAiLayout& date_layout, const FleetUpgradeCacheLayout& layout,
                                   UpgradeClock clock, GuiInputSampler input) noexcept {
    image = base;
    date = date_layout;
    bound = layout;
    append = reinterpret_cast<Append>(const_cast<unsigned char*>(base) + layout.append.rva);
    sites.bind(base, layout.sites, layout.site_count);
    clock_ms = clock ? clock : &tick_ms;
    input_now = input ? input : &sample_gui_input;
    for (auto& slot : table) for (auto& e : slot) e.valid = false;
    kept = 0; computed = 0; passed = 0;
}

bool can_afford_upgrade_entry(const void* fleet, void* reason) {
    return answer(fleet, reason, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

std::uint64_t fleet_upgrade_cache_kept() noexcept { return kept.load(std::memory_order_relaxed); }
std::uint64_t fleet_upgrade_cache_computed() noexcept { return computed.load(std::memory_order_relaxed); }
std::uint64_t fleet_upgrade_cache_passed() noexcept { return passed.load(std::memory_order_relaxed); }
}

// The activity summary's view of the counts above (feature_activity.hpp). A GUI answer: in a run without a player at
// the mouse it has few chances.
namespace {
void read_fleet_upgrade_cache_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::fleet_upgrade_cache_kept();
    t[1] = smt::fleet_upgrade_cache_computed();
    t[2] = smt::fleet_upgrade_cache_passed();
}
smt::ActivityCounter fleet_upgrade_cache_activity{"fleet_upgrade_cache", smt::fleet_upgrade_cache,
                                    {{smt::activity_work, "upgrade affordability answers kept"},
                                     {smt::activity_other, "computed and kept"},
                                     {smt::activity_declined, "left to the engine (not a cacheable call)"}},
                                    &read_fleet_upgrade_cache_activity};
}
