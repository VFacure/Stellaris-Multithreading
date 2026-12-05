#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature fleet_intel_cache (bit 2^29). Adopted from stellaris-engine-fixes by Anodarai (MIT,
// `fast_intel_lookup`); re-implemented here.
//
// Fleet automation's shortest-path search asks, for each fleet in each system it expands, the searching country's
// intel on the fleet's owner there. The engine's lookup scans the country's relations for the owner, then (without
// shared intel) the country's per-system intel list: two linear scans per call.
//
// A search only reads the game, so within one search call on one thread the answers are computed once:
// - per (country, owner): the relation's shared-intel verdict (the same virtual check and flag bit the engine reads);
// - per country: whether it has intel of its own (the same field and routine);
// - per country: each system's value, from one pass over its list (the first entry of a system wins, as in the
//   engine's scan; the value is the largest sub-entry value, at least 0).
// Shared intel is still answered by the engine's own hash lookup, every time. The caches are dropped when the
// outermost search returns. Outside a search the engine's lookup runs unchanged.
//
// No work on 4.6.0 and 4.6.1 (research/Research Monthly and Fleet Intel.md). Their searches test a system first against
// the searching country's own per-system bitmap (4.6.1 `0x8207e0`); the slow path behind it passes a minimum intel
// level of 0, and the routine that would call the lookup (4.6.1 `0x971410`) calls it only for a level above 0. The other
// path reaches it only for a positive minimum intel level of the search, and in a 62-year, 800-star observer run it
// never did: 0 lookups answered in 749 windows of up to 4,088 searches. Game-wide, the lookup is at most 1 sample in
// 50,000 of the owner's profiles, so no caller of it is worth a cache.
namespace smt {
using IntelLookup = std::uint64_t (*)(unsigned char* country, std::int32_t system, std::uint32_t owner);
using IntelHashFind = std::uint64_t (*)(unsigned char* table, std::int32_t system);
using IntelCountryCheck = bool (*)(unsigned char* country);
using IntelSearch = std::uint64_t (*)(void*, void*, void*, void*, void*, void*);

// The engine globals and routines the lookup uses, bound to an image (or, in tests, to stand-ins).
struct FleetIntelWorld {
    unsigned char* self_relation;              // the relation object used for the country itself
    unsigned char* const* default_relation;    // -> the relation object used when there is none
    unsigned char* const* country_db;          // -> TPdxRef<CCountry>'s database
    unsigned char* const* null_country;        // -> the null country
    IntelHashFind hash_find;
    IntelCountryCheck own_intel_expired;
};
FleetIntelWorld fleet_intel_world(unsigned char* base, const FleetIntelLayout& layout) noexcept;

bool fleet_intel_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the layout and world. Call once, before the hooks are enabled.
void configure_fleet_intel_cache(const FleetIntelLayout& layout, const FleetIntelWorld& world) noexcept;

// The lookup hook, and the scope hooks of the searches (one per reviewed search, by index).
std::uint64_t intel_lookup_entry(unsigned char* country, std::int32_t system, std::uint32_t owner);
extern IntelLookup original_intel_lookup;
constexpr std::size_t max_intel_searches=2;
extern IntelSearch original_intel_searches[max_intel_searches];
extern const IntelSearch intel_search_entries[max_intel_searches];

// Diagnostics and tests: lookups answered from the caches, and searches seen.
std::uint64_t fleet_intel_cached_answers() noexcept;
std::uint64_t fleet_intel_searches() noexcept;
}
