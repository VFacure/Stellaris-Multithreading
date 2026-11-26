#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature2::ai_threat_day_cache (Melchior, M-60; backlog C8: cheaper approximate AI maths).
//
// The engine's system threat sum (out, system, country, mode) walks every fleet in a system and adds the hostile
// military power estimate of each for that country. The AI asks it from nine call sites (system hostility, which 22 AI
// routines use, and the military, colonisation and construction planners), often for the same system and empire many
// times in one day.
//
// The hook keeps each answer for one game day, per thread, keyed by (system id, country id, mode). It answers from that
// table only when the country is an AI, the session is single player, and the call comes from one of the reviewed AI
// call sites (its return address). The script trigger `hostile_military_power`, every other caller and every human
// country get the engine's routine. Within a day a cached answer can be older than the fleets' last move: inexact AI
// maths, which the owner accepts (BACKLOG.md). Nothing is kept across days, and no state is written to a save.
namespace smt {
// True when the routine and every call site hold their reviewed bytes (feature requested), or the feature is not
// requested.
bool threat_cache_match(const unsigned char* base, const ThreatCacheLayout& layout, std::uint64_t features2) noexcept;
// Binds both layouts (the date and the AI test come from the weekly AI layout). Call before the hook is enabled.
void configure_threat_cache(const unsigned char* base, const WeeklyAiLayout& weekly, const ThreatCacheLayout& layout) noexcept;

using ThreatSum = std::int64_t* (*)(std::int64_t* out, void* system, void* country, std::int32_t mode);
extern ThreatSum original_threat_sum;
std::int64_t* threat_sum_entry(std::int64_t* out, void* system, void* country, std::int32_t mode);
// The hook's decision and work, with the caller's return address given (tests).
std::int64_t* threat_sum(std::int64_t* out, void* system, void* country, std::int32_t mode, std::uintptr_t caller);

// The table entry a key uses (tests force collisions with it).
std::size_t threat_cache_slot(std::uint32_t system_id, std::uint32_t country_id, std::int32_t mode) noexcept;
// Diagnostics since start-up: answers from the table, and answers the engine computed for the table.
std::uint64_t threat_cache_hits() noexcept;
std::uint64_t threat_cache_misses() noexcept;
}
