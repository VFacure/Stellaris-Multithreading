#include "pulse_spread.hpp"
#include "engine_caller.hpp"
#include "build_guard.hpp"
#include "script_mark.hpp"
#include "parallel_guard.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>
#include <initializer_list>
#include "feature_activity.hpp"

namespace smt {
OnActionRunner original_on_action_runner = nullptr;
PulseDailyCallee original_pulse_daily_callee = nullptr;

namespace {
// Written once by configure_pulse_spread before any hook is enabled, then only read.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
PulseSpreadLayout bound{};
std::atomic<std::uint64_t> held{0}, fired{0};

template <class T> T load(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }
template <class T> void store(unsigned char* at, T v) noexcept { std::memcpy(at, &v, sizeof v); }

bool routine_holds(const unsigned char* base, const Routine& r) noexcept {
    return r.size && expected_code(base + r.rva, r.size, r.sha256);
}
bool site_holds(const unsigned char* base, const PulseSite& s, const Routine& r) noexcept {
    return s.site >= r.rva && s.site + sizeof s.original <= r.rva + r.size && s.resume == s.site + sizeof s.original &&
           std::memcmp(base + s.site, s.original, sizeof s.original) == 0;
}

std::uint32_t id_of(const unsigned char* country) noexcept { return load<std::uint32_t>(country + weekly.country_id_offset); }

// The engine's own test in front of both sites: bit `pulse_flag_shift` of the country type's event flags byte.
bool fires_pulses(const unsigned char* country) noexcept {
    const auto* type = load<const unsigned char*>(country + bound.country_type_offset);
    return type && ((load<std::uint8_t>(type + bound.country_type_flags_offset) >> bound.pulse_flag_shift) & 1u) != 0;
}

// The decision both rules share: an AI country, single player, a known day.
bool spread_applies(const void* country, std::int32_t day) noexcept {
    return image && country && day >= 0 && parallel_work_allowed() &&
           country_is_ai(static_cast<const unsigned char*>(country), weekly);
}
std::uint32_t pulse_day(std::uint32_t id, Pulse pulse) noexcept {
    return pulse == Pulse::monthly ? monthly_pulse_day(id) : yearly_pulse_day(id);
}
std::uint32_t today(std::int32_t day, Pulse pulse) noexcept {
    return static_cast<std::uint32_t>(day) % (pulse == Pulse::monthly ? pulse_month_days : pulse_year_days);
}

// The country a scope's root names, or null: the root's type must be the country type and the id must resolve.
const unsigned char* scope_country(const void* scope) noexcept {
    if (!scope) return nullptr;
    const auto* s = static_cast<const unsigned char*>(scope);
    if (load<std::uint64_t>(s + bound.scope_type_offset) != bound.scope_country_type) return nullptr;
    return country_by_id(image, weekly, load<std::uint32_t>(s + bound.scope_id_offset));
}

void fire(unsigned char* country, std::size_t slot) noexcept {
    const auto* db = load<const unsigned char*>(image + bound.on_action_db_global_rva);
    void* on_action = db ? load<void*>(db + slot) : nullptr;
    if (!on_action) return;
    using Random = std::uint32_t (*)(const void* file, std::uint32_t line);
    using Ctor = void* (*)(void* scope, std::uint32_t seed);
    using Dtor = void (*)(void* scope);
    alignas(16) unsigned char scope[0x200];
    // The scope is built on this frame. A build whose scope is larger fires nothing; pulse_spread_match refuses such a
    // build at start-up, so this never happens in a started game.
    if (bound.scope_size > sizeof scope) return;
    // The seed is drawn the way the engine's own pulse site draws it: the game's random routine, with that site's
    // reviewed source file and line.
    const std::uint32_t seed = reinterpret_cast<Random>(const_cast<unsigned char*>(image + bound.random.rva))(
        image + bound.random_file_rva, bound.random_line);
    reinterpret_cast<Ctor>(const_cast<unsigned char*>(image + bound.scope_ctor.rva))(scope, seed);
    // The root the inline sites write: {type country, id, 0, 0}.
    store<std::uint64_t>(scope + bound.scope_type_offset, bound.scope_country_type);
    store<std::uint32_t>(scope + bound.scope_id_offset, id_of(country));
    store<std::uint64_t>(scope + bound.scope_id_offset + 4, 0);
    store<std::uint64_t>(scope + bound.scope_id_offset + 12, 0);
    {
        ScriptMarkScope mark(on_action, ScriptKind::on_action);
        original_on_action_runner(load<void*>(country + bound.country_type_offset), on_action, scope, 0, nullptr);
    }
    reinterpret_cast<Dtor>(const_cast<unsigned char*>(image + bound.scope_dtor.rva))(scope);
    fired.fetch_add(1, std::memory_order_relaxed);
}
}

bool pulse_spread_match(const unsigned char* base, const PulseSpreadLayout& l, std::uint64_t features2) noexcept {
    if (!(features2 & bit(Feature2::pulse_spread))) return true;
    if (!l.scope_size || l.scope_size > 0x200 || !l.on_action_db_global_rva || !l.monthly_slot || !l.yearly_slot) return false;
    for (const Routine* r : {&l.monthly_update, &l.yearly_update, &l.daily_update, &l.runner, &l.scope_ctor, &l.scope_reset,
                             &l.scope_deleting_dtor, &l.scope_dtor, &l.random, &l.daily_callee})
        if (!routine_holds(base, *r)) return false;
    // Each site is a call of the hooked routine at its reviewed place.
    const auto calls = [&](const PulseSite& s, const Routine& callee) {
        std::int32_t rel; std::memcpy(&rel, s.original + 1, 4);
        return s.original[0] == 0xe8 && static_cast<std::int64_t>(s.site + 5) + rel == static_cast<std::int64_t>(callee.rva);
    };
    return site_holds(base, l.monthly, l.monthly_update) && site_holds(base, l.yearly, l.yearly_update) &&
           site_holds(base, l.daily, l.daily_update) && calls(l.monthly, l.runner) && calls(l.yearly, l.runner) &&
           calls(l.daily, l.daily_callee);
}

void configure_pulse_spread(const unsigned char* base, const WeeklyAiLayout& w, const PulseSpreadLayout& l) noexcept {
    weekly = w;
    bound = l;
    image = base;
}

bool pulse_held(const void* country, Pulse pulse, std::int32_t day) noexcept {
    if (!spread_applies(country, day)) return false;
    return pulse_day(id_of(static_cast<const unsigned char*>(country)), pulse) != today(day, pulse);
}

bool pulse_due(const void* country, Pulse pulse, std::int32_t day) noexcept {
    if (!spread_applies(country, day)) return false;
    const std::uint32_t now = today(day, pulse);
    // Day 0 of the month or year is the engine's own pulse day: its site runs the pulse for each country whose own day
    // is 0 (pulse_held lets those through), so the daily site never fires on day 0, or that pulse would run twice.
    return now != 0 && pulse_day(id_of(static_cast<const unsigned char*>(country)), pulse) == now;
}

std::uint32_t fire_due_pulses(unsigned char* country) noexcept {
    // Fire only for a live country (the registry answers its id with this object) whose type fires pulses at all, the
    // test the engine makes in front of both pulse sites.
    if (!image || !country || country_by_id(image, weekly, id_of(country)) != country || !fires_pulses(country)) return 0;
    const std::int32_t day = engine_day(image, weekly);
    std::uint32_t n = 0;
    if (pulse_due(country, Pulse::monthly, day)) { fire(country, bound.monthly_slot); ++n; }
    if (pulse_due(country, Pulse::yearly, day)) { fire(country, bound.yearly_slot); ++n; }
    return n;
}

bool on_action_runner_entry(void* unused, void* on_action, void* scope, std::uint32_t mode, void* extra) {
    const auto caller = reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0)));
    if (image) {
        const std::uintptr_t rva = caller - reinterpret_cast<std::uintptr_t>(image);
        // The runner serves every on_action of the game; only the calls from the monthly and the yearly pulse sites
        // (their reviewed return addresses) are moved to the country's own day.
        const bool monthly = rva == bound.monthly.resume, yearly = rva == bound.yearly.resume;
        if ((monthly || yearly) &&
            pulse_held(scope_country(scope), monthly ? Pulse::monthly : Pulse::yearly, engine_day(image, weekly))) {
            held.fetch_add(1, std::memory_order_relaxed);
            return false;  // what the runner returns for an empty on_action; both sites ignore it
        }
    }
    ScriptMarkScope mark(on_action, ScriptKind::on_action);
    return original_on_action_runner(unused, on_action, scope, mode, extra);
}

std::uintptr_t pulse_daily_callee_entry(void* object) {
    const auto caller = reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0)));
    const std::uintptr_t result = original_pulse_daily_callee(object);
    // The daily callee runs once a day for every country, from its reviewed site; its object is the country at
    // daily_argument_offset. The country's due pulses fire right after it, on the country's own day.
    if (image && object && caller - reinterpret_cast<std::uintptr_t>(image) == bound.daily.resume)
        fire_due_pulses(static_cast<unsigned char*>(object) - bound.daily_argument_offset);
    return result;
}

std::uint64_t pulses_held() noexcept { return held.load(std::memory_order_relaxed); }
std::uint64_t pulses_fired() noexcept { return fired.load(std::memory_order_relaxed); }
}

// The 30-day activity summary (feature_activity.hpp): pulses moved off the first of the month or year, and fired on the
// country's own day.
namespace smt {
namespace {
void read_pulse_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    out[0] = held.load(std::memory_order_relaxed);
    out[1] = fired.load(std::memory_order_relaxed);
}
ActivityCounter pulse_activity{"pulse_spread", Feature2::pulse_spread,
                               {{activity_work, "pulses held off the first"}, {activity_work, "pulses fired on the own day"}},
                               &read_pulse_activity};
}
}
