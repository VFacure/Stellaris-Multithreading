#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature aura_apply_skip (second mask word, bit 53): an offload of shape 1 (offload.hpp) in the micro update.
//
// Every micro update the aura dispatcher computes each fleet's auras in an engine parallel pass, into a table with
// one slot per fleet, and then runs a serial loop over its fleets that calls the per-fleet apply with the fleet's slot.
// The apply hashes the slot's three lists, stores each list's count and hash on the fleet, and only when a count, a
// hash or the slot's last value differs from what the fleet holds does it walk the fleet's ships. For a fleet whose
// slot matches, the apply stores the values the fleet already holds and returns (tools/aura_apply_skip.py proves it on
// the instructions, with the hash and its inner routine). Its cost is the fleet's cache lines and the three hashes.
//
// The feature makes that comparison on the worker pool, right before the loop, for every fleet in the loop's list,
// with the engine's own hash, and the loop skips the apply for a fleet whose slot matches:
//   prepare  (the loop's set-up)             one offloaded pass: each fleet's counts, hashes and last value compared
//   serve    (the slot's index, before the apply call)
//                                            a fleet whose entry says "matches" skips the call
//
// What keeps an entry valid from the comparison to the call:
//   - the workers run while the main thread waits in the prepare run, after the engine's own parallel pass has
//     joined, and they only read (the hash writes only its own stack);
//   - inside the loop, the apply writes only the fleet it is called for and adds ships to a list; nothing in the loop
//     writes another fleet's aura fields or the slot table. Engine-checked passes watch that rule in the running game:
//     on them nothing is skipped, and at each call the main thread compares again and must find what the workers
//     found. A difference turns the feature off for the session, with a log line.
// The framework's own check compares the workers' entries with a serial run of the same comparison on its checked
// passes.
namespace smt {
namespace aura_shape {
constexpr std::size_t fleet_id = 0x30, slot_size = 0x98;
constexpr std::uint32_t slot_mask = 0xffffff;
// The fleet's stored values, and where the slot holds the values they are compared with.
constexpr std::size_t fleet_count[3] = {0x131c, 0x1324, 0x132c}, fleet_hash[3] = {0x1318, 0x1320, 0x1328};
constexpr std::size_t slot_data[3] = {0x08, 0x38, 0x68}, slot_count[3] = {0x14, 0x44, 0x74};
constexpr std::size_t fleet_value = 0x1330, slot_value = 0x90;
}
constexpr std::uint32_t aura_check_first = 64, aura_check_every = 64;

// The engine's hash of a list: its first argument is the seed (0 in the apply), then the list and its length in bytes.
using AuraHash = std::uint32_t (*)(std::uint32_t seed, const void* data, std::uint32_t bytes);
// Whether the apply would leave `fleet` as it is for `slot`: its three counts and hashes and the last value match.
bool aura_slot_matches(const unsigned char* fleet, const unsigned char* slot, AuraHash hash) noexcept;

// True when the dispatcher, the apply, the hash and its inner routine hold their reviewed bytes and each run holds
// its reviewed original bytes inside the dispatcher.
bool aura_apply_skip_routines_match(const unsigned char* base, const AuraApplySkipLayout& layout) noexcept;
// Arms the feature; call once before the runs are written.
void configure_aura_apply_skip(unsigned char* base, const AuraApplySkipLayout& layout) noexcept;
// The two mid-routine hooks, for prepare_mid_hooks.
constexpr std::size_t aura_apply_skip_runs = 2;
std::size_t aura_apply_skip_specs(unsigned char* base, const AuraApplySkipLayout& layout,
                                  MidHookSpec (&specs)[aura_apply_skip_runs]) noexcept;

// Since start-up (the activity line and the tests).
struct AuraApplySkipTotals {
    std::uint64_t skipped = 0;          // apply calls skipped: the fleet's slot matches
    std::uint64_t passes = 0;           // passes whose fleets the workers compared
    std::uint64_t passes_declined = 0;  // passes the framework handed back (too few fleets, site not active)
    std::uint64_t engine_checked = 0;   // applies the engine ran on an engine-checked pass, the comparison equal
    std::uint64_t changed = 0;          // applies the engine ran: the slot differs
    std::uint64_t no_entry = 0;         // applies of a fleet without a usable entry
    std::uint64_t mismatches = 0;       // engine-checked: the comparison at the call differed (the feature ends)
};
AuraApplySkipTotals aura_apply_skip_totals() noexcept;
bool aura_apply_skip_active() noexcept;
// For tests: the checks' schedule starts over and the site is active again.
void reset_aura_apply_skip_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;
}
