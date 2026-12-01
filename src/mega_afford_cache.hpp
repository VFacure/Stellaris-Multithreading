#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature mega_afford_cache (bit 2^27, the third agent; adopted from stellaris-engine-fixes by Anodarai, MIT:
// mega_afford_cache). When an AI empire looks for a place to build a megastructure,
// CAIInteriorMinister::FindBestPositionForMegaStructure scores every system its construction ship can reach, and each
// score ends in CMegaStructureType::CanAfford(type, country): the type's cost for the country, checked against the
// country's resources. The system plays no part in that answer, and nothing in the scoring changes the country (the
// AI runs with the game state read-only and only posts commands). So within one FindBestPosition call, on its thread,
// the answer for a (type, country) is computed once and reused.
//
// A call that asks for the reason text (`why` not null) always runs the engine's function. Outside a search, every
// call runs the engine's function. The cache lives on the searching thread's stack frame of hooks: it is emptied when
// the outermost search returns, so no answer outlives the search that produced it.
namespace smt {
using MegaCanAfford = bool (*)(const void* type, const void* country, void* why);
using MegaFindBest = void* (*)(void*, void*, void*, void*, void*, void*, void*);
extern MegaCanAfford original_mega_can_afford;
extern MegaFindBest original_mega_find_best;

// True when CanAfford and FindBestPosition hold exactly their reviewed bytes. Nothing is hooked unless this holds.
bool mega_afford_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Resets the counters. Call once, before the hooks are enabled.
void configure_mega_afford_cache() noexcept;

// The hooks.
bool mega_can_afford_entry(const void* type, const void* country, void* why);
void* mega_find_best_entry(void* a, void* b, void* c, void* d, void* e, void* f, void* g);

// Calls answered from the cache and calls passed to the engine inside a search (diagnostics and tests).
std::uint64_t mega_afford_cached() noexcept;
std::uint64_t mega_afford_computed() noexcept;
}
