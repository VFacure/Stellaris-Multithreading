#include "fleet_ceiling.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include <windows.h>
#include <cstdio>
#include <cstring>
#include "feature_activity.hpp"

namespace smt {
QueueAdd original_queue_add = nullptr;

namespace {
constexpr std::size_t logged_capacity = 32;
constexpr std::int32_t window_days = 30;

struct State {
    unsigned char* base = nullptr;
    FleetCeilingLayout layout{};
    std::int64_t ceiling = 0;          // fixed point; 0: off
    FleetCeilingWorld world{};
    FleetCeilingTotals totals{};
    std::uint32_t logged[logged_capacity]{};
    std::size_t logged_count = 0;
    std::uint64_t epoch = 0;
    std::int32_t window_start = -1;
    std::uint64_t window_blocked = 0, window_countries = 0;
} state;
SRWLOCK lock = SRWLOCK_INIT;

struct Locked {
    Locked() { AcquireSRWLockExclusive(&lock); }
    ~Locked() { ReleaseSRWLockExclusive(&lock); }
};

void emit(const char* line) noexcept {
    if (state.world.sink) state.world.sink(line); else append_dll_log(line);
}

template<class T> T load(std::uintptr_t at) noexcept { T v; std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v); return v; }

std::uintptr_t vcall(std::uintptr_t object, std::size_t slot) noexcept {
    const std::uintptr_t table = load<std::uintptr_t>(object);
    return load<std::uintptr_t>(table + slot);
}

// The naval capacity a ship buildable's ship size uses (fixed point; 0 for a civilian ship). Anything that cannot be
// read counts as 0: the ceiling never blocks what it cannot classify.
std::int64_t naval_usage(std::uintptr_t buildable) noexcept {
    const FleetCeilingLayout& l = state.layout;
    const std::uintptr_t implementation = buildable + l.embedded_offset;
    using Getter = std::uintptr_t (*)(std::uintptr_t);
    const std::uintptr_t design = reinterpret_cast<Getter>(vcall(implementation, l.design_slot))(implementation);
    if (!design) return 0;
    const std::uintptr_t stages = load<std::uintptr_t>(design + l.stages_offset);
    const std::int32_t count = load<std::int32_t>(design + l.stage_count_offset);
    if (!stages || count <= 0) return 0;
    const std::int32_t index = load<std::int32_t>(implementation + l.stage_index_offset);
    const std::uintptr_t stage = stages + static_cast<std::size_t>(index >= 0 && index < count ? index : 0) * l.stage_stride;
    const std::uintptr_t size = load<std::uintptr_t>(stage + l.stage_size_offset);
    if (!size) return 0;
    const std::int64_t usage = load<std::int64_t>(size + l.size_usage_offset);
    return usage > 0 ? usage : 0;
}

std::uint32_t type_of(std::uintptr_t buildable) noexcept {
    using Type = std::uint32_t (*)(std::uintptr_t);
    return reinterpret_cast<Type>(vcall(buildable, state.layout.type_slot))(buildable);
}

bool is_military(std::uint32_t type) noexcept {
    for (std::size_t i = 0; i + 1 < fleet_ceiling_token_count; ++i)
        if (type == state.layout.tokens[i]) return true;
    return false;
}

// The naval capacity of the country's military ship orders still in a construction queue: ships it has started but not
// finished. The engine's used capacity counts finished ships only, so without this a country just below the ceiling
// could queue twenty ships at once and finish far above it. A queued new ship counts its ship size's usage; a queued
// reinforcement or federation ship counts one fixed-point unit, enough to stop a country already at the ceiling.
std::int64_t queued_military(std::uint32_t country_id) noexcept {
    const FleetCeilingLayout& l = state.layout;
    if (!l.item_registry_rva) return 0;
    const std::uintptr_t registry = load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(state.base) + l.item_registry_rva);
    if (!registry) return 0;
    const std::uint32_t count = load<std::uint32_t>(registry + l.registry_count_offset);
    const std::uintptr_t entries = load<std::uintptr_t>(registry + l.registry_entries_offset);
    if (!entries) return 0;
    std::int64_t total = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uintptr_t item = load<std::uintptr_t>(entries + i * l.registry_entry_stride + l.registry_entry_object);
        if (!item || load<std::uint32_t>(item + l.item_country_offset) != country_id) continue;
        const std::uintptr_t buildable = load<std::uintptr_t>(item + l.item_buildable_offset);
        if (!buildable) continue;
        const std::uint32_t type = type_of(buildable);
        if (!is_military(type)) continue;
        total += type == l.tokens[0] ? naval_usage(buildable) : 1;
    }
    return total;
}

void roll(std::uint64_t epoch, std::int32_t day) noexcept {
    if (epoch != state.epoch) {
        state.epoch = epoch;
        state.logged_count = 0;
        state.window_start = day;
        state.window_blocked = state.window_countries = 0;
        return;
    }
    if (state.window_start < 0 || day < state.window_start) state.window_start = day;
    if (day - state.window_start >= window_days) {
        if (state.window_blocked) {
            char line[200];
            std::snprintf(line, sizeof line, "fleet_ceiling days %d-%d: %llu military ship orders stopped at %lld naval capacity "
                          "(%llu countries first stopped in this window)", state.window_start, day - 1,
                          static_cast<unsigned long long>(state.window_blocked),
                          static_cast<long long>(state.ceiling / state.layout.fixed_point_one),
                          static_cast<unsigned long long>(state.window_countries));
            emit(line);
        }
        state.window_start = day;
        state.window_blocked = state.window_countries = 0;
    }
}
}

void configure_fleet_ceiling(unsigned char* base, const FleetCeilingLayout& layout, std::uint32_t naval_capacity,
                             const FleetCeilingWorld& world) noexcept {
    Locked guard;
    state = State{};
    state.base = base;
    state.layout = layout;
    state.ceiling = static_cast<std::int64_t>(naval_capacity) * layout.fixed_point_one;
    state.world = world;
}

bool fleet_ceiling_routines_match(const unsigned char* base, const FleetCeilingLayout& l) noexcept {
    const Routine* routines[] = {&l.execute, &l.used_naval_proof, &l.max_capacity, &l.ship_queue_hook, &l.naval_stat,
                                 &l.queue_add_routine, &l.item_payment};
    for (const Routine* r : routines)
        if (!r->size || !r->sha256 || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    if (!l.country_registry_rva || !l.used_naval_offset || !l.size_usage_offset || l.fixed_point_one <= 0 || !l.registry_entry_stride ||
        !l.item_registry_rva || !l.item_buildable_offset || !l.item_country_offset || !l.null_buildable_rva)
        return false;
    // Each military type token is the engine's, read from the token registration by tools/fleet_ceiling.py.
    for (std::uint32_t token : l.tokens)
        if (!token) return false;
    return true;
}

// The country is a live one: the registry holds it under its own id (the engine passes a fallback object otherwise).
static bool live_country(std::uintptr_t country) noexcept {
    const FleetCeilingLayout& l = state.layout;
    if (!country) return false;
    const std::uint32_t id = load<std::uint32_t>(country + l.country_id_in_country);
    const std::uintptr_t registry = load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(state.base) + l.country_registry_rva);
    if (!registry) return false;
    const std::uint32_t index = id & 0xffffff;
    if (index >= load<std::uint32_t>(registry + l.registry_count_offset)) return false;
    const std::uintptr_t entries = load<std::uintptr_t>(registry + l.registry_entries_offset);
    return entries && load<std::uintptr_t>(entries + index * l.registry_entry_stride + l.registry_entry_object) == country;
}

FleetVerdict fleet_ceiling_verdict(std::uintptr_t country, std::uintptr_t buildable) noexcept {
    if (state.ceiling <= 0) return FleetVerdict::pass_off;
    const FleetCeilingLayout& l = state.layout;
    if (!buildable || buildable == load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(state.base) + l.null_buildable_rva))
        return FleetVerdict::pass_not_military;
    const std::uint32_t type = type_of(buildable);
    if (!is_military(type)) return FleetVerdict::pass_not_military;
    if (type == l.tokens[0] && naval_usage(buildable) == 0) return FleetVerdict::pass_civilian;
    if (!live_country(country)) return FleetVerdict::pass_no_country;
    const std::int64_t used = load<std::int64_t>(country + l.used_naval_offset);
    if (used >= state.ceiling) return FleetVerdict::block;
    // Finished ships plus the military ships already queued: the capacity the country will use once its queue is done.
    const std::uint32_t id = load<std::uint32_t>(country + l.country_id_in_country);
    if (used + queued_military(id) >= state.ceiling) return FleetVerdict::block;
    return FleetVerdict::pass_under;
}

void* queue_add_entry(void* queue, void* result, void* country_pointer, void** slot) {
    const std::int64_t key = state.world.day_key ? state.world.day_key(state.world.context) : 0;
    if (state.ceiling <= 0 || key <= 0 || !slot || (state.world.allowed && !state.world.allowed(state.world.context)))
        return original_queue_add(queue, result, country_pointer, slot);
    const auto country = reinterpret_cast<std::uintptr_t>(country_pointer);
    const auto buildable = reinterpret_cast<std::uintptr_t>(*slot);
    const FleetVerdict verdict = fleet_ceiling_verdict(country, buildable);
    {
        Locked guard;
        ++state.totals.commands;
        if (verdict == FleetVerdict::pass_civilian) ++state.totals.civilian;
        if (verdict == FleetVerdict::pass_under || verdict == FleetVerdict::pass_civilian || verdict == FleetVerdict::block)
            ++state.totals.military;
        if (verdict == FleetVerdict::block) {
            const std::uint64_t epoch = static_cast<std::uint64_t>(key) >> 32;
            const std::int32_t day = static_cast<std::int32_t>(key & 0xffffffff) - 1;
            roll(epoch, day);
            ++state.totals.blocked;
            ++state.window_blocked;
            const std::uint32_t id = load<std::uint32_t>(country + state.layout.country_id_in_country);
            bool seen = false;
            for (std::size_t i = 0; i < state.logged_count; ++i) seen = seen || state.logged[i] == id;
            if (!seen && state.logged_count < logged_capacity) {
                state.logged[state.logged_count++] = id;
                ++state.totals.countries_logged;
                ++state.window_countries;
                const std::int64_t used = load<std::int64_t>(country + state.layout.used_naval_offset);
                const std::int64_t queued = queued_military(id);
                char line[240];
                std::snprintf(line, sizeof line, "fleet_ceiling day %d: country %u uses %lld naval capacity with %lld more "
                              "queued, at or above the ceiling of %lld; it starts no new military ship until it is below "
                              "(its ships stay)", day, id, static_cast<long long>(used / state.layout.fixed_point_one),
                              static_cast<long long>(queued / state.layout.fixed_point_one),
                              static_cast<long long>(state.ceiling / state.layout.fixed_point_one));
                emit(line);
            }
        }
    }
    if (verdict != FleetVerdict::block) return original_queue_add(queue, result, country_pointer, slot);
    // Refused: nothing is queued or paid. The queue add always takes the buildable out of the slot; the refusal does the
    // same and deletes it the engine's way (slot 0, flag 1). The result is the engine's "no item" id.
    *slot = nullptr;
    using Delete = void (*)(std::uintptr_t, std::uint32_t);
    reinterpret_cast<Delete>(vcall(buildable, 0))(buildable, 1);
    std::uint32_t none = 0xffffffffu;
    std::memcpy(result, &none, sizeof none);
    return result;
}

FleetCeilingTotals fleet_ceiling_totals() noexcept {
    Locked guard;
    return state.totals;
}
}

// The 30-day activity summary (feature_activity.hpp): the ceiling's own totals. It checks every ship order; a block is
// the rare case it exists for.
namespace smt {
namespace {
void read_ceiling_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const FleetCeilingTotals t = fleet_ceiling_totals();
    out[0] = t.military;
    out[1] = t.blocked;
    out[2] = t.civilian;
}
ActivityCounter ceiling_activity{"fleet_ceiling", Feature2::fleet_ceiling,
                                 {{activity_work, "military ship orders checked"}, {activity_work, "blocked at the ceiling"},
                                  {activity_other, "civilian orders"}},
                                 &read_ceiling_activity};
}
}
