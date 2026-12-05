#include "ship_daily.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>

namespace smt {
ShipRoutine original_ship_experience = nullptr;
ShipRoutine original_ship_regen = nullptr;

namespace {
// Written by configure_ship_daily before either hook is enabled; read-only afterwards. The hooks run on the
// engine's parallel workers and only read engine state.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
ShipDailyLayout bound{};
bool exp_on = false, regen_on = false;
std::uintptr_t regen_return = 0;
std::atomic<std::uint64_t> exp_skipped{0}, exp_passed{0}, regen_skipped{0}, regen_passed{0};

template <class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

// The engine keeps hull, armor and shield values and ratios as fixed point times 100000.
constexpr std::int64_t fixed_one = 100000;

bool skip_regen(const unsigned char* ship) noexcept {
    const unsigned char* fleet = ship_fleet(ship);
    if (!fleet || fleet_in_combat(fleet) || !ship_at_full_strength(ship)) return false;
    if (load<std::int64_t>(ship + bound.hull_rate) < 0 || load<std::int64_t>(ship + bound.armor_rate) < 0 ||
        load<std::int64_t>(ship + bound.shield_rate) < 0) return false;
    return ai_cadence_skip(country_by_id(image, weekly, load<std::uint32_t>(fleet + bound.fleet_owner_id)));
}

__attribute__((noinline)) std::uintptr_t regen(void* ship, std::uintptr_t from) {
    if (regen_on && from == regen_return && skip_regen(static_cast<const unsigned char*>(ship))) {
        regen_skipped.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    regen_passed.fetch_add(1, std::memory_order_relaxed);
    return original_ship_regen(ship);
}
}

const unsigned char* ship_fleet(const unsigned char* ship) noexcept {
    // The engine's inlined lookup (0xdb3709 on 4.6.0): index = low 24 bits of the ship's fleet id; the entry's
    // object must carry the full id; otherwise the engine's null fleet.
    const auto* registry = load<const unsigned char*>(image + bound.fleet_registry_rva);
    const std::uint32_t id = load<std::uint32_t>(ship + bound.ship_fleet_id);
    if (registry && (id & 0xffffffu) < load<std::uint32_t>(registry + weekly.registry_count_offset)) {
        const auto* entries = load<const unsigned char*>(registry + weekly.registry_entries_offset);
        const auto* fleet = load<const unsigned char*>(entries + (id & 0xffffffu) * weekly.registry_entry_stride +
                                                       weekly.registry_entry_object_offset);
        if (fleet && load<std::uint32_t>(fleet + bound.fleet_id) == id) return fleet;
    }
    return load<const unsigned char*>(image + bound.null_fleet_rva);
}

bool fleet_in_combat(const unsigned char* fleet) noexcept {
    const auto* combat = load<const unsigned char*>(fleet + bound.fleet_combat);
    return combat && load<std::int32_t>(combat + bound.combat_count) != 0 && load<std::int32_t>(fleet + bound.fleet_combat_flag) != 0;
}

bool ship_at_full_strength(const unsigned char* ship) noexcept {
    // Repair caps hull at its maximum, and armor and shields at their maximum times a ratio. A ratio above one would
    // let repair go past the stored maximum, so such a ship never counts as full.
    return load<std::int64_t>(ship + bound.hull) >= load<std::int64_t>(ship + bound.hull_max) &&
           load<std::int64_t>(ship + bound.armor) >= load<std::int64_t>(ship + bound.armor_max) &&
           load<std::int64_t>(ship + bound.armor_ratio) <= fixed_one &&
           load<std::int64_t>(ship + bound.shield) >= load<std::int64_t>(ship + bound.shield_max) &&
           load<std::int64_t>(ship + bound.shield_ratio) <= fixed_one;
}

bool ship_daily_routines_match(const unsigned char* base, const ShipDailyLayout& layout) noexcept {
    const Routine* routines[] = {&layout.update, &layout.experience, &layout.regen, &layout.owner};
    for (const Routine* r : routines)
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    // The regen return address must follow a 5-byte call to the regen routine inside the update.
    const std::uintptr_t ret = layout.regen_return;
    if (ret < layout.update.rva + 5 || ret > layout.update.rva + layout.update.size) return false;
    const unsigned char* call = base + ret - 5;
    std::int32_t rel;
    std::memcpy(&rel, call + 1, 4);
    return call[0] == 0xe8 && ret + static_cast<std::int64_t>(rel) == layout.regen.rva;
}

void configure_ship_daily(const unsigned char* base, const WeeklyAiLayout& weekly_layout, const ShipDailyLayout& layout,
                          std::uint64_t features) noexcept {
    image = base;
    weekly = weekly_layout;
    bound = layout;
    exp_on = (features & ship_exp_idle) != 0;
    regen_on = (features & ai_ship_regen_weekly) != 0;
    regen_return = reinterpret_cast<std::uintptr_t>(base) + layout.regen_return;
    exp_skipped = 0; exp_passed = 0; regen_skipped = 0; regen_passed = 0;
}

std::uintptr_t ship_experience_entry(void* ship) {
    const auto* s = static_cast<const unsigned char*>(ship);
    if (exp_on) {
        const unsigned char* fleet = ship_fleet(s);
        // A zero gain: the engine adds SHIP_EXP_GAIN_COMBAT times its multipliers only in combat, else nothing.
        if (fleet && (!fleet_in_combat(fleet) || load<std::int64_t>(image + bound.exp_gain_rva) == 0)) {
            exp_skipped.fetch_add(1, std::memory_order_relaxed);
            return 0;
        }
    }
    exp_passed.fetch_add(1, std::memory_order_relaxed);
    return original_ship_experience(ship);
}

std::uintptr_t ship_regen_entry(void* ship) {
    return regen(ship, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

std::uint64_t ship_exp_skipped() noexcept { return exp_skipped.load(std::memory_order_relaxed); }
std::uint64_t ship_exp_passed() noexcept { return exp_passed.load(std::memory_order_relaxed); }
std::uint64_t ship_regen_skipped() noexcept { return regen_skipped.load(std::memory_order_relaxed); }
std::uint64_t ship_regen_passed() noexcept { return regen_passed.load(std::memory_order_relaxed); }
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_exp_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::ship_exp_skipped();
    t[1] = smt::ship_exp_passed();
}
void read_regen_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::ship_regen_skipped();
    t[1] = smt::ship_regen_passed();
}
smt::ActivityCounter exp_activity{"ship_exp_idle", smt::ship_exp_idle,
                                  {{smt::activity_work, "ship-days without an experience gain, returned at once"},
                                   {smt::activity_declined, "run by the engine (in combat, with a gain)"}},
                                  &read_exp_activity};
smt::ActivityCounter regen_activity{"ai_ship_regen_weekly", smt::ai_ship_regen_weekly,
                                    {{smt::activity_work, "regen recomputations held to the weekday"},
                                     {smt::activity_declined, "run by the engine (damaged, combat, the weekday, a human's)"}},
                                    &read_regen_activity};
}
