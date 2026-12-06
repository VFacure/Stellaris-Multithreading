#include "strike_craft_prefetch.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <atomic>
#include <cstring>
#include <xmmintrin.h>

// The relay jumps through this; configure_strike_craft_prefetch sets it before the site is written.
extern "C" const void* smt_strike_craft_prefetch_target = nullptr;

namespace smt {
namespace {
using namespace strike_craft_prefetch_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

unsigned char* image = nullptr;
StrikeCraftPrefetchLayout bound{};

// Every engine thread runs the loop: each counts in its own shard (feature_activity.hpp's activity_shard), one cache
// line each, without a locked instruction.
enum Count : std::size_t { count_calls, count_crafts, count_ships, count_missing, count_kinds };
struct alignas(64) Shard {
    std::atomic<std::uint64_t> value[count_kinds];
};
Shard shards[activity_shards];
inline void bump(Count c) noexcept {
    std::atomic<std::uint64_t>& cell = shards[activity_shard()].value[c];
    cell.store(cell.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
std::uint64_t sum(Count c) noexcept {
    std::uint64_t n = 0;
    for (const Shard& s : shards) n += s.value[c].load(std::memory_order_relaxed);
    return n;
}

StrikeCraftPrefetchObserver observer = nullptr;   // tests only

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

// An object table as the loop reads it: its slot array and capacity, from the table object a global names.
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
// The object an id names when its slot holds one whose id field is that id (the loop's own check), else null.
const unsigned char* object_of(const Table& t, std::uint32_t id, std::size_t id_at) noexcept {
    const unsigned char* slot = slot_of(t, id);
    const unsigned char* object = slot ? load<const unsigned char*>(slot) : nullptr;
    return object && load<std::uint32_t>(object + id_at) == id ? object : nullptr;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const StrikeCraftPrefetchTotals t = strike_craft_prefetch_totals();
    out[0] = t.crafts + t.ships;
    out[1] = t.crafts;
    out[2] = t.ships;
    out[3] = t.missing;
}
ActivityCounter strike_craft_prefetch_activity{"strike_craft_prefetch", Feature2::strike_craft_prefetch,
                                               {{activity_work, "crafts and ships read ahead"},
                                                {activity_other, "crafts"},
                                                {activity_other, "ships"},
                                                {activity_declined, "stages that found nothing"}},
                                               &read_activity};
}

bool strike_craft_prefetch_routines_match(const unsigned char* base, const StrikeCraftPrefetchLayout& l) noexcept {
    if (!l.loop.size || !expected_code(base + l.loop.rva, l.loop.size, l.loop.sha256)) return false;
    return l.item_call >= l.loop.rva && l.item_call + direct_call_length <= l.loop.rva + l.loop.size && l.item_target &&
           is_direct_call(base + l.item_call, base + l.item_target) && l.craft_table_global_rva && l.ship_table_global_rva;
}

void configure_strike_craft_prefetch(unsigned char* base, const StrikeCraftPrefetchLayout& layout) noexcept {
    image = base;
    bound = layout;
    smt_strike_craft_prefetch_target = base + layout.item_target;
}

std::size_t prepare_strike_craft_prefetch(unsigned char* base, const StrikeCraftPrefetchLayout& l,
                                          CallRedirect (&out)[strike_craft_prefetch_sites]) noexcept {
    const DirectCallTarget targets[strike_craft_prefetch_sites] = {
        {base + l.item_call, base + l.item_target, reinterpret_cast<const void*>(&smt_strike_craft_prefetch_relay)}};
    return prepare_direct_call_redirects(targets, strike_craft_prefetch_sites, out) ? strike_craft_prefetch_sites : 0;
}

StrikeCraftPrefetchTotals strike_craft_prefetch_totals() noexcept {
    StrikeCraftPrefetchTotals t;
    t.calls = sum(count_calls);
    t.crafts = sum(count_crafts);
    t.ships = sum(count_ships);
    t.missing = sum(count_missing);
    return t;
}

void reset_strike_craft_prefetch_for_tests() noexcept {
    for (Shard& s : shards)
        for (auto& v : s.value) v.store(0);
}

void set_strike_craft_prefetch_observer(StrikeCraftPrefetchObserver seen) noexcept { observer = seen; }
}

// The loop, at its call for the craft at `index` of its claim ending at `end`, with its list holder: each stage for its
// own place ahead, inside the claim. The loop keeps both as 32-bit values.
extern "C" void smt_strike_craft_prefetch_ahead(std::uint32_t index, std::uint32_t end, const unsigned char* holder) noexcept {
    using namespace smt;
    using namespace smt::strike_craft_prefetch_shape;
    bump(count_calls);
    if (!holder || index >= end) return;
    const unsigned char* list = load<const unsigned char*>(holder);
    const auto* ids = list ? load<const std::uint32_t*>(list + list_ids) : nullptr;
    if (!ids) return;
    const Table crafts = table_at(bound.craft_table_global_rva), ships = table_at(bound.ship_table_global_rva);
    const std::uint32_t left = end - index;

    // Ahead 4: the craft's slot.
    if (left > 4) {
        if (const unsigned char* slot = slot_of(crafts, ids[index + 4])) ask(slot); else bump(count_missing);
    }
    // Ahead 3: the craft (its slot asked a call ago, checked by its id): its id, ship id and target lines.
    if (left > 3) {
        if (const unsigned char* craft = object_of(crafts, ids[index + 3], craft_id)) {
            const std::size_t lines[] = {craft_id, craft_ship_id, craft_target};
            ask_lines(craft, lines);
            bump(count_crafts);
        } else {
            bump(count_missing);
        }
    }
    // Ahead 2: the ship's slot, from the craft's ship id.
    if (left > 2) {
        const unsigned char* craft = object_of(crafts, ids[index + 2], craft_id);
        const unsigned char* slot = craft ? slot_of(ships, load<std::uint32_t>(craft + craft_ship_id)) : nullptr;
        if (slot) ask(slot); else bump(count_missing);
    }
    // Ahead 1: the ship (from its slot, checked by its id): its id line.
    if (left > 1) {
        const unsigned char* craft = object_of(crafts, ids[index + 1], craft_id);
        const unsigned char* ship = craft ? object_of(ships, load<std::uint32_t>(craft + craft_ship_id), ship_id) : nullptr;
        if (ship) {
            ask(ship + ship_id);
            bump(count_ships);
        } else {
            bump(count_missing);
        }
    }
}
