#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature2::pulse_spread (Melchior, M-60; backlog C7). Engine side only: no event, on_action or script file changes.
//
// The engine fires `on_monthly_pulse_country` for every country on the first day of each month (CCountry::
// MonthlyUpdateSerial) and `on_yearly_pulse_country` for every country on the first day of each year (the yearly
// update). Every event a mod hangs on those pulses is evaluated for every empire on that one day, which makes the first
// of the month the slowest day of the game.
//
// For an AI country the feature moves both pulses to the country's own day: the monthly pulse to day
// monthly_pulse_day(id) of each month, the yearly pulse to day yearly_pulse_day(id) of each year (its monthly day, in
// month id % 12). A country whose day is the first keeps the engine's own fire. A human country, and every country in a
// session that reads as multiplayer, keeps the engine's timing. Each AI country still gets exactly one monthly and one
// yearly pulse in each month and year, with the same events, scope and conditions; only the day moves.
//
// How:
// - The on_action runner is hooked. Called from the monthly or yearly country site (its return address), it returns at
//   once without firing when the scope's country is held today. Every other caller runs the engine's runner.
// - The routine CGameState::DailyUpdate calls for each country right after CCountry::DailyUpdate is hooked. Called from
//   that site, after the engine's routine it fires the pulses due today for that country: it draws the engine's random
//   number, builds the scope with the engine's own constructor (seeded the way the inline sites seed it), sets the
//   country root, runs the engine's runner on the pulse's on_action and destroys the scope with the engine's
//   destructor, behind the same country-type flag the engine tests.
//
// The rule is stateless: whether a pulse is held or due depends only on the country id, the engine's date and the AI
// test. Nothing is kept between days, so a save made mid-month and loaded again fires every pulse once. The one
// imprecision: a country that turns from AI to human (or back) between the first and its day may miss or repeat that
// month's pulse once.
//
// Seam with the country split: the daily fire runs on the main thread because the engine's country loop does. If that
// loop is ever moved off the main thread, its call no longer comes from the reviewed return address and the fire stops,
// which tests/pulse_spread_test.cpp shows; the pulses must then be fired from the split's serial step.
namespace smt {
constexpr std::uint32_t pulse_month_days = 30, pulse_year_days = 360;
constexpr std::uint32_t monthly_pulse_day(std::uint32_t country_id) noexcept { return (country_id & 0xffffffu) % pulse_month_days; }
constexpr std::uint32_t yearly_pulse_day(std::uint32_t country_id) noexcept {
    return ((country_id & 0xffffffu) % 12u) * pulse_month_days + monthly_pulse_day(country_id);
}
enum class Pulse : std::uint8_t { monthly, yearly };

// True when every routine holds its reviewed bytes and each call site its original call (feature requested), or the
// feature is not requested.
bool pulse_spread_match(const unsigned char* base, const PulseSpreadLayout& layout, std::uint64_t features2) noexcept;
// Binds both layouts (the date and the country registry come from the weekly AI layout). Call before the hooks are enabled.
void configure_pulse_spread(const unsigned char* base, const WeeklyAiLayout& weekly, const PulseSpreadLayout& layout) noexcept;

// The pure decisions. `day` is engine_day (days since the epoch; -1 when unknown).
// Held: the engine's own fire of this pulse for this country is skipped today.
bool pulse_held(const void* country, Pulse pulse, std::int32_t day) noexcept;
// Due: the feature fires this pulse for this country today, after the country's daily update.
bool pulse_due(const void* country, Pulse pulse, std::int32_t day) noexcept;

// The on_action runner: (unused, on_action, scope, mode, extra) -> engine bool. MinHook fills the trampoline.
using OnActionRunner = bool (*)(void* unused, void* on_action, void* scope, std::uint32_t mode, void* extra);
extern OnActionRunner original_on_action_runner;
bool on_action_runner_entry(void* unused, void* on_action, void* scope, std::uint32_t mode, void* extra);
// The daily callee (country + daily_argument_offset) -> its return value, passed through.
using PulseDailyCallee = std::uintptr_t (*)(void* object);
extern PulseDailyCallee original_pulse_daily_callee;
std::uintptr_t pulse_daily_callee_entry(void* object);
// Fires the pulses due today for this country (the daily hook's work; tests call it directly too). How many fired.
std::uint32_t fire_due_pulses(unsigned char* country) noexcept;

// Diagnostics since start-up: engine fires held back, and pulses the feature fired on a country's own day.
std::uint64_t pulses_held() noexcept;
std::uint64_t pulses_fired() noexcept;
}
