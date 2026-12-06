#include "daily_ship_prefetch.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <atomic>
#include <cstring>
#include <xmmintrin.h>

// The relay jumps through this; configure_daily_ship_prefetch sets it before the site is written.
extern "C" const void* smt_daily_ship_prefetch_target = nullptr;

namespace smt {
namespace {
using namespace daily_ship_prefetch_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

unsigned char* image = nullptr;
DailyShipPrefetchLayout bound{};
ShipDailyLayout ship_fields{};
WeeklyAiLayout country_fields{};
std::size_t flags_field = 0;

// Only the main thread runs the loop, so a counter is a plain load and store; the activity line reads it from another
// thread.
std::atomic<std::uint64_t> calls{0}, ships{0}, fleets{0}, countries{0}, missing{0};
void bump(std::atomic<std::uint64_t>& counter) noexcept {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

DailyShipPrefetchObserver observer = nullptr;   // tests only

inline void ask(const unsigned char* address) noexcept {
    if (observer) observer(address);
    _mm_prefetch(reinterpret_cast<const char*>(address), _MM_HINT_T0);
}
// Each 64-byte line of `object` at the given offsets, once.
template <std::size_t N> void ask_lines(const unsigned char* object, const std::size_t (&offsets)[N]) noexcept {
    std::uintptr_t asked[N];
    std::size_t n = 0;
    for (std::size_t offset : offsets) {
        const std::uintptr_t line = (reinterpret_cast<std::uintptr_t>(object) + offset) & ~std::uintptr_t{63};
        bool seen = false;
        for (std::size_t k = 0; k < n; ++k) seen = seen || asked[k] == line;
        if (seen) continue;
        asked[n++] = line;
        ask(reinterpret_cast<const unsigned char*>(line));
    }
}

// An object table as the engine reads it: its slot array and capacity, from the table object a global names.
struct Table { const unsigned char* slots = nullptr; std::uint32_t capacity = 0; };
Table table_at(std::uintptr_t global_rva, std::size_t slots_at, std::size_t capacity_at) noexcept {
    const unsigned char* object = load<const unsigned char*>(image + global_rva);
    if (!object) return {};
    return {load<const unsigned char*>(object + slots_at), load<std::uint32_t>(object + capacity_at)};
}
// The slot entry an id names, or null when its index is past the table. Computing it reads nothing.
const unsigned char* slot_of(const Table& t, std::size_t stride, std::size_t object_at, std::uint32_t id) noexcept {
    const std::uint32_t index = id & slot_mask;
    return t.slots && index < t.capacity ? t.slots + static_cast<std::size_t>(index) * stride + object_at : nullptr;
}

// The chain of one place of the list, resolved through the tables now: the ship its id names, the ship's fleet (checked
// by its id), the fleet's owner country (checked by its id). Every object read is one a table slot names at this moment,
// so it is live; nothing found in an earlier call is kept. The earlier links are in the cache: an earlier call asked for
// them.
struct Chain {
    const unsigned char* ship = nullptr;
    const unsigned char* fleet_slot = nullptr;
    const unsigned char* fleet = nullptr;
    const unsigned char* country_slot = nullptr;
    std::uint32_t owner = 0;
};
struct Tables { Table ships, fleets, countries; };
enum class Depth { ship, fleet_slot, fleet, country_slot };
Chain resolve(const Tables& t, std::uint32_t id, Depth depth) noexcept {
    const WeeklyAiLayout& w = country_fields;
    Chain c;
    const unsigned char* slot = slot_of(t.ships, slot_size, slot_object, id);
    c.ship = slot ? load<const unsigned char*>(slot) : nullptr;
    if (!c.ship || depth == Depth::ship) return c;
    const std::uint32_t fleet_id = load<std::uint32_t>(c.ship + ship_fields.ship_fleet_id);
    c.fleet_slot = slot_of(t.fleets, w.registry_entry_stride, w.registry_entry_object_offset, fleet_id);
    if (!c.fleet_slot || depth == Depth::fleet_slot) return c;
    const unsigned char* fleet = load<const unsigned char*>(c.fleet_slot);
    if (!fleet || load<std::uint32_t>(fleet + ship_fields.fleet_id) != fleet_id) return c;
    c.fleet = fleet;
    if (depth == Depth::fleet) return c;
    c.owner = load<std::uint32_t>(fleet + ship_fields.fleet_owner_id);
    c.country_slot = slot_of(t.countries, w.registry_entry_stride, w.registry_entry_object_offset, c.owner);
    return c;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const DailyShipPrefetchTotals t = daily_ship_prefetch_totals();
    out[0] = t.ships + t.fleets + t.countries;
    out[1] = t.ships;
    out[2] = t.fleets;
    out[3] = t.countries;
    out[4] = t.missing;
}
ActivityCounter daily_ship_prefetch_activity{"daily_ship_prefetch", Feature2::daily_ship_prefetch,
                                             {{activity_work, "ships, fleets and countries read ahead"},
                                              {activity_other, "ships"},
                                              {activity_other, "fleets"},
                                              {activity_other, "countries"},
                                              {activity_declined, "stages that found nothing"}},
                                             &read_activity};
}

bool daily_ship_prefetch_routines_match(const unsigned char* base, const DailyShipPrefetchLayout& l) noexcept {
    if (!l.day.size || !expected_code(base + l.day.rva, l.day.size, l.day.sha256)) return false;
    return l.ship_call >= l.day.rva && l.ship_call + direct_call_length <= l.day.rva + l.day.size && l.ship_target &&
           is_direct_call(base + l.ship_call, base + l.ship_target) && l.ship_table_global_rva;
}

void configure_daily_ship_prefetch(unsigned char* base, const DailyShipPrefetchLayout& layout, const ShipDailyLayout& ship_layout,
                                   const WeeklyAiLayout& country_layout, std::size_t fleet_flags) noexcept {
    image = base;
    bound = layout;
    ship_fields = ship_layout;
    country_fields = country_layout;
    flags_field = fleet_flags;
    smt_daily_ship_prefetch_target = base + layout.ship_target;
}

std::size_t prepare_daily_ship_prefetch(unsigned char* base, const DailyShipPrefetchLayout& l,
                                        CallRedirect (&out)[daily_ship_prefetch_sites]) noexcept {
    const DirectCallTarget targets[daily_ship_prefetch_sites] = {
        {base + l.ship_call, base + l.ship_target, reinterpret_cast<const void*>(&smt_daily_ship_prefetch_relay)}};
    return prepare_direct_call_redirects(targets, daily_ship_prefetch_sites, out) ? daily_ship_prefetch_sites : 0;
}

DailyShipPrefetchTotals daily_ship_prefetch_totals() noexcept {
    DailyShipPrefetchTotals t;
    t.calls = calls.load(); t.ships = ships.load(); t.fleets = fleets.load(); t.countries = countries.load();
    t.missing = missing.load();
    return t;
}

void reset_daily_ship_prefetch_for_tests() noexcept {
    for (auto* counter : {&calls, &ships, &fleets, &countries, &missing}) counter->store(0);
}

void set_daily_ship_prefetch_observer(DailyShipPrefetchObserver seen) noexcept { observer = seen; }
}

// The loop, at its call for the ship at `index` of `count`, with its frame: each stage for its own place ahead.
extern "C" void smt_daily_ship_prefetch_ahead(std::uint64_t index, std::uint64_t count, const unsigned char* frame) noexcept {
    using namespace smt;
    using namespace smt::daily_ship_prefetch_shape;
    bump(calls);
    if (!frame || index >= count) return;
    const auto* list = load<const std::uint32_t*>(frame + list_in_frame);
    if (!list) return;
    const WeeklyAiLayout& w = country_fields;
    const Tables t{table_at(bound.ship_table_global_rva, table_slots, table_capacity),
                   table_at(ship_fields.fleet_registry_rva, w.registry_entries_offset, w.registry_count_offset),
                   table_at(w.country_registry_global_rva, w.registry_entries_offset, w.registry_count_offset)};
    const std::uint64_t left = count - index;

    // Ahead 6: the ship's slot.
    if (left > 6)
        if (const unsigned char* slot = slot_of(t.ships, slot_size, slot_object, list[index + 6])) ask(slot);
    // Ahead 5: the ship (its slot asked a call ago): its flags and fleet id lines.
    if (left > 5) {
        const Chain c = resolve(t, list[index + 5], Depth::ship);
        if (c.ship) {
            const std::size_t lines[] = {ship_flags, ship_fields.ship_fleet_id};
            ask_lines(c.ship, lines);
            bump(ships);
        } else {
            bump(missing);
        }
    }
    // Ahead 4: the fleet's slot, from the ship's fleet id.
    if (left > 4) {
        const Chain c = resolve(t, list[index + 4], Depth::fleet_slot);
        if (c.fleet_slot) ask(c.fleet_slot); else bump(missing);
    }
    // Ahead 3: the fleet: its id, owner, flags and combat lines.
    if (left > 3) {
        const Chain c = resolve(t, list[index + 3], Depth::fleet);
        if (c.fleet) {
            const std::size_t lines[] = {ship_fields.fleet_id, ship_fields.fleet_owner_id, flags_field, ship_fields.fleet_combat,
                                         ship_fields.fleet_combat_flag};
            ask_lines(c.fleet, lines);
            bump(fleets);
        } else {
            bump(missing);
        }
    }
    // Ahead 2: the combat part's count line, and the owner country's slot.
    if (left > 2) {
        const Chain c = resolve(t, list[index + 2], Depth::country_slot);
        if (c.fleet) {
            if (const unsigned char* combat = load<const unsigned char*>(c.fleet + ship_fields.fleet_combat))
                ask(combat + ship_fields.combat_count);
            if (c.country_slot) ask(c.country_slot); else bump(missing);
        }
    }
    // Ahead 1: the country, checked by its id: its id line.
    if (left > 1) {
        const Chain c = resolve(t, list[index + 1], Depth::country_slot);
        const unsigned char* country = c.country_slot ? load<const unsigned char*>(c.country_slot) : nullptr;
        if (country && load<std::uint32_t>(country + w.country_id_offset) == c.owner) {
            ask(country + w.country_id_offset);
            bump(countries);
        } else if (c.fleet) {
            bump(missing);
        }
    }
}
