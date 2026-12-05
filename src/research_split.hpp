#pragma once
#include "build_adapter.hpp"
#include "country_safety_net.hpp"
#include <cstdint>

// Feature2::research_split (task A6): the research speed modifiers of the research day are computed for the AI empires
// in parallel, on the safety net (country_safety_net.hpp), before the country loop reaches them.
//
// The research daily update (`ResearchCadenceLayout::daily_update`, called once per country by CCountry::DailyUpdate)
// computes research only on its research day, once a month, for every country the same day
// (`ResearchCadenceLayout::month_days` and `research_day`, read from its instructions by
// tools/verify_research_cadence.py). That day it asks the modifier routine (`modifier`) for each of the three
// categories; that routine builds seven sorted modifier lists per call and is the expensive half of the research gain.
// It is a getter (tools/verify_research_cadence.py). On the research day, the first call of the daily update runs one
// guarded pass: for every AI empire, the modifier routine runs on a worker for all three categories, with every country
// object and the watched globals (CountryWriteWatchLayout) fenced. The values are handed back by the modifier hook
// (research_cadence.hpp) when the serial loop asks for them that same day. A run that reaches the fence is discarded
// and its empire's three values are computed on the main thread, in country order, right after the pass. On every
// other day the update asks nothing, and no pass runs.
//
// What changes for the player: an AI empire's research speed modifier is the one of the start of the research day,
// before the day's country loop ran, instead of the one at its own turn in that loop. The player's empire and every
// empire a human controls are never computed ahead: they keep the engine's exact path, and so does every tooltip.
//
// Why the modifier and not the whole research daily update: the update writes its own country (progress), and a fence
// is a page protection, the same for every thread, so a worker cannot be allowed its own country while being fenced
// from the others. It also finishes technologies, which posts messages into the message manager on the heap, outside
// any fence (research/Country Daily Split.md, *The safety net*).
namespace smt {
// The research daily update as CCountry::DailyUpdate calls it (status in rcx; no result used). MinHook fills it.
using ResearchDailyUpdate=std::uintptr_t(*)(void*,void*,void*,void*);
extern ResearchDailyUpdate original_research_daily;
std::uintptr_t research_daily_entry(void* status,void* b,void* c,void* d);

// Binds the feature. A layout without a research day (`month_days` 0) runs no pass. Call once, after configure_weekly_ai
// and configure_research_cadence, before the hooks are enabled.
void configure_research_split(const unsigned char* base,const WeeklyAiLayout& weekly,const ResearchCadenceLayout& research,
                              const CountryWriteWatchLayout& countries) noexcept;
// Feature2::piece_research hooks the same routine: when both are on, this hook serves both, and `piece` is its index in
// SplitEnablersLayout::pieces. Call before the hooks are enabled.
void share_research_daily_hook(std::size_t piece) noexcept;
// For the modifier hook: the value today's pass computed for this status and category, if there is one.
bool research_split_value(const void* status,std::uint32_t country_id,std::int32_t today,std::uint8_t category,
                          std::int64_t* out) noexcept;
// Diagnostics: values handed back, and the safety net's counts for this feature's passes.
std::uint64_t research_split_served() noexcept;
SafetyNetStats research_split_counts() noexcept;
}
