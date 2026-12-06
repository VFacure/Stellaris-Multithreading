#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature component_weights (second mask word, bit 58): script triggers at a call site that only reads, evaluated on the
// worker pool (offload.hpp, shape 1; research/Offload Framework.md, *Script triggers at a call site that only reads*).
//
// The ship designer picks each slot's component with one search: for every candidate of a component set it asks the
// candidate's `ai_weight` (the template's weight block: a base and modifiers, each a trigger and a factor, evaluated with
// the designer's scope), skips a candidate whose weight is not positive, checks the rest and keeps the best. The weights
// are the search's cost. The search runs serially in the countries' daily update and when research completes; the
// engine's own AI update runs the same search on its workers.
//
// This feature computes every candidate's weight on the worker pool right before the search's loop, and the loop's call
// takes it from that pass:
//   fork   (before the loop)   one offloaded pass: the weight of each distinct candidate, with the search's scope
//   serve  (before the call)   a candidate with a usable result skips the engine's call
//   check  (after the call)    on engine-checked passes the engine's weight is compared with the pass's
//
// What keeps a pass valid: the workers run while the main thread waits in the fork, and the loop between the fork and its
// last call runs only the search's own checks of earlier candidates (their triggers and their cost), which the engine's
// AI update runs on its workers too. A served candidate must be the one the pass computed at that index of the same list,
// in the same call of the search (its frame).
//
// What keeps the workers' evaluation to reads: a pass is forked only on the game's main thread, never on a stack that
// holds the engine's parallel-for (inside an engine pass the engine's workers are busy), never inside a country's AI
// update (the main thread takes the AI dispatcher's items too, while the engine's workers run the others; and there the
// AI-update caches answer on the main thread but not on the pool's threads, so the two sides could differ: run M's
// mismatch), and never with the script profiler's flag set (its path in the weight writes the profiler's globals). The
// AI update's window is the country-update hook (ai_weight_cache.hpp), installed whenever this feature is on. Each distinct candidate is one item, so no
// two workers evaluate the same weight block at once. The workers share the search's scope object: its header is
// compared after every pass, and a change ends the feature.
//
// The checks: the framework computes checked passes both ways and compares; on engine-checked passes (the first passes,
// then one in component_check_every) nothing is served and each engine weight is compared with the pass's. A difference
// ends the feature for the session, with a log line, and the engine computes from then on.
namespace smt {
// The search's instruction shape (tools/component_weights.py pins it on each build and compares every line these were
// read from).
namespace component_weights_shape {
constexpr std::size_t list_entries = 0x50, list_count = 0x5c;   // the candidates: an array of pointers, and its count
constexpr std::size_t frame_weight = 0x20;                      // [rbp + 0x20]: the 64-bit weight the call writes
constexpr std::size_t frame_candidate = 0x30;                   // [rbp + 0x30]: the candidate the serve run keeps
constexpr std::size_t frame_scope = 0xb0, frame_fourth = 0xb8;  // the third and fourth arguments' homes
constexpr std::size_t scope_header = 0x88;                      // the scope's bytes the AI weight cache's key reads
constexpr std::int32_t candidate_limit = 1 << 16;               // a count above this is not trusted
}
constexpr std::uint32_t component_check_first = 32, component_check_every = 32;
constexpr std::size_t component_minimum = 8;    // fewer distinct candidates are not worth a fork

// True when the search, the weight and the parallel-for hold their reviewed bytes and each run holds its reviewed
// original bytes inside the search.
bool component_weights_routines_match(const unsigned char* base, const ComponentWeightsLayout& layout) noexcept;
// Arms the feature; call once before the runs are written. `main_thread` 0 takes the process's first thread.
void configure_component_weights(unsigned char* base, const ComponentWeightsLayout& layout,
                                 std::uint32_t main_thread = 0) noexcept;
// The three mid-routine hooks, for prepare_mid_hooks.
constexpr std::size_t component_weights_runs = 3;
std::size_t component_weights_specs(unsigned char* base, const ComponentWeightsLayout& layout,
                                    MidHookSpec (&specs)[component_weights_runs]) noexcept;

// Since start-up (the activity line and the tests).
struct ComponentWeightsTotals {
    std::uint64_t served = 0;           // weights taken from the workers' pass
    std::uint64_t passes = 0;           // passes the workers computed
    std::uint64_t weights = 0;          // weights computed on the workers (distinct candidates)
    std::uint64_t engine_checked = 0;   // engine weights on engine-checked passes, equal to the pass's
    std::uint64_t other_thread = 0;     // searches on another thread than the game's main thread
    std::uint64_t in_engine_pass = 0;   // searches on the main thread inside an engine pass or a country's AI update
    std::uint64_t declined = 0;         // searches left to the engine: the profiler on, too few candidates, or the
                                        // framework handed the pass back
    std::uint64_t no_entry = 0;         // calls during a pass without a usable result
    std::uint64_t mismatches = 0;       // the engine's weight differed from the pass's (the feature ends)
    std::uint64_t scope_changed = 0;    // the scope's header changed while the workers ran (the feature ends)
};
ComponentWeightsTotals component_weights_totals() noexcept;
// Whether the feature still serves (false once a check failed or the framework stepped it aside).
bool component_weights_active() noexcept;
// For tests: the checks' schedule starts over and the site is active again.
void reset_component_weights_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;
}
