#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature modifier_scan (exact). Every object that carries modifiers (ships, fleets, planets, pops, countries) keeps
// them in a container: an array of 32-bit modifier ids, its count, and an array of 16-byte entries whose first quad
// word is the value. The engine's two value lookups walk the id array one id per step until it matches, and on the
// owner's 61-mod game the lists are long: the lookups cost about 225 million cycles a game day
// (research/Plan 1.4.md, item 2). The hooks answer the same question, "the first slot among the first `count` ids
// holding the id", four ids per step with SSE2, reading nothing at or past `count`, and then do exactly what the
// engine's routines do with that slot:
//
// - general (container, out, id): the slot's value, or 0 when the id is absent. When the modifier type's entry has
//   its capped flag, a negative value reads as 0 and a value above the cap as the cap.
// - paired (owner, out, container, id): the same for the id, plus the same for the id the engine's map routine gives
//   (owner, id), scanned again. The map routine is called exactly once, after the first scan, as the engine does.
//
// tools/modifier_scan.py proves the routines equal the reviewed listings, so every offset below is the instructions'.
namespace smt {
bool modifier_scan_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Gives the hooks the image and the reviewed layout. Call once, before the hooks are enabled.
void configure_modifier_scan(const unsigned char* base, const ModifierScanLayout& layout) noexcept;

using GeneralLookup = std::int64_t* (*)(const void* container, std::int64_t* out, std::int32_t id);
using PairedLookup = std::int64_t* (*)(void* owner, std::int64_t* out, const void* container, std::int32_t id);
extern GeneralLookup original_general_lookup;
extern PairedLookup original_paired_lookup;
std::int64_t* general_lookup_entry(const void* container, std::int64_t* out, std::int32_t id);
std::int64_t* paired_lookup_entry(void* owner, std::int64_t* out, const void* container, std::int32_t id);

// The first index among ids[0..count) holding `id`, or -1. Reads nothing at or past `count`.
std::int32_t first_modifier_slot(const std::int32_t* ids, std::int32_t count, std::int32_t id) noexcept;
}
