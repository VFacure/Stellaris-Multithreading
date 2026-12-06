#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature combat_skip_empty (bit 262144; adopted from stellaris-engine-fixes by Anodarai, MIT:
// skip_empty_combat_entries). Every tick the micro update empties a static map of fleet id -> SCombatParticipants and
// inserts an entry for every fleet, most of them empty (seven empty arrays and a zero 16-bit field). Both readers, the
// micro update's second fleet loop and the ship range body, build an empty SCombatParticipants when a fleet has no
// entry, so an empty entry and no entry give the same result. This feature skips inserting empty entries: fewer
// entries to insert, probe, copy and destroy every tick.
//
// The caller reads only the result's `inserted` flag and, when it is false, assigns its value to the entry found. A
// skipped insert therefore reports inserted = true. An id passed to the engine's insert since the map was last empty
// always goes to the engine again, so a repeated id (empty after non-empty, or the insert's own re-insert after it
// grows the table) behaves exactly as before.
namespace smt {
// The engine's insert-or-find result. `inserted` sits at CombatSkipEmptyLayout::inserted_offset (8).
struct CombatInsertResult { void* entry; bool inserted; };
using CombatInsert = CombatInsertResult* (*)(void* map, CombatInsertResult* out, std::uint32_t hash, const std::uint32_t* id,
                                             const unsigned char* value);
extern CombatInsert original_combat_insert;

// True when the insert and the micro update hold exactly their reviewed bytes and the layout is the one this code
// reads. Nothing is hooked unless this holds.
bool combat_skip_empty_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Arms the hook: the map's entry count at `count` and the entry layout. Call once, before the hook is enabled.
void configure_combat_skip_empty(const std::int32_t* count, const CombatSkipEmptyLayout& layout) noexcept;
// True when every array of the SCombatParticipants at `value` is empty and its 16-bit field is zero.
bool combat_participants_empty(const unsigned char* value, const CombatSkipEmptyLayout& layout) noexcept;
// The hook on the engine's insert.
CombatInsertResult* combat_insert_entry(void* map, CombatInsertResult* out, std::uint32_t hash, const std::uint32_t* id,
                                        const unsigned char* value);

// The lean path (feature combat_map_lean, combat_map_lean.hpp). The ids passed to the engine since the map was last
// empty are kept as a set of fleet indices (an index stands for every id that has it, so the set holds at least the
// map's keys), the counters are the main thread's plain stores, and the thread is read from its environment block.
// An empty participants set is skipped exactly when no id of its index was passed: never more often than before.
// Set once, before the hook is enabled.
void set_combat_insert_lean(bool on) noexcept;
// Lean path, the micro update's thread: false only when the map holds no entry for `id` (no id with its index went to
// the engine's insert since the map was last seen empty). True, so the engine is asked, whenever the record cannot
// say: the map not yet seen empty since the start, or an insert made on another thread.
bool combat_id_maybe_in_map(std::uint32_t id) noexcept;

// Inserts skipped and inserts passed to the engine since configure (diagnostics and tests).
std::uint64_t combat_inserts_skipped() noexcept;
std::uint64_t combat_inserts_passed() noexcept;
}
