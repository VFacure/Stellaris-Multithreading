#include "fleet_ceiling.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include <windows.h>
#include <cstdio>
#include <cstring>

namespace smt {
QueueCommandExecute original_queue_command_execute = nullptr;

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

// The country the command names, through the engine's registry, or 0 when the id is not a live country.
std::uintptr_t country_of(std::uintptr_t command) noexcept {
    const FleetCeilingLayout& l = state.layout;
    const std::uint32_t id = load<std::uint32_t>(command + l.country_id_offset);
    const std::uintptr_t registry = load<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(state.base) + l.country_registry_rva);
    if (!registry) return 0;
    const std::uint32_t index = id & 0xffffff;
    if (index >= load<std::uint32_t>(registry + l.registry_count_offset)) return 0;
    const std::uintptr_t entries = load<std::uintptr_t>(registry + l.registry_entries_offset);
    if (!entries) return 0;
    const std::uintptr_t country = load<std::uintptr_t>(entries + index * l.registry_entry_stride + l.registry_entry_object);
    if (!country || load<std::uint32_t>(country + l.country_id_in_country) != id) return 0;
    return country;
}

// A ship buildable whose ship size uses naval capacity. Anything that cannot be read is treated as civilian: the
// ceiling never blocks what it cannot classify.
bool uses_naval_capacity(std::uintptr_t buildable) noexcept {
    const FleetCeilingLayout& l = state.layout;
    const std::uintptr_t implementation = buildable + l.embedded_offset;
    using Getter = std::uintptr_t (*)(std::uintptr_t);
    const std::uintptr_t design = reinterpret_cast<Getter>(vcall(implementation, l.design_slot))(implementation);
    if (!design) return false;
    const std::uintptr_t stages = load<std::uintptr_t>(design + l.stages_offset);
    const std::int32_t count = load<std::int32_t>(design + l.stage_count_offset);
    if (!stages || count <= 0) return false;
    const std::int32_t index = load<std::int32_t>(implementation + l.stage_index_offset);
    const std::uintptr_t stage = stages + static_cast<std::size_t>(index >= 0 && index < count ? index : 0) * l.stage_stride;
    const std::uintptr_t size = load<std::uintptr_t>(stage + l.stage_size_offset);
    return size && load<std::int64_t>(size + l.size_usage_offset) > 0;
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
    const Routine* routines[] = {&l.execute, &l.used_naval_proof, &l.max_capacity, &l.ship_queue_hook, &l.naval_stat};
    for (const Routine* r : routines)
        if (!r->size || !r->sha256 || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    if (!l.country_registry_rva || !l.used_naval_offset || !l.size_usage_offset || l.fixed_point_one <= 0 || !l.registry_entry_stride)
        return false;
    // Each military type token answers from its own type function, `mov eax, token; ret`, somewhere in the code: the
    // token is what the hooked command compares, so it must be the engine's.
    for (std::uint32_t token : l.tokens)
        if (!token) return false;
    return true;
}

FleetVerdict fleet_ceiling_verdict(void* command_pointer) noexcept {
    if (state.ceiling <= 0) return FleetVerdict::pass_off;
    const FleetCeilingLayout& l = state.layout;
    const auto command = reinterpret_cast<std::uintptr_t>(command_pointer);
    const std::uintptr_t buildable = load<std::uintptr_t>(command + l.buildable_offset);
    if (!buildable) return FleetVerdict::pass_not_military;
    using Type = std::uint32_t (*)(std::uintptr_t);
    const std::uint32_t type = reinterpret_cast<Type>(vcall(buildable, l.type_slot))(buildable);
    bool military = false;
    for (std::size_t i = 0; i + 1 < fleet_ceiling_token_count; ++i) military = military || type == l.tokens[i];
    if (!military) return FleetVerdict::pass_not_military;
    const std::uintptr_t country = country_of(command);
    if (!country) return FleetVerdict::pass_no_country;
    if (load<std::int64_t>(country + l.used_naval_offset) < state.ceiling) return FleetVerdict::pass_under;
    if (type == l.tokens[0] && !uses_naval_capacity(buildable)) return FleetVerdict::pass_civilian;
    return FleetVerdict::block;
}

void* queue_command_execute_entry(void* command, void* result) {
    const std::int64_t key = state.world.day_key ? state.world.day_key(state.world.context) : 0;
    if (state.ceiling <= 0 || key <= 0 || (state.world.allowed && !state.world.allowed(state.world.context)))
        return original_queue_command_execute(command, result);
    const FleetVerdict verdict = fleet_ceiling_verdict(command);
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
            const std::uint32_t id = load<std::uint32_t>(reinterpret_cast<std::uintptr_t>(command) + state.layout.country_id_offset);
            bool seen = false;
            for (std::size_t i = 0; i < state.logged_count; ++i) seen = seen || state.logged[i] == id;
            if (!seen && state.logged_count < logged_capacity) {
                state.logged[state.logged_count++] = id;
                ++state.totals.countries_logged;
                ++state.window_countries;
                const std::uintptr_t country = country_of(reinterpret_cast<std::uintptr_t>(command));
                const std::int64_t used = country ? load<std::int64_t>(country + state.layout.used_naval_offset) : 0;
                char line[200];
                std::snprintf(line, sizeof line, "fleet_ceiling day %d: country %u uses %lld naval capacity, at or above the "
                              "ceiling of %lld; it starts no new military ship until it is below (its ships stay)", day, id,
                              static_cast<long long>(used / state.layout.fixed_point_one),
                              static_cast<long long>(state.ceiling / state.layout.fixed_point_one));
                emit(line);
            }
        }
    }
    if (verdict != FleetVerdict::block) return original_queue_command_execute(command, result);
    // Refused: nothing is queued or paid. The result is the engine's "no item" id; the command keeps its buildable.
    std::uint32_t none = 0xffffffffu;
    std::memcpy(result, &none, sizeof none);
    return result;
}

FleetCeilingTotals fleet_ceiling_totals() noexcept {
    Locked guard;
    return state.totals;
}
}
