#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature research_cadence (task A3's serial layer): an AI empire's research speed modifier settles on the
// empire's own weekday; the player's empire, and any empire a human controls or that is at war, computes it every time.
//
// No work on 4.6.0 and 4.6.1. Their research daily update (inside CCountry::DailyUpdate) asks for the research gain of
// each of the three research categories only on its research day, once a month, every country the same day
// (ResearchCadenceLayout::month_days and research_day; tools/verify_research_cadence.py reads the gate from the
// instructions). A value kept on one research day is a month old on the next, past the week this feature may hold it,
// so nothing is reused there (research/Research Monthly and Fleet Intel.md). The hook is still the channel through
// which research_split hands its values back.
//
// The gain is the country's research income times a speed modifier, and the modifier routine is the expensive half:
// it builds seven sorted modifier lists on the heap and walks the country's modifiers for each.
// The routine is a getter. It returns one 64-bit fixed-point value through `out`, keeps no state and never writes
// through its `status` argument (tools/verify_research_cadence.py checks this in the instructions).
//
// The hook keeps the last value per empire and category. On a day the weekly-AI predicate holds the empire
// (smt::ai_cadence_skip, the agreed seam with the weekly-AI line), it answers from that value instead of calling the
// routine. An AI empire's research speed would therefore follow a change to its modifiers within a week, not at once.
// The research income and the reserve arithmetic around the modifier still run every time.
//
// The engine is always asked first when: a breakdown is wanted (a tooltip), the category is out of range, the status
// is not the one embedded in its country, no value is kept yet, the kept value belongs to another empire or is a
// week old or older, the date went backwards (a loaded save), or the session is multiplayer.
namespace smt {
// modifier(status, out, category, breakdown): returns `out` after storing the modifier (fixed point, 100000 = 1.0).
using ResearchModifier=std::int64_t*(*)(void* status,std::int64_t* out,std::uint8_t category,void* breakdown);
extern ResearchModifier original_research_modifier;
std::int64_t* research_modifier_entry(void* status,std::int64_t* out,std::uint8_t category,void* breakdown);

// A value computed ahead for today (Feature2::research_split, research_split.hpp): true after storing it through `out`.
using ResearchValueLookup=bool(*)(const void* status,std::uint32_t country_id,std::int32_t today,std::uint8_t category,
                                  std::int64_t* out) noexcept;
// Binds the hook to the running image. `cadence` is this feature (AI empires held on their off days); `ahead`, when set,
// is asked before the engine for every request the hook would otherwise compute. The DLL hooks the routine when either
// is on. Call once, after configure_weekly_ai() and before the hook is enabled.
void configure_research_cadence(const unsigned char* base,const WeeklyAiLayout& weekly,const ResearchCadenceLayout& layout,
                                bool cadence=true,ResearchValueLookup ahead=nullptr) noexcept;
// How many modifier requests were answered from a kept value, and how many the engine computed (diagnostics).
std::uint64_t research_cadence_reused() noexcept;
std::uint64_t research_cadence_computed() noexcept;
}
