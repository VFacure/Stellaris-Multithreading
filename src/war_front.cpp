#include "war_front.hpp"
#include "feature_activity.hpp"
#include "game_epoch.hpp"
#include "ship_daily.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <climits>
#include <mutex>
#include <vector>

namespace smt {
namespace {
// Written by configure_war_front before the weekly gates are given the test; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
ShipDailyLayout fleets{};
LogisticsCacheLayout systems{};

template <class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

constexpr std::int32_t never = INT32_MIN / 2;

// One game day's answers, by country index. Two tables, one per day parity, so a table is never rebuilt while the day
// it serves can still be read (ai_unmet_monthly's contact table works the same way). `key` is the day's game_day_key,
// so a day of another game state never matches.
struct FrontDay {
    std::atomic<std::int64_t> key{0};
    std::vector<std::uint32_t> id;     // the country's full id when the pass ran (0: no country at that index)
    std::vector<std::int32_t> wars;    // its war count then
    std::vector<std::uint8_t> reason;  // FrontReason
};
FrontDay front_days[2];
std::mutex front_lock;

// Under front_lock: what the passes remember, by country index, within one game state.
struct History {
    std::uint32_t id = 0;
    std::int32_t wars = 0, war_since = never, last_front = never;
};
std::vector<History> history;
std::uint64_t history_epoch = 0;

std::atomic<std::uint64_t> reason_totals[front_reason_count];
std::atomic<std::uint64_t> pass_total{0}, fleet_total{0};

struct Registry {
    const unsigned char* entries = nullptr;
    std::uint32_t count = 0;
    const unsigned char* object(std::uint32_t index) const noexcept {
        return load<const unsigned char*>(entries + index * weekly.registry_entry_stride + weekly.registry_entry_object_offset);
    }
};
Registry registry_at(std::uintptr_t global_rva) noexcept {
    const auto* registry = load<const unsigned char*>(image + global_rva);
    if (!registry) return {};
    const auto* entries = load<const unsigned char*>(registry + weekly.registry_entries_offset);
    return {entries, entries ? load<std::uint32_t>(registry + weekly.registry_count_offset) : 0};
}

// The country index an id names in this pass, or -1 when the id is not the live country at its index.
std::int64_t country_index(const FrontDay& t, std::uint32_t id) noexcept {
    const std::uint32_t index = id & 0xffffffu;
    return index < t.id.size() && t.id[index] == id && id ? static_cast<std::int64_t>(index) : -1;
}

// The system a fleet is in, by the chain the engine's logistics pass takes (logistics_cache.hpp): the location virtual,
// the system id it names, the system registry. Null for a stale id or the null system.
const unsigned char* fleet_system(const unsigned char* fleet, const Registry& system_registry,
                                  const unsigned char* null_system) noexcept {
    using Location = const unsigned char* (*)(const unsigned char*);
    const unsigned char* self = fleet + systems.location_offset;
    const auto* vtable = load<const unsigned char*>(self);
    if (!vtable) return nullptr;
    const unsigned char* location = load<Location>(vtable + systems.location_slot)(self);
    if (!location) return nullptr;
    const std::uint32_t id = load<std::uint32_t>(location + systems.location_system_id);
    if ((id & 0xffffffu) >= system_registry.count) return nullptr;
    const unsigned char* system = system_registry.object(id & 0xffffffu);
    if (!system || system == null_system || load<std::uint32_t>(system + systems.system_id) != id) return nullptr;
    return system;
}

constexpr std::uint8_t seen_combat = 1, seen_border = 2;

// The day's pass, under front_lock: every country's id and war count, every live fleet's front signals, then each
// country's reason from its signals and its history. Allocates; the caller catches.
void take_day(FrontDay& t, std::int64_t key) {
    const std::int32_t today = day_of_key(key);
    const std::uint64_t epoch = static_cast<std::uint64_t>(key) >> 32;
    if (epoch != history_epoch) {
        history.clear();  // another game state: no war of the old one carries over
        history_epoch = epoch;
    }
    const Registry countries = registry_at(weekly.country_registry_global_rva);
    t.id.assign(countries.count, 0);
    t.wars.assign(countries.count, 0);
    t.reason.assign(countries.count, static_cast<std::uint8_t>(FrontReason::joined_war));
    if (history.size() < countries.count) history.resize(countries.count);
    for (std::uint32_t i = 0; i < countries.count; ++i) {
        const unsigned char* country = countries.object(i);
        if (!country) continue;
        t.id[i] = load<std::uint32_t>(country + weekly.country_id_offset);
        t.wars[i] = load<std::int32_t>(country + weekly.at_war_offset);
    }

    // The fleets: a fleet in combat is a front for its owner; a fleet of an empire at war in a system owned by another
    // empire at war is a front for both.
    std::vector<std::uint8_t> seen(countries.count, 0);
    const Registry fleet_registry = registry_at(fleets.fleet_registry_rva);
    const Registry system_registry = registry_at(systems.system_registry_rva);
    const auto* null_fleet = load<const unsigned char*>(image + fleets.null_fleet_rva);
    const auto* null_system = load<const unsigned char*>(image + systems.null_system_rva);
    std::uint64_t live = 0;
    for (std::uint32_t f = 0; f < fleet_registry.count; ++f) {
        const unsigned char* fleet = fleet_registry.object(f);
        if (!fleet || fleet == null_fleet || (load<std::uint32_t>(fleet + fleets.fleet_id) & 0xffffffu) != f) continue;
        ++live;
        const std::int64_t owner = country_index(t, load<std::uint32_t>(fleet + fleets.fleet_owner_id));
        if (owner < 0 || !t.wars[owner]) continue;
        if (fleet_in_combat(fleet, fleets)) seen[owner] |= seen_combat;
        const unsigned char* system = fleet_system(fleet, system_registry, null_system);
        if (!system) continue;
        const std::int64_t host = country_index(t, load<std::uint32_t>(system + systems.system_owner_id));
        if (host < 0 || host == owner || !t.wars[host]) continue;
        seen[owner] |= seen_border;
        seen[host] |= seen_border;
    }

    std::uint64_t counted[front_reason_count]{};
    for (std::uint32_t i = 0; i < countries.count; ++i) {
        History& h = history[i];
        if (h.id != t.id[i]) h = History{t.id[i]};  // a new country at this index: no war seen yet
        if (!t.id[i]) continue;
        // A war count above the last pass's is a war joined since; the first pass of a game state sees every war so.
        if (t.wars[i] > h.wars) h.war_since = today;
        h.wars = t.wars[i];
        if (seen[i]) h.last_front = today;
        FrontReason why = FrontReason::weekly;
        if (seen[i] & seen_combat) why = FrontReason::combat;
        else if (seen[i] & seen_border) why = FrontReason::border;
        else if (today - h.last_front < war_front_hold_days) why = FrontReason::recent_front;
        else if (today - h.war_since < war_front_hold_days) why = FrontReason::joined_war;
        t.reason[i] = static_cast<std::uint8_t>(why);
        const unsigned char* country = countries.object(i);
        if (t.wars[i] && country && country_is_ai(country, weekly)) ++counted[static_cast<int>(why)];
    }
    for (int r = 0; r < front_reason_count; ++r) reason_totals[r].fetch_add(counted[r], std::memory_order_relaxed);
    pass_total.fetch_add(1, std::memory_order_relaxed);
    fleet_total.fetch_add(live, std::memory_order_relaxed);
    t.key.store(key, std::memory_order_release);
}

// Today's table, taken by the first thread that asks on a new day; null when the day cannot be read or the pass failed.
// The fast path reads only the date and the epoch: game_day_key, which watches the game state for a load, is called
// once per day, under the lock.
const FrontDay* today_table() noexcept {
    const std::int32_t day = engine_day(image, weekly);
    if (day < 0) return nullptr;
    const std::int64_t key = static_cast<std::int64_t>(game_epoch() << 32) | (static_cast<std::int64_t>(day) + 1);
    const FrontDay& fast = front_days[day & 1];
    if (fast.key.load(std::memory_order_acquire) == key) return &fast;
    try {
        std::lock_guard<std::mutex> lock(front_lock);
        const std::int64_t now = game_day_key(image, weekly);
        if (!now) return nullptr;
        FrontDay& t = front_days[day_of_key(now) & 1];
        if (t.key.load(std::memory_order_relaxed) != now) take_day(t, now);
        return &t;
    } catch (...) {
        return nullptr;  // no memory for the day's table: every war keeps the daily rhythm
    }
}

FrontReason reason_today(const unsigned char* country) noexcept {
    if (!image || !country) return FrontReason::joined_war;
    const FrontDay* t = today_table();
    if (!t) return FrontReason::joined_war;
    const std::uint32_t id = load<std::uint32_t>(country + weekly.country_id_offset);
    const std::int64_t index = country_index(*t, id);
    if (index < 0) return FrontReason::joined_war;
    // A war joined after the day's pass keeps the empire daily at once.
    if (load<std::int32_t>(country + weekly.at_war_offset) > t->wars[index]) return FrontReason::joined_war;
    return static_cast<FrontReason>(t->reason[index]);
}

// The activity summary (feature_activity.hpp): AI empire-days at war, kept weekly or daily and why, one count per
// empire per day from the day's pass.
void read_front_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    for (int r = 0; r < front_reason_count; ++r) out[r] = reason_totals[r].load(std::memory_order_relaxed);
}
ActivityCounter front_activity{"war_front_cadence", Feature2::war_front_cadence,
                               {{activity_work, "at war, kept weekly (no front)"},
                                {activity_declined, "at war, daily (front: in combat)"},
                                {activity_declined, "at war, daily (front: across a border with another empire at war)"},
                                {activity_declined, "at war, daily (a front in the last 30 days)"},
                                {activity_declined, "at war, daily (joined a war in the last 30 days, or since the load)"}},
                               &read_front_activity};
}

void configure_war_front(const unsigned char* base, const WeeklyAiLayout& weekly_layout, const ShipDailyLayout& fleet_layout,
                         const LogisticsCacheLayout& system_layout) noexcept {
    weekly = weekly_layout;
    fleets = fleet_layout;
    systems = system_layout;
    image = base;
}

bool war_front_keeps_daily(const unsigned char* country) noexcept { return reason_today(country) != FrontReason::weekly; }

FrontReason war_front_reason(const unsigned char* country) noexcept { return reason_today(country); }

WarFrontTotals war_front_totals() noexcept {
    WarFrontTotals t;
    for (int r = 0; r < front_reason_count; ++r) t.reasons[r] = reason_totals[r].load(std::memory_order_relaxed);
    t.passes = pass_total.load(std::memory_order_relaxed);
    t.fleets = fleet_total.load(std::memory_order_relaxed);
    return t;
}

void reset_war_front_for_tests() noexcept {
    std::lock_guard<std::mutex> lock(front_lock);
    for (auto& t : front_days) t.key.store(0, std::memory_order_relaxed);
    history.clear();
    history_epoch = 0;
    for (auto& r : reason_totals) r.store(0, std::memory_order_relaxed);
    pass_total.store(0, std::memory_order_relaxed);
    fleet_total.store(0, std::memory_order_relaxed);
}
}
