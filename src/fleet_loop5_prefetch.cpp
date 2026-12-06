#include "fleet_loop5_prefetch.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <atomic>
#include <cstring>
#include <xmmintrin.h>

// The relay jumps through this; configure_fleet_loop5_prefetch sets it before the site is written.
extern "C" const void* smt_fleet_loop5_prefetch_target = nullptr;

namespace smt {
namespace {
using namespace fleet_loop5_prefetch_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

unsigned char* image = nullptr;
FleetLoop5PrefetchLayout bound{};

// Only the main thread runs the loop, so a counter is a plain load and store; the activity line reads it elsewhere.
std::atomic<std::uint64_t> calls{0}, fleets{0}, missing{0};
void bump(std::atomic<std::uint64_t>& counter) noexcept {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
FleetLoop5PrefetchObserver observer = nullptr;   // tests only
inline void ask(const unsigned char* address) noexcept {
    if (observer) observer(address);
    _mm_prefetch(reinterpret_cast<const char*>(address), _MM_HINT_T0);
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const FleetLoop5PrefetchTotals t = fleet_loop5_prefetch_totals();
    out[0] = t.fleets;
    out[1] = t.calls;
    out[2] = t.missing;
}
ActivityCounter fleet_loop5_prefetch_activity{"fleet_loop5_prefetch", Feature2::fleet_loop5_prefetch,
                                              {{activity_work, "fleets read ahead"},
                                               {activity_other, "lookups through the relay"},
                                               {activity_declined, "stages that found nothing"}},
                                              &read_activity};
}

bool fleet_loop5_prefetch_routines_match(const unsigned char* base, const FleetLoop5PrefetchLayout& l) noexcept {
    if (!l.micro.size || !expected_code(base + l.micro.rva, l.micro.size, l.micro.sha256)) return false;
    return l.lookup_call >= l.micro.rva && l.lookup_call + direct_call_length <= l.micro.rva + l.micro.size &&
           l.lookup_target && is_direct_call(base + l.lookup_call, base + l.lookup_target) && l.fleet_list_global_rva &&
           l.fleet_table_global_rva;
}

void configure_fleet_loop5_prefetch(unsigned char* base, const FleetLoop5PrefetchLayout& layout, const void* through) noexcept {
    image = base;
    bound = layout;
    smt_fleet_loop5_prefetch_target = through ? through : base + layout.lookup_target;
}

const void* fleet_loop5_prefetch_relay_address() noexcept {
    return reinterpret_cast<const void*>(&smt_fleet_loop5_prefetch_relay);
}

std::size_t prepare_fleet_loop5_prefetch(unsigned char* base, const FleetLoop5PrefetchLayout& l,
                                         CallRedirect (&out)[fleet_loop5_prefetch_sites]) noexcept {
    const DirectCallTarget targets[fleet_loop5_prefetch_sites] = {
        {base + l.lookup_call, base + l.lookup_target, fleet_loop5_prefetch_relay_address()}};
    return prepare_direct_call_redirects(targets, fleet_loop5_prefetch_sites, out) ? fleet_loop5_prefetch_sites : 0;
}

FleetLoop5PrefetchTotals fleet_loop5_prefetch_totals() noexcept {
    FleetLoop5PrefetchTotals t;
    t.calls = calls.load(); t.fleets = fleets.load(); t.missing = missing.load();
    return t;
}

void reset_fleet_loop5_prefetch_for_tests() noexcept {
    for (auto* counter : {&calls, &fleets, &missing}) counter->store(0);
}

void set_fleet_loop5_prefetch_observer(FleetLoop5PrefetchObserver seen) noexcept { observer = seen; }
}

// The loop, at its lookup for the fleet at `index` of `count`: the slot two ahead, the fleet one ahead.
extern "C" void smt_fleet_loop5_prefetch_ahead(std::uint64_t index, std::uint64_t count) noexcept {
    using namespace smt;
    using namespace smt::fleet_loop5_prefetch_shape;
    bump(calls);
    if (index >= count) return;
    const auto* ids = load<const std::uint32_t*>(image + bound.fleet_list_global_rva);
    const unsigned char* table = load<const unsigned char*>(image + bound.fleet_table_global_rva);
    if (!ids || !table) return;
    const unsigned char* slots = load<const unsigned char*>(table + table_slots);
    const std::uint32_t capacity = load<std::uint32_t>(table + table_capacity);
    const auto slot_of = [&](std::uint32_t id) -> const unsigned char* {
        const std::uint32_t i = id & slot_mask;
        return slots && i < capacity ? slots + static_cast<std::size_t>(i) * slot_size + slot_object : nullptr;
    };
    const std::uint64_t left = count - index;
    // Ahead 2: the fleet's slot.
    if (left > 2) {
        if (const unsigned char* slot = slot_of(ids[index + 2])) ask(slot); else bump(missing);
    }
    // Ahead 1: the fleet (its slot asked a call ago), checked by its id, and its id line.
    if (left > 1) {
        const std::uint32_t id = ids[index + 1];
        const unsigned char* slot = slot_of(id);
        const unsigned char* fleet = slot ? load<const unsigned char*>(slot) : nullptr;
        if (fleet && load<std::uint32_t>(fleet + fleet_id) == id) {
            ask(fleet + fleet_id);
            bump(fleets);
        } else {
            bump(missing);
        }
    }
}
