#include "fleet_prefetch.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <atomic>
#include <cstring>
#include <xmmintrin.h>

// The relays jump through these; configure_fleet_prefetch sets them before a site is written.
extern "C" const void* smt_fleet_prefetch_apply_target = nullptr;
extern "C" const void* smt_fleet_prefetch_step_target = nullptr;

namespace smt {
namespace {
using namespace fleet_prefetch_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

unsigned char* image = nullptr;
FleetPrefetchLayout bound{};

// Only the main thread runs the two loops, so a counter is a plain load and store; the activity line reads it from
// another thread.
std::atomic<std::uint64_t> apply_calls{0}, apply_ahead{0}, step_calls{0}, step_ahead{0}, step_missing{0};
void bump(std::atomic<std::uint64_t>& counter) noexcept {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

FleetPrefetchObserver observer = nullptr;   // tests only

// A prefetch into every cache level: no memory changes and no fault, whatever the address.
inline void ask(const unsigned char* address) noexcept {
    if (observer) observer(address);
    _mm_prefetch(reinterpret_cast<const char*>(address), _MM_HINT_T0);
}

void ask_record(const unsigned char* record) noexcept {
    for (const std::size_t field : record_fields) ask(record + field);
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const FleetPrefetchTotals t = fleet_prefetch_totals();
    out[0] = t.apply_ahead + t.step_ahead;
    out[1] = t.apply_calls;
    out[2] = t.step_calls;
    out[3] = t.step_missing;
}
ActivityCounter fleet_prefetch_activity{"fleet_prefetch", Feature2::fleet_prefetch,
                                        {{activity_work, "fleets read ahead"},
                                         {activity_other, "movement applies relayed"},
                                         {activity_other, "micro steps relayed"},
                                         {activity_declined, "later fleet not in the table"}},
                                        &read_activity};
}

bool fleet_prefetch_routines_match(const unsigned char* base, const FleetPrefetchLayout& l) noexcept {
    for (const Routine* r : {&l.micro, &l.step, &l.movement, &l.apply})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return l.step_call >= l.micro.rva && l.step_call + direct_call_length <= l.micro.rva + l.micro.size &&
           l.apply_call >= l.movement.rva && l.apply_call + direct_call_length <= l.movement.rva + l.movement.size &&
           is_direct_call(base + l.step_call, base + l.step.rva) && is_direct_call(base + l.apply_call, base + l.apply.rva) &&
           l.fleet_list_global_rva && l.fleet_table_global_rva;
}

void configure_fleet_prefetch(unsigned char* base, const FleetPrefetchLayout& layout) noexcept {
    image = base;
    bound = layout;
    smt_fleet_prefetch_apply_target = base + layout.apply.rva;
    smt_fleet_prefetch_step_target = base + layout.step.rva;
}

std::size_t prepare_fleet_prefetch(unsigned char* base, const FleetPrefetchLayout& l,
                                   CallRedirect (&out)[fleet_prefetch_sites]) noexcept {
    const DirectCallTarget targets[fleet_prefetch_sites] = {
        {base + l.apply_call, base + l.apply.rva, reinterpret_cast<const void*>(&smt_fleet_prefetch_apply_relay)},
        {base + l.step_call, base + l.step.rva, reinterpret_cast<const void*>(&smt_fleet_prefetch_step_relay)}};
    return prepare_direct_call_redirects(targets, fleet_prefetch_sites, out) ? fleet_prefetch_sites : 0;
}

FleetPrefetchTotals fleet_prefetch_totals() noexcept {
    FleetPrefetchTotals t;
    t.apply_calls = apply_calls.load(); t.apply_ahead = apply_ahead.load();
    t.step_calls = step_calls.load(); t.step_ahead = step_ahead.load(); t.step_missing = step_missing.load();
    return t;
}

void reset_fleet_prefetch_for_tests() noexcept {
    for (auto* counter : {&apply_calls, &apply_ahead, &step_calls, &step_ahead, &step_missing}) counter->store(0);
}

void set_fleet_prefetch_observer(FleetPrefetchObserver seen) noexcept { observer = seen; }
}

// The movement apply loop, at its call for the record at `index` of `count`. The record twice the distance ahead is asked
// for; the fleet of the record the distance ahead (whose line was asked for earlier) is read and its lines asked for.
extern "C" void smt_fleet_prefetch_apply_ahead(std::uint64_t index, std::uint64_t count, const unsigned char* frame) noexcept {
    using namespace smt;
    using namespace smt::fleet_prefetch_shape;
    bump(apply_calls);
    const auto* records = load<const unsigned char* const*>(frame + frame_records);
    if (index == 0)
        for (std::uint64_t k = 1; k < 2 * distance && k < count; ++k) ask_record(records[k]);
    if (index + 2 * distance < count) ask_record(records[index + 2 * distance]);
    if (index + distance < count) {
        const unsigned char* fleet = load<const unsigned char*>(records[index + distance] + record_fleet);
        for (const std::size_t field : apply_fleet_fields) ask(fleet + field);
        bump(apply_ahead);
    }
}

// The micro update's third loop, at its micro step call for the fleet at `index` of `count`: the fleet the distance
// ahead, looked up the way the loop does (its id from the loop's list, its slot in the fleet table), has its lines
// asked for. The slot's id is not compared: a wrong guess only asks for lines nobody reads.
extern "C" void smt_fleet_prefetch_step_ahead(std::uint64_t index, std::uint64_t count) noexcept {
    using namespace smt;
    using namespace smt::fleet_prefetch_shape;
    bump(step_calls);
    if (index + distance >= count) return;
    const auto* ids = load<const std::uint32_t*>(image + bound.fleet_list_global_rva);
    const unsigned char* table = load<const unsigned char*>(image + bound.fleet_table_global_rva);
    if (!ids || !table) { bump(step_missing); return; }
    const std::uint32_t slot = ids[index + distance] & slot_mask;
    if (slot >= load<std::uint32_t>(table + table_capacity)) { bump(step_missing); return; }
    const unsigned char* fleet = load<const unsigned char*>(load<const unsigned char*>(table + table_slots) +
                                                            static_cast<std::size_t>(slot) * slot_size + slot_object);
    if (!fleet) { bump(step_missing); return; }
    for (const std::size_t field : step_fleet_fields) ask(fleet + field);
    bump(step_ahead);
}
