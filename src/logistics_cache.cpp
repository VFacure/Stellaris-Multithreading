#include "logistics_cache.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <cstring>

extern "C" {
void* smt_logistics_original_driver = nullptr;
// Starts at 1, so an empty cache entry (generation 0) never matches. Incremented only by the driver's entry.
volatile std::uint64_t smt_logistics_generation = 1;
}

// The driver's entry: one locked increment, then the engine's driver with nothing else touched (rsp, the argument
// registers and the stack arguments are as the caller left them).
extern "C" __attribute__((naked)) void smt_logistics_driver_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "lock inc qword ptr [rip + smt_logistics_generation]\n"
        "jmp qword ptr [rip + smt_logistics_original_driver]\n"
        ".att_syntax prefix\n");
}

namespace smt {
LogisticsClassRoutine original_logistics_class = nullptr;

namespace {
// Written by configure_logistics_cache before the hooks are enabled; read-only afterwards. The class hook runs on the
// engine's parallel workers and only reads engine state.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
LogisticsCacheLayout bound{};
std::uintptr_t site = 0;

template <class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }
// An engine routine at `rva` in the running image.
template <class F> F routine(std::uintptr_t rva) noexcept { return reinterpret_cast<F>(reinterpret_cast<std::uintptr_t>(image) + rva); }

using Test = unsigned char (*)(const void* manager);
using ModifierValue = const std::int64_t* (*)(const void* container, std::int64_t* out, std::uint32_t id);
using Location = const unsigned char* (*)(const void* self);

// One kept answer. 256 slots per thread, direct-mapped on the pair; a collision replaces the older answer.
struct Entry { std::uint64_t generation; const unsigned char* system_owner; const unsigned char* fleet_owner; std::uint64_t value; };
constexpr std::size_t slots = 256;
thread_local Entry cache[slots];
thread_local LogisticsCounts counts{};

// The engine's inlined registry lookup: index = low 24 bits of the id; the entry's object must carry the full id;
// otherwise (no registry, out of range, empty, recycled) the engine's null object.
const unsigned char* lookup(std::uintptr_t registry_rva, std::size_t id_offset, std::uintptr_t null_rva, std::uint32_t id) noexcept {
    const auto* registry = load<const unsigned char*>(image + registry_rva);
    if (registry && (id & 0xffffffu) < load<std::uint32_t>(registry + weekly.registry_count_offset)) {
        const auto* entries = load<const unsigned char*>(registry + weekly.registry_entries_offset);
        const auto* object = load<const unsigned char*>(entries + (id & 0xffffffu) * weekly.registry_entry_stride +
                                                        weekly.registry_entry_object_offset);
        if (object && load<std::uint32_t>(object + id_offset) == id) return object;
    }
    return load<const unsigned char*>(image + null_rva);
}

bool docked(const unsigned char* fleet) noexcept {
    if (!routine<Test>(bound.docked_test_rva)(fleet + bound.movement_offset)) return false;
    if (load<std::uint8_t>(fleet + bound.dock_state) != bound.dock_state_value) return false;
    alignas(16) std::int64_t value[2] = {0, 0};
    const std::int64_t* got = routine<ModifierValue>(bound.modifier_value_rva)(
        fleet + bound.modifier_container, value, bound.modifier_id);
    return *got != 0;
}

std::size_t slot_of(const unsigned char* a, const unsigned char* b) noexcept {
    const auto x = reinterpret_cast<std::uintptr_t>(a) * 0x9e3779b97f4a7c15ull ^ reinterpret_cast<std::uintptr_t>(b) * 0xc2b2ae3d27d4eb4full;
    return static_cast<std::size_t>(x >> 56) % slots;
}

// The activity summary (feature_activity.hpp): the same four counts as the per-thread ones above, for every thread.
ActivityCounter logistics_activity{"logistics_class_cache", logistics_class_cache,
                                   {{activity_work, "answered from the pass's cache"},
                                    {activity_work, "docked fleets answered from the global"},
                                    {activity_other, "computed and kept"},
                                    {activity_declined, "left to the engine (another caller)"}}};

__attribute__((noinline)) std::uint64_t* classify(unsigned char* fleet, std::uint64_t* out, std::uintptr_t from) {
    if (from != site) {
        ++counts.passed;
        logistics_activity.add(3);
        return original_logistics_class(fleet, out);
    }
    if (docked(fleet)) {
        ++counts.docked;
        logistics_activity.add(1);
        *out = load<std::uint64_t>(image + bound.docked_global_rva);
        return out;
    }
    // The same two lookups the engine makes: the system the fleet's location names, that system's owner, the fleet's owner.
    const unsigned char* self = fleet + bound.location_offset;
    const auto* vtable = load<const unsigned char*>(self);
    const unsigned char* location = load<Location>(vtable + bound.location_slot)(self);
    const unsigned char* system = lookup(bound.system_registry_rva, bound.system_id, bound.null_system_rva,
                                         load<std::uint32_t>(location + bound.location_system_id));
    const unsigned char* system_owner = lookup(weekly.country_registry_global_rva, weekly.country_id_offset, bound.null_country_rva,
                                               load<std::uint32_t>(system + bound.system_owner_id));
    const unsigned char* fleet_owner = lookup(weekly.country_registry_global_rva, weekly.country_id_offset, bound.null_country_rva,
                                              load<std::uint32_t>(fleet + bound.fleet_owner_id));
    const std::uint64_t generation = __atomic_load_n(&smt_logistics_generation, __ATOMIC_ACQUIRE);
    Entry& entry = cache[slot_of(system_owner, fleet_owner)];
    if (entry.generation == generation && entry.system_owner == system_owner && entry.fleet_owner == fleet_owner) {
        ++counts.hits;
        logistics_activity.add(0);
        *out = entry.value;
        return out;
    }
    ++counts.misses;
    logistics_activity.add(2);
    std::uint64_t* result = original_logistics_class(fleet, out);
    entry = Entry{generation, system_owner, fleet_owner, *result};
    return result;
}
}

bool logistics_cache_routines_match(const unsigned char* base, const LogisticsCacheLayout& layout) noexcept {
    const Routine* routines[] = {&layout.class_routine, &layout.kernel, &layout.driver};
    for (const Routine* r : routines)
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    // The site must follow a 5-byte call to the class routine inside the kernel.
    const std::uintptr_t ret = layout.site;
    if (ret < layout.kernel.rva + 5 || ret > layout.kernel.rva + layout.kernel.size) return false;
    const unsigned char* call = base + ret - 5;
    std::int32_t rel;
    std::memcpy(&rel, call + 1, 4);
    return call[0] == 0xe8 && ret + static_cast<std::int64_t>(rel) == layout.class_routine.rva;
}

void configure_logistics_cache(const unsigned char* base, const WeeklyAiLayout& weekly_layout, const LogisticsCacheLayout& layout) noexcept {
    image = base;
    weekly = weekly_layout;
    bound = layout;
    site = reinterpret_cast<std::uintptr_t>(base) + layout.site;
}

std::uint64_t* logistics_class_entry(void* fleet, std::uint64_t* out) {
    return classify(static_cast<unsigned char*>(fleet), out, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

LogisticsCounts logistics_thread_counts() noexcept {
    const LogisticsCounts now = counts;
    counts = {};
    return now;
}

std::uint64_t logistics_generation() noexcept { return __atomic_load_n(&smt_logistics_generation, __ATOMIC_ACQUIRE); }

std::size_t logistics_slot(const void* system_owner, const void* fleet_owner) noexcept {
    return slot_of(static_cast<const unsigned char*>(system_owner), static_cast<const unsigned char*>(fleet_owner));
}
}
