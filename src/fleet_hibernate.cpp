#include "fleet_hibernate.hpp"
#include "build_guard.hpp"
#include "ship_daily.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>

namespace smt {
SleepRoutine original_sleep_update = nullptr;
SleepRoutine original_sleep_repair = nullptr;

namespace {
// Written by configure_fleet_hibernate before either hook is enabled; read-only afterwards. The update hook runs on
// the engine's parallel workers, the repair hook on the main thread; both only read engine state.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
FleetHibernateLayout bound{};
ShipDailyLayout daily{};
std::uintptr_t repair_return = 0;
std::atomic<std::uint64_t> update_skipped{0}, update_run{0}, repair_skipped{0}, repair_run{0};

template <class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

__attribute__((noinline)) std::uintptr_t repair(void* ship, std::uintptr_t from) {
    if (from == repair_return && ship_sleeps(static_cast<const unsigned char*>(ship))) {
        repair_skipped.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    repair_run.fetch_add(1, std::memory_order_relaxed);
    return original_sleep_repair(ship);
}
}

bool fleet_moving(const unsigned char* fleet) noexcept {
    return ((load<std::uint32_t>(fleet + bound.fleet_flags) >> bound.fleet_moving_bit) & 1u) != 0;
}

bool ship_sleeps(const unsigned char* ship) noexcept {
    const unsigned char* fleet = ship_fleet(ship);
    // The engine's null fleet stands in for a stale id: such a ship never sleeps.
    if (!fleet || fleet == load<const unsigned char*>(image + daily.null_fleet_rva)) return false;
    if (fleet_in_combat(fleet) || fleet_moving(fleet) || !ship_at_full_strength(ship)) return false;
    return ai_cadence_skip(country_by_id(image, weekly, load<std::uint32_t>(fleet + daily.fleet_owner_id)));
}

bool fleet_hibernate_routines_match(const unsigned char* base, const ShipDailyLayout& ship_daily, const FleetHibernateLayout& layout) noexcept {
    const Routine* routines[] = {&layout.update, &layout.serial_update, &layout.repair};
    for (const Routine* r : routines)
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    // The hooked update is the ship daily layout's update, and its lookups are the ones this gate reuses.
    if (layout.update.rva != ship_daily.update.rva || !ship_daily.update.size) return false;
    // The repair return address must follow a 5-byte call to the repair core inside the serial update.
    const std::uintptr_t ret = layout.repair_return;
    if (ret < layout.serial_update.rva + 5 || ret > layout.serial_update.rva + layout.serial_update.size) return false;
    const unsigned char* call = base + ret - 5;
    std::int32_t rel;
    std::memcpy(&rel, call + 1, 4);
    return call[0] == 0xe8 && ret + static_cast<std::int64_t>(rel) == layout.repair.rva && layout.fleet_moving_bit < 32;
}

void configure_fleet_hibernate(const unsigned char* base, const WeeklyAiLayout& weekly_layout, const ShipDailyLayout& ship_daily,
                               const FleetHibernateLayout& layout) noexcept {
    daily = ship_daily;
    image = base;
    weekly = weekly_layout;
    bound = layout;
    repair_return = reinterpret_cast<std::uintptr_t>(base) + layout.repair_return;
    update_skipped = 0; update_run = 0; repair_skipped = 0; repair_run = 0;
}

std::uintptr_t sleep_update_entry(void* ship) {
    if (ship_sleeps(static_cast<const unsigned char*>(ship))) {
        update_skipped.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    update_run.fetch_add(1, std::memory_order_relaxed);
    return original_sleep_update(ship);
}

std::uintptr_t sleep_repair_entry(void* ship) {
    return repair(ship, reinterpret_cast<std::uintptr_t>(__builtin_return_address(0)));
}

FleetHibernateTotals fleet_hibernate_totals() noexcept {
    return {update_skipped.load(std::memory_order_relaxed), update_run.load(std::memory_order_relaxed),
            repair_skipped.load(std::memory_order_relaxed), repair_run.load(std::memory_order_relaxed)};
}
}
