#include "strike_target_lists.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

// The relays read this (strike_target_lists_relay.S); configure_strike_target_lists sets it before a site is written.
extern "C" std::uint64_t smt_strike_target_lists_return_slot = 0;

namespace smt {
namespace {
using namespace strike_target_lists_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

// The engine routines the wrapper and the filler call, with the engine's own signatures. The pass is called with six
// arguments so the call reserves the outgoing area the pass writes (strike_target_lists.hpp).
using PassRoutine = std::uint64_t (*)(void*, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
using BuilderRoutine = void* (*)(const unsigned char*, EngineIdVector*);
using NewRoutine = void* (*)(std::size_t);
using DestructorRoutine = void (*)(EngineIdVector*);

unsigned char* image = nullptr;
StrikeTargetListsLayout bound{};
PassRoutine engine_pass = nullptr;
BuilderRoutine engine_builder[lists]{};
NewRoutine engine_new = nullptr;
DestructorRoutine engine_destructor = nullptr;
std::uintptr_t check_return = 0;
const void* vector_vtable = nullptr;

// One fleet's two lists, built by the engine's builders before the pass.
struct Built {
    const unsigned char* fleet;
    EngineIdVector list[lists];
};
// What a pass's searches read: the built lists and the index over their fleets (open addressing, -1 empty).
struct Published {
    const Built* built = nullptr;
    const std::int32_t* index = nullptr;
    std::uint64_t mask = 0;
    bool checked = false;

    const Built* find(const unsigned char* fleet) const noexcept {
        for (std::uint64_t i = slot_of(fleet, mask);; i = (i + 1) & mask) {
            const std::int32_t at = index[i];
            if (at < 0) return nullptr;
            if (built[at].fleet == fleet) return &built[at];
        }
    }
    static std::uint64_t slot_of(const unsigned char* fleet, std::uint64_t mask) noexcept {
        return ((reinterpret_cast<std::uintptr_t>(fleet) >> 4) * 0x9e3779b97f4a7c15ull >> 32) & mask;
    }
};

// The main thread's, from the wrapper's build to its destruction after the pass. Reserved before the walk, so the walk
// itself never allocates.
std::vector<Built> built;
std::vector<std::int32_t> index_slots;
Published current;
// Non-null exactly while a pass the wrapper built for runs (release before the pass, cleared after it).
std::atomic<const Published*> published{nullptr};
std::atomic<bool> off{false};
std::atomic<std::uint64_t> passes{0}, fleets_built{0};

// The filler's counts, per thread shard (a lost add between threads on one shard is accepted, as in feature_activity).
enum Count : std::size_t { served_count, equal_count, different_count, other_caller_count, not_built_count };
struct alignas(64) Shard { std::atomic<std::uint64_t> value[8]; };
Shard shards[activity_shards];
void bump(Count count) noexcept {
    std::atomic<std::uint64_t>& cell = shards[activity_shard()].value[count];
    cell.store(cell.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
std::uint64_t total(Count count) noexcept {
    std::uint64_t sum = 0;
    for (const Shard& shard : shards) sum += shard.value[count].load(std::memory_order_relaxed);
    return sum;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const StrikeTargetListsTotals t = strike_target_lists_totals();
    out[0] = t.served;
    out[1] = t.built;
    out[2] = t.checked_equal;
    out[3] = t.checked_different;
    out[4] = t.other_caller;
    out[5] = t.not_built;
    out[6] = t.off ? 1 : 0;
}
ActivityCounter strike_target_lists_activity{"strike_target_lists", Feature2::strike_target_lists,
                                             {{activity_work, "lists served"},
                                              {activity_other, "fleets built"},
                                              {activity_other, "lists checked equal"},
                                              {activity_declined, "lists checked different"},
                                              {activity_declined, "search from another caller"},
                                              {activity_declined, "fleet not built"},
                                              {activity_missing, "off after a difference"}},
                                             &read_activity};

// An object by its id, as the engine's lookups find it: the table's slot for the id's low 24 bits, the object there when
// it holds the id, else the default object the global names (which may be null).
const unsigned char* lookup(std::uintptr_t table_global, std::uintptr_t default_global, std::uint32_t id,
                            std::size_t id_at) noexcept {
    if (const unsigned char* table = load<const unsigned char*>(image + table_global)) {
        const std::uint32_t slot = id & slot_mask;
        if (slot < load<std::uint32_t>(table + table_capacity)) {
            const unsigned char* object = load<const unsigned char*>(load<const unsigned char*>(table + table_slots) +
                                                                     static_cast<std::size_t>(slot) * slot_size + slot_object);
            if (object && load<std::uint32_t>(object + id_at) == id) return object;
        }
    }
    return load<const unsigned char*>(image + default_global);
}

// The fleet whose lists a craft's search would build: the craft's owner's, when the owner is not busy (the target check
// returns before searching otherwise). Null when a lookup ends on a null default.
const unsigned char* fleet_of(std::uint32_t craft_id_value) noexcept {
    const unsigned char* craft = lookup(bound.craft_table_global_rva, bound.null_craft_global_rva, craft_id_value, craft_id);
    if (!craft) return nullptr;
    const unsigned char* owner = lookup(bound.ship_table_global_rva, bound.null_ship_global_rva,
                                        load<std::uint32_t>(craft + craft_owner), ship_id);
    if (!owner || load<std::int32_t>(owner + ship_busy) != ship_not_busy) return nullptr;
    return lookup(bound.fleet_table_global_rva, bound.default_fleet_global_rva, load<std::uint32_t>(owner + ship_fleet),
                  fleet_id);
}

// Destroys every built list with the engine's vector destructor (it frees a buffer through the engine's operator
// delete). An entry a builder never filled is all zero, which the destructor leaves alone.
void destroy_lists() noexcept {
    for (Built& b : built)
        for (EngineIdVector& v : b.list) engine_destructor(&v);
    built.clear();
}

// Builds both lists of every fleet the pass's crafts will search, with the engine's builders, and fills `current`.
// False (nothing built) when the pass has no crafts or the room for the walk cannot be had.
bool build_lists(void* argument) {
    const unsigned char* manager = load<const unsigned char*>(static_cast<const unsigned char*>(argument));
    if (!manager) return false;
    const std::int32_t count = load<std::int32_t>(manager + manager_count);
    const auto* ids = load<const std::uint32_t*>(manager + manager_ids);
    if (count <= 0 || !ids) return false;
    std::uint64_t slots = 16;
    while (slots < 2 * static_cast<std::uint64_t>(count)) slots <<= 1;
    try {
        if (built.capacity() < static_cast<std::size_t>(count)) built.reserve(static_cast<std::size_t>(count));
        if (index_slots.size() < slots) index_slots.resize(slots);
    } catch (...) {
        return false;   // no memory for the walk: the pass runs as the engine's
    }
    std::fill(index_slots.begin(), index_slots.begin() + static_cast<std::ptrdiff_t>(slots), -1);
    const std::uint64_t mask = slots - 1;
    for (std::int32_t i = 0; i < count; ++i) {
        const unsigned char* fleet = fleet_of(ids[i]);
        if (!fleet) continue;
        std::uint64_t at = Published::slot_of(fleet, mask);
        while (index_slots[at] >= 0 && built[static_cast<std::size_t>(index_slots[at])].fleet != fleet) at = (at + 1) & mask;
        if (index_slots[at] >= 0) continue;
        index_slots[at] = static_cast<std::int32_t>(built.size());
        built.push_back(Built{fleet, {}});   // within the reserved room: no allocation
        Built& b = built.back();
        for (std::size_t list = 0; list < lists; ++list) engine_builder[list](fleet, &b.list[list]);
        fleets_built.store(fleets_built.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    current.built = built.data();
    current.index = index_slots.data();
    current.mask = mask;
    return !built.empty();
}

bool same_list(const EngineIdVector& a, const EngineIdVector& b) noexcept {
    return a.size == b.size &&
           (a.size <= 0 || std::memcmp(a.data, b.data, static_cast<std::size_t>(a.size) * sizeof(std::int32_t)) == 0);
}
}

bool strike_target_lists_routines_match(const unsigned char* base, const StrikeTargetListsLayout& l) noexcept {
    for (const Routine* r : {&l.manager, &l.pass, &l.check, &l.search, &l.builder_a, &l.builder_b, &l.new_routine, &l.dtor})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    const auto inside = [](const Routine& r, std::uintptr_t at) {
        return at >= r.rva && at + direct_call_length <= r.rva + r.size;
    };
    return inside(l.manager, l.pass_call) && inside(l.search, l.search_call_a) && inside(l.search, l.search_call_b) &&
           l.check_return >= direct_call_length && inside(l.check, l.check_return - direct_call_length) &&
           is_direct_call(base + l.pass_call, base + l.pass.rva) &&
           is_direct_call(base + l.search_call_a, base + l.builder_a.rva) &&
           is_direct_call(base + l.search_call_b, base + l.builder_b.rva) &&
           is_direct_call(base + l.check_return - direct_call_length, base + l.search.rva) &&
           l.search_return_slot >= 8 && l.search_return_slot % 8 == 0 && l.search_return_slot < 0x1000 &&
           l.pass_outgoing_area <= pass_outgoing_area && l.vector_vtable && l.craft_table_global_rva &&
           l.null_craft_global_rva && l.ship_table_global_rva && l.null_ship_global_rva && l.fleet_table_global_rva &&
           l.default_fleet_global_rva;
}

void configure_strike_target_lists(unsigned char* base, const StrikeTargetListsLayout& l) noexcept {
    image = base;
    bound = l;
    engine_pass = reinterpret_cast<PassRoutine>(base + l.pass.rva);
    engine_builder[0] = reinterpret_cast<BuilderRoutine>(base + l.builder_a.rva);
    engine_builder[1] = reinterpret_cast<BuilderRoutine>(base + l.builder_b.rva);
    engine_new = reinterpret_cast<NewRoutine>(base + l.new_routine.rva);
    engine_destructor = reinterpret_cast<DestructorRoutine>(base + l.dtor.rva);
    check_return = reinterpret_cast<std::uintptr_t>(base + l.check_return);
    vector_vtable = base + l.vector_vtable;
    smt_strike_target_lists_return_slot = l.search_return_slot;
}

std::size_t prepare_strike_target_lists(unsigned char* base, const StrikeTargetListsLayout& l,
                                        CallRedirect (&out)[strike_target_lists_sites]) noexcept {
    const DirectCallTarget targets[strike_target_lists_sites] = {
        {base + l.pass_call, base + l.pass.rva, reinterpret_cast<const void*>(&smt_strike_target_lists_pass)},
        {base + l.search_call_a, base + l.builder_a.rva, reinterpret_cast<const void*>(&smt_strike_target_lists_fill_a_relay)},
        {base + l.search_call_b, base + l.builder_b.rva, reinterpret_cast<const void*>(&smt_strike_target_lists_fill_b_relay)}};
    return prepare_direct_call_redirects(targets, strike_target_lists_sites, out) ? strike_target_lists_sites : 0;
}

StrikeTargetListsTotals strike_target_lists_totals() noexcept {
    StrikeTargetListsTotals t;
    t.passes = passes.load();
    t.built = fleets_built.load();
    t.served = total(served_count);
    t.checked_equal = total(equal_count);
    t.checked_different = total(different_count);
    t.other_caller = total(other_caller_count);
    t.not_built = total(not_built_count);
    t.off = off.load();
    return t;
}

void reset_strike_target_lists_for_tests() noexcept {
    passes.store(0);
    fleets_built.store(0);
    off.store(false);
    for (Shard& shard : shards)
        for (auto& cell : shard.value) cell.store(0);
}
}

// The manager's call of the pass. Off, or with nothing to build, the pass runs as the engine's. Otherwise the lists are
// built, published for the pass and destroyed after it; a checked pass (the first ones, then one in check_period) has
// every search use the engine's builder and compare.
extern "C" std::uint64_t smt_strike_target_lists_pass(void* argument, std::uint64_t rdx, std::uint64_t r8, std::uint64_t r9) {
    using namespace smt;
    using namespace smt::strike_target_lists_shape;
    const std::uint64_t pass = passes.load(std::memory_order_relaxed) + 1;
    passes.store(pass, std::memory_order_relaxed);
    // Nothing is published or left from an earlier pass, unless an engine exception ended it.
    published.store(nullptr, std::memory_order_release);
    destroy_lists();
    if (off.load(std::memory_order_acquire) || !build_lists(argument)) {
        destroy_lists();
        return engine_pass(argument, rdx, r8, r9, 0, 0);
    }
    current.checked = pass <= checked_first || pass % check_period == 0;
    published.store(&current, std::memory_order_release);
    const std::uint64_t result = engine_pass(argument, rdx, r8, r9, 0, 0);
    published.store(nullptr, std::memory_order_release);
    destroy_lists();
    return result;
}

// The search's builder call. Served from the pass's lists when the target check made the search and its fleet was
// built; checked against the engine's builder in a checked pass; the engine's builder otherwise.
extern "C" void* smt_strike_target_lists_fill(const unsigned char* fleet, smt::strike_target_lists_shape::EngineIdVector* out,
                                              std::uintptr_t search_return, std::uint64_t list) {
    using namespace smt;
    using namespace smt::strike_target_lists_shape;
    // Off (a checked list differed, on any thread): from that moment every search, on every worker, builds its own.
    const Published* p = published.load(std::memory_order_acquire);
    if (!p || off.load(std::memory_order_acquire)) return engine_builder[list](fleet, out);
    if (search_return != check_return) {
        bump(other_caller_count);
        return engine_builder[list](fleet, out);
    }
    const Built* b = p->find(fleet);
    if (!b || b->list[list].size < 0) {
        bump(not_built_count);
        return engine_builder[list](fleet, out);
    }
    const EngineIdVector& source = b->list[list];
    if (p->checked) {
        void* result = engine_builder[list](fleet, out);
        if (same_list(*out, source)) {
            bump(equal_count);
        } else {
            bump(different_count);
            off.store(true, std::memory_order_release);
        }
        return result;
    }
    const std::int32_t size = source.size;
    std::int32_t* data = nullptr;
    if (size > 0) {
        data = static_cast<std::int32_t*>(engine_new(static_cast<std::size_t>(size) * sizeof(std::int32_t)));
        std::memcpy(data, source.data, static_cast<std::size_t>(size) * sizeof(std::int32_t));
    }
    out->vtable = vector_vtable;
    out->data = data;
    out->capacity = size;
    out->size = size;
    bump(served_count);
    return out;
}
