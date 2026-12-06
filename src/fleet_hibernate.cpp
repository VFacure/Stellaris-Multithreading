#include "fleet_hibernate.hpp"
#include "engine_caller.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include "game_epoch.hpp"
#include "ship_daily.hpp"
#include "weekly_ai.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include "feature_activity.hpp"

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
std::atomic<std::uint64_t> reason_counts[sleep_reason_count];

// The 30-day window, on the main thread only (the serial update's repair calls): the totals at its start, and its days.
void (*log_sink)(const char*) = nullptr;
std::uint64_t window_epoch = 0, repair_calls = 0;
std::int32_t window_first = -1;
FleetHibernateTotals window_base{};

void note_window() noexcept;

template <class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

__attribute__((noinline)) std::uintptr_t repair(void* ship, std::uintptr_t from) {
    if (from == repair_return && (++repair_calls & 255) == 0) note_window();
    if (from == repair_return && ship_repair_sleeps(static_cast<const unsigned char*>(ship))) {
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

SleepReason ship_sleep_reason(const unsigned char* ship) noexcept {
    const unsigned char* fleet = ship_fleet(ship);
    // The engine's null fleet stands in for a stale id: such a ship never sleeps.
    if (!fleet || fleet == load<const unsigned char*>(image + daily.null_fleet_rva)) return SleepReason::stale_fleet;
    // The weekly cadence even for a country on ai_unmet_monthly's monthly planning: a ship's state refreshes weekly.
    if (!ai_week_off_day(country_by_id(image, weekly, load<std::uint32_t>(fleet + daily.fleet_owner_id))))
        return SleepReason::owner_day;
    if (fleet_in_combat(fleet)) return SleepReason::combat;
    if (fleet_moving(fleet)) return SleepReason::moving;
    if (!ship_at_full_strength(ship)) return SleepReason::damaged;
    return SleepReason::slept;
}

bool ship_sleeps(const unsigned char* ship) noexcept { return ship_sleep_reason(ship) == SleepReason::slept; }

bool ship_repair_sleeps(const unsigned char* ship) noexcept { return ship_sleeps(ship); }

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
    for (auto& r : reason_counts) r = 0;
    window_epoch = 0; repair_calls = 0; window_first = -1; window_base = FleetHibernateTotals{};
}

std::uintptr_t sleep_update_entry(void* ship) {
    const SleepReason why = ship_sleep_reason(static_cast<const unsigned char*>(ship));
    reason_counts[static_cast<int>(why)].fetch_add(1, std::memory_order_relaxed);
    if (why == SleepReason::slept) {
        update_skipped.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    update_run.fetch_add(1, std::memory_order_relaxed);
    return original_sleep_update(ship);
}

std::uintptr_t sleep_repair_entry(void* ship) {
    return repair(ship, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

FleetHibernateTotals fleet_hibernate_totals() noexcept {
    FleetHibernateTotals t{update_skipped.load(std::memory_order_relaxed), update_run.load(std::memory_order_relaxed),
                           repair_skipped.load(std::memory_order_relaxed), repair_run.load(std::memory_order_relaxed)};
    for (int i = 0; i < sleep_reason_count; ++i) t.reasons[i] = reason_counts[i].load(std::memory_order_relaxed);
    return t;
}

bool fleet_hibernate_window_line(const FleetHibernateTotals& d, std::int32_t first_day, std::int32_t last_day, const char* when,
                                 char* out, std::size_t size) noexcept {
    const auto r = [&](SleepReason w) { return static_cast<unsigned long long>(d.reasons[static_cast<int>(w)]); };
    const unsigned long long slept = r(SleepReason::slept);
    const unsigned long long off_days = slept + r(SleepReason::combat) + r(SleepReason::moving) + r(SleepReason::damaged);
    if (!off_days && !r(SleepReason::owner_day) && !r(SleepReason::stale_fleet)) return false;
    int n = std::snprintf(out, size, "fleet_hibernate %s days %d-%d (%d): AI ships asleep on %.1f%% of ship-days on their "
                          "empire's off days (%llu of %llu); awake on an off day: combat %llu, moving %llu, damaged %llu; "
                          "on the empire's own day (weekday, war, a player's): %llu; stale fleet %llu; repair core skipped %llu, ran %llu",
                          when, first_day, last_day, last_day - first_day + 1, off_days ? 100.0 * slept / off_days : 0.0, slept,
                          off_days, r(SleepReason::combat), r(SleepReason::moving), r(SleepReason::damaged), r(SleepReason::owner_day),
                          r(SleepReason::stale_fleet), static_cast<unsigned long long>(d.repair_skipped),
                          static_cast<unsigned long long>(d.repair_run));
    return n > 0 && static_cast<std::size_t>(n) < size;
}

void set_fleet_hibernate_sink(void (*sink)(const char* line)) noexcept { log_sink = sink; }

namespace {
void note_window() noexcept {
    const std::int64_t key = game_day_key(image, weekly);
    if (!key) return;
    const std::uint64_t epoch = static_cast<std::uint64_t>(key) >> 32;
    const std::int32_t day = day_of_key(key);
    const FleetHibernateTotals now = fleet_hibernate_totals();
    if (epoch != window_epoch || window_first < 0 || day < window_first) {
        // A new game state (or the first read): the window starts here.
        window_epoch = epoch; window_first = day; window_base = now;
        return;
    }
    if (day - window_first < fleet_hibernate_window_days) return;
    FleetHibernateTotals d;
    d.update_skipped = now.update_skipped - window_base.update_skipped;
    d.update_run = now.update_run - window_base.update_run;
    d.repair_skipped = now.repair_skipped - window_base.repair_skipped;
    d.repair_run = now.repair_run - window_base.repair_run;
    for (int i = 0; i < sleep_reason_count; ++i) d.reasons[i] = now.reasons[i] - window_base.reasons[i];
    SYSTEMTIME t;
    GetLocalTime(&t);
    char when[32], line[512];
    std::snprintf(when, sizeof when, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    if (fleet_hibernate_window_line(d, window_first, day - 1, when, line, sizeof line)) {
        if (log_sink) log_sink(line); else append_dll_log(line);
    }
    window_first = day; window_base = now;
}
}
}

// The 30-day activity summary (feature_activity.hpp): what the hibernation did, read from its own totals. A ship awake on
// its owner's own day is the weekly cadence, not a decline; the other reasons are the chances it declined.
namespace smt {
namespace {
void read_hibernate_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const FleetHibernateTotals t = fleet_hibernate_totals();
    out[0] = t.update_skipped;
    out[1] = t.repair_skipped;
    out[2] = t.reasons[static_cast<int>(SleepReason::owner_day)];
    out[3] = t.reasons[static_cast<int>(SleepReason::moving)];
    out[4] = t.reasons[static_cast<int>(SleepReason::combat)];
    out[5] = t.reasons[static_cast<int>(SleepReason::damaged)];
    out[6] = t.reasons[static_cast<int>(SleepReason::stale_fleet)];
}
ActivityCounter hibernate_activity{"fleet_hibernate", Feature2::fleet_hibernate,
                                   {{activity_work, "ship-days asleep"}, {activity_work, "repairs skipped"},
                                    {activity_other, "awake on the owner's own day"}, {activity_declined, "moving"},
                                    {activity_declined, "in combat"}, {activity_declined, "damaged"},
                                    {activity_declined, "stale fleet"}},
                                   &read_hibernate_activity};
}
}
