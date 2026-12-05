#include "fleet_reinforce_throttle.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "gui_cache.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>

namespace smt {
GridUpdate original_grid_update = nullptr;

namespace {
std::uint64_t tick_ms() { return GetTickCount64(); }

// Written by configure_fleet_reinforce_throttle before the hook is enabled; read-only afterwards.
std::size_t controller_offset = 0, flag_offset = 0;
std::uint64_t interval_ms = 0;
GuiSites sites;
ThrottleClock clock_ms = &tick_ms;
// Only the GUI thread reads or writes it (on_gui_thread).
std::uint64_t last_pass = 0;
bool passed_once = false;
std::atomic<std::uint64_t> held{0}, passed{0};

__attribute__((noinline)) std::uint64_t answer(void* controller, void* templates, void* window, void* grid, std::uintptr_t from) {
    if (controller && sites.contains(from) && on_gui_thread()) {
        auto* flag = reinterpret_cast<volatile std::uint8_t*>(static_cast<unsigned char*>(controller) - controller_offset + flag_offset);
        if (*flag) {
            const std::uint64_t now = clock_ms();
            if (passed_once && now >= last_pass && now - last_pass < interval_ms) {
                *flag = 0;
                held.fetch_add(1, std::memory_order_relaxed);
            } else {
                last_pass = now;
                passed_once = true;
                passed.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return original_grid_update(controller, templates, window, grid);
}
}

bool fleet_reinforce_throttle_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& throttle = build.fleet_reinforce_throttle;
    return throttle.grid_update.size && throttle.interval_ms && throttle.controller_offset &&
           expected_code(base + throttle.grid_update.rva, throttle.grid_update.size, throttle.grid_update.sha256) &&
           gui_sites_match(base, throttle.sites, throttle.site_count, throttle.grid_update.rva);
}

void configure_fleet_reinforce_throttle(const unsigned char* base, const ReinforceThrottleLayout& layout, ThrottleClock clock) noexcept {
    controller_offset = layout.controller_offset;
    flag_offset = layout.flag_offset;
    interval_ms = layout.interval_ms;
    sites.bind(base, layout.sites, layout.site_count);
    clock_ms = clock ? clock : &tick_ms;
    last_pass = 0;
    passed_once = false;
    held = 0; passed = 0;
}

std::uint64_t grid_update_entry(void* controller, void* templates, void* window, void* grid) {
    return answer(controller, templates, window, grid, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

std::uint64_t fleet_reinforce_throttle_held() noexcept { return held.load(std::memory_order_relaxed); }
std::uint64_t fleet_reinforce_throttle_passed() noexcept { return passed.load(std::memory_order_relaxed); }
}

// The activity summary's view of the counts above (feature_activity.hpp). A GUI pass: it runs only while the fleet
// manager's window is open.
namespace {
void read_reinforce_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::fleet_reinforce_throttle_held();
    t[1] = smt::fleet_reinforce_throttle_passed();
}
smt::ActivityCounter reinforce_activity{"fleet_reinforce_throttle", smt::fleet_reinforce_throttle,
                                        {{smt::activity_work, "reinforcement passes held"},
                                         {smt::activity_other, "passes run (once a second)"}},
                                        &read_reinforce_activity};
}
