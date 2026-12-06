#include "micro_prefetch.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <atomic>
#include <cstring>
#include <xmmintrin.h>

// The relays jump through these; configure_micro_prefetch sets them before a site is written.
extern "C" const void* smt_micro_prefetch_engage_target = nullptr;
extern "C" const void* smt_micro_prefetch_alive_target = nullptr;

namespace smt {
namespace {
using namespace micro_prefetch_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

unsigned char* image = nullptr;
MicroPrefetchLayout bound{};

// Only the main thread runs the loops, so a counter is a plain load and store; the activity line reads it from another
// thread. The ship loop's count is added to by ship_step_skip's serve run, on the main thread too.
std::atomic<std::uint64_t> engage_calls{0}, engage_ahead{0}, alive_calls{0}, alive_ahead{0}, missing{0}, ships_ahead{0};
void bump(std::atomic<std::uint64_t>& counter) noexcept {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

MicroPrefetchObserver observer = nullptr;   // tests only

// A prefetch into every cache level: no memory changes and no fault, whatever the address.
inline void ask(const unsigned char* address) noexcept {
    if (observer) observer(address);
    _mm_prefetch(reinterpret_cast<const char*>(address), _MM_HINT_T0);
}

// An object table as the loops read it: its slot array and capacity, from the table object the global names.
struct Table { const unsigned char* slots = nullptr; std::uint32_t capacity = 0; };
Table table_at(std::uintptr_t global_rva) noexcept {
    const unsigned char* object = load<const unsigned char*>(image + global_rva);
    if (!object) return {};
    return {load<const unsigned char*>(object + table_slots), load<std::uint32_t>(object + table_capacity)};
}
// The slot entry an id names, or null when its index is past the table. Computing it reads nothing.
const unsigned char* slot_of(const Table& t, std::uint32_t id) noexcept {
    const std::uint32_t index = id & slot_mask;
    return t.slots && index < t.capacity ? t.slots + static_cast<std::size_t>(index) * slot_size + slot_object : nullptr;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const MicroPrefetchTotals t = micro_prefetch_totals();
    out[0] = t.engage_ahead + t.alive_ahead + t.ships_ahead;
    out[1] = t.engage_ahead;
    out[2] = t.alive_ahead;
    out[3] = t.ships_ahead;
    out[4] = t.missing;
}
ActivityCounter micro_prefetch_activity{"micro_prefetch", Feature2::micro_prefetch,
                                        {{activity_work, "fleets and ships read ahead"},
                                         {activity_other, "engagement loop fleets"},
                                         {activity_other, "alive list ships"},
                                         {activity_other, "ship loop ships"},
                                         {activity_declined, "later item not in its table"}},
                                        &read_activity};
}

bool micro_prefetch_routines_match(const unsigned char* base, const MicroPrefetchLayout& l) noexcept {
    if (!l.micro.size || !expected_code(base + l.micro.rva, l.micro.size, l.micro.sha256)) return false;
    const auto inside = [&](std::uintptr_t call) {
        return call >= l.micro.rva && call + direct_call_length <= l.micro.rva + l.micro.size;
    };
    return inside(l.engage_call) && inside(l.alive_call) && l.engage_target && l.alive_target &&
           is_direct_call(base + l.engage_call, base + l.engage_target) &&
           is_direct_call(base + l.alive_call, base + l.alive_target) && l.fleet_list_global_rva &&
           l.fleet_table_global_rva && l.ship_table_global_rva;
}

void configure_micro_prefetch(unsigned char* base, const MicroPrefetchLayout& layout) noexcept {
    image = base;
    bound = layout;
    smt_micro_prefetch_engage_target = base + layout.engage_target;
    smt_micro_prefetch_alive_target = base + layout.alive_target;
}

std::size_t prepare_micro_prefetch(unsigned char* base, const MicroPrefetchLayout& l,
                                   CallRedirect (&out)[micro_prefetch_sites]) noexcept {
    const DirectCallTarget targets[micro_prefetch_sites] = {
        {base + l.engage_call, base + l.engage_target, reinterpret_cast<const void*>(&smt_micro_prefetch_engage_relay)},
        {base + l.alive_call, base + l.alive_target, reinterpret_cast<const void*>(&smt_micro_prefetch_alive_relay)}};
    return prepare_direct_call_redirects(targets, micro_prefetch_sites, out) ? micro_prefetch_sites : 0;
}

std::atomic<std::uint64_t>* micro_prefetch_ship_counter() noexcept { return &ships_ahead; }

MicroPrefetchTotals micro_prefetch_totals() noexcept {
    MicroPrefetchTotals t;
    t.engage_calls = engage_calls.load(); t.engage_ahead = engage_ahead.load();
    t.alive_calls = alive_calls.load(); t.alive_ahead = alive_ahead.load();
    t.missing = missing.load(); t.ships_ahead = ships_ahead.load();
    return t;
}

void reset_micro_prefetch_for_tests() noexcept {
    for (auto* counter : {&engage_calls, &engage_ahead, &alive_calls, &alive_ahead, &missing, &ships_ahead}) counter->store(0);
}

void set_micro_prefetch_observer(MicroPrefetchObserver seen) noexcept { observer = seen; }
}

// The engagement loop, at its call for the fleet at `index` of `count`: the slot of the fleet twice the distance ahead is
// asked for; the fleet the distance ahead is read from its slot (asked for a distance earlier) and its lines asked for.
// The fleet's id is not compared: a wrong guess only asks for lines nobody reads.
extern "C" void smt_micro_prefetch_engage_ahead(std::uint64_t index, std::uint64_t count) noexcept {
    using namespace smt;
    using namespace smt::micro_prefetch_shape;
    bump(engage_calls);
    if (index + distance >= count) return;
    const auto* ids = load<const std::uint32_t*>(image + bound.fleet_list_global_rva);
    const Table fleets = table_at(bound.fleet_table_global_rva);
    if (!ids || !fleets.slots) return;
    if (index == 0)
        for (std::uint64_t k = distance; k < 2 * distance && k < count; ++k)
            if (const unsigned char* slot = slot_of(fleets, ids[k])) ask(slot);
    if (index + 2 * distance < count)
        if (const unsigned char* slot = slot_of(fleets, ids[index + 2 * distance])) ask(slot);
    const unsigned char* slot = slot_of(fleets, ids[index + distance]);
    const unsigned char* fleet = slot ? load<const unsigned char*>(slot) : nullptr;
    if (!fleet) { bump(missing); return; }
    for (const std::size_t field : engage_fleet_fields) ask(fleet + field);
    bump(engage_ahead);
}

// The alive list's loop, at its push for the id at `cursor` (the loop ends at `end`): the same two stages over the ship
// table.
extern "C" void smt_micro_prefetch_alive_ahead(const std::uint32_t* cursor, const std::uint32_t* end) noexcept {
    using namespace smt;
    using namespace smt::micro_prefetch_shape;
    bump(alive_calls);
    if (cursor >= end || static_cast<std::uint64_t>(end - cursor) <= distance) return;
    const std::uint64_t left = static_cast<std::uint64_t>(end - cursor);
    const Table ships = table_at(bound.ship_table_global_rva);
    if (!ships.slots) return;
    if (left > 2 * distance)
        if (const unsigned char* slot = slot_of(ships, cursor[2 * distance])) ask(slot);
    const unsigned char* slot = slot_of(ships, cursor[distance]);
    const unsigned char* ship = slot ? load<const unsigned char*>(slot) : nullptr;
    if (!ship) { bump(missing); return; }
    for (const std::size_t field : alive_ship_fields) ask(ship + field);
    bump(alive_ahead);
}
