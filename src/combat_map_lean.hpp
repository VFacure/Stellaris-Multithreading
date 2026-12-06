#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>

// Feature combat_map_lean (second mask word, bit 40): the micro update's map of fleet id -> combat participants, asked
// and handed on without a probe or a copy where the engine's own answer is known (research/Offload Framework.md, row 6
// of *What is left in 1.4.6*).
//
// Ten times a game day the micro update empties a hash map (slots of 0xc0 bytes), inserts the participants of each fleet
// in its third loop (combat_skip_empty leaves the empty ones out, so only fleets in combat have an entry), and in its fifth
// loop, for every fleet: looks the fleet up; copies the participants it found (seven arrays, each allocated and filled)
// or builds an empty set; hands the set to the fleet's missile update; frees the copy. On the canon save (bench run M)
// the lookup's probe is about 1.3 ms of the main thread a day (a cache miss on the slot, for fleets that have no entry),
// and the copies and frees about 0.9 ms. Two of the fifth loop's calls are redirected (call_redirect.hpp):
//   - the lookup: a fleet whose index the insert was never given since the map was last emptied has no entry, so the
//     answer is the engine's own "absent" (the end slot), with no probe. Otherwise the engine's lookup probes; when it
//     finds the fleet, the answer is still "absent", and the entry's participants are kept for the next call;
//   - the missile update's call: when the lookup kept participants, they go in rdx in place of the empty set the loop
//     built (combat_map_lean_relay.S). The loop builds and frees only an empty set.
// Why it is exact:
//   - The set of indices is a superset of the map's keys. Every key enters the map through the insert, which
//     combat_skip_empty hooks; its lean path records every id it hands to the engine (an index stands for every id that
//     has it) and forgets them when it sees the map empty. An insert on any other thread, or a map not yet seen empty
//     since the start, makes every lookup ask the engine (tools/combat_map_lean.py proves the insert's callers and every
//     instruction that names the map).
//   - The missile update reads the same participants either way. After the fifth loop visits a fleet nothing reads the
//     map until the next sub-tick empties it (the per-ship pass, the map's other reader, runs before the loop; the loop
//     visits each fleet of the micro update's own list once), so whatever the update does with the set stays unseen,
//     as it does with a copy that is freed.
//   - Engine-checked lookups (the first 64, then one in 64) take the engine's own path: its probe, its copy. The short
//     answer is compared with the probe; a difference ends the feature for the session, with a log line.
namespace smt {
namespace combat_map_lean_shape {
// The map object (tools/combat_map_lean.py pins each field on both builds).
constexpr std::size_t map_slots = 0x8, map_mask = 0x14, map_longest_probe = 0x18;
constexpr std::size_t slot_size = 0xc0, slot_value = 0x10;
constexpr std::uint32_t id_index_mask = 0xffffff;
// Engine-checked lookups: the first `checked_first`, then one in `checked_every`.
constexpr std::uint64_t checked_first = 64, checked_every = 64;
}

// True when the micro update and the lookup hold their reviewed bytes and each call site its reviewed call.
bool combat_map_lean_routines_match(const unsigned char* base, const CombatMapLeanLayout& layout) noexcept;
// Arms the lookup and the relay; call once, before the sites are written. combat_skip_empty's lean path must be on
// (set_combat_insert_lean), since its record of the inserts is what the lookup answers from.
void configure_combat_map_lean(unsigned char* base, const CombatMapLeanLayout& layout) noexcept;
constexpr std::size_t combat_map_lean_sites = 2;
// Prepares the two call redirects into `out`; written with the other redirects. 0 on failure.
// `through`, when not null, is what the lookup call is redirected to instead of this feature's lookup: the fifth
// loop's read-ahead relay (fleet_loop5_prefetch.hpp), which then jumps to this feature's lookup. One write either way.
std::size_t prepare_combat_map_lean(unsigned char* base, const CombatMapLeanLayout& layout,
                                    CallRedirect (&out)[combat_map_lean_sites], const void* through = nullptr) noexcept;

// Since start-up (the activity line and the tests). Written by the main thread only.
struct CombatMapLeanTotals {
    std::uint64_t lookups = 0;      // lookups through the redirect
    std::uint64_t absent = 0;       // answered "absent" with no probe
    std::uint64_t handed = 0;       // found by the probe and handed to the missile update without a copy
    std::uint64_t checked = 0;      // engine-checked lookups (the engine's own path)
    std::uint64_t engine = 0;       // asked the engine after the feature ended
    std::uint64_t mismatches = 0;   // a short answer the probe contradicted (ends the feature)
};
CombatMapLeanTotals combat_map_lean_totals() noexcept;
// True while the lookup answers from the record (false after a mismatch).
bool combat_map_lean_active() noexcept;
// For tests: the counters and the session's state start over (the feature armed again).
void reset_combat_map_lean_for_tests() noexcept;
// Where the line goes when the feature ends: the start passes stellaris_mt.log's writer; null writes nothing.
void set_combat_map_lean_sink(void (*sink)(const char* line)) noexcept;
}

extern "C" {
// The lookup's redirect target (an ordinary function: the lookup takes the map, the iterator to write and the key, and
// returns the iterator).
void** smt_combat_map_lookup(void* map, void** out, const std::uint32_t* key);
// The missile update's relay (combat_map_lean_relay.S) and what it reads.
void smt_combat_map_missile_relay();
extern const void* smt_combat_map_missile_target;
// The participants the lookup kept for the next missile update call, or null (the relay clears it when it takes it).
extern void* smt_combat_map_pending;
}
