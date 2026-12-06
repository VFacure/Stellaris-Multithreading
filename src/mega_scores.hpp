#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature mega_scores (second mask word, bit 9): the megastructure placement search's system scores, computed on the
// worker pool (offload.hpp, shape 1; research/Offload Framework.md, *The megastructure placement search*).
//
// When the AI's interior minister plans a megastructure for a construction ship, the placement search
// (FindBestPositionForMegaStructure) builds the list of systems the ship reaches and scores each one, in the list's
// order: is the type possible there (its system check and its `possible` trigger), can it be queued (CanQueue, with
// CanAfford), and its `ai_weight` in that system. A system that passes all three gets a random part added from a counter
// the search carries, and the best is kept by the type's placement mode. The three asks are the search's cost, and the
// search runs inside one country's AI update: on the engine's workers, or on the main thread when it takes the AI
// dispatcher's items. A large empire's weekly planning is the AI phase's long item, and these searches are part of it.
//
// This feature computes the three asks for every listed system on the worker pool right before the search's loop, and
// the loop's calls take them from that pass:
//   fork     (before the loop, a mid-routine run)   one offloaded pass: each system's three answers, in the engine's
//                                                   order of asking (queue only when possible, weight only when both)
//   serve    (the scoring routine's three calls,    a call whose system is the pass's next one, with the pass's type,
//             redirected)                           country and ship scope, takes the pass's answer
// The random part, the placement modes and the choice stay the engine's, on the searching thread, in the list's order.
//
// What keeps a pass valid: the searching thread waits in the fork while the workers run, and between the fork and the
// loop's last call it runs only the scoring routine's own choice: the counter's draws, the planet search and the random
// picks, which write the search's frame, its caller's best and its result. The three asks read none of those. A served
// call must be the pass's next system, in the same search (the fork starts a new pass on every call of the search, and
// the scoring routine is called only from its loop).
//
// What keeps the workers' evaluation to reads: a pass is forked only inside a country's AI update (the window of the
// country-update hook, ai_weight_cache.hpp), where the AI only queues its actions and the game state the asks read does
// not change; never with the script profiler's flag set (its path writes the profiler's globals). The workers run
// outside every update, so the AI-update caches answer nothing there; on the searching thread, which takes items of the
// pass too and runs the serial side of checked passes, the caches are suspended while it computes (AiCacheSuspend), so
// both sides evaluate the same way. The workers share the ship's scope object: its bytes are compared after every pass,
// and a change ends the feature.
//
// The checks: the framework computes checked passes both ways and compares; on engine-checked passes (the first
// mega_check_first, then one in mega_check_every) nothing is served and each of the engine's answers is compared with
// the pass's. A difference ends the feature for the session with a log line that names the system, the ask, both
// answers and the engine's answer again with the AI caches suspended, so the line tells a cache from a thread.
namespace smt {
// The search's frame (tools/mega_scores.py pins every line these were read from).
namespace mega_scores_shape {
constexpr std::size_t frame_type = 0x130;                          // [rbp + 0x130]: the type (third argument's home)
constexpr std::size_t list_entries = 0x58, list_count = 0x64;      // [rsp + ...]: the reachable systems and their count
constexpr std::size_t entry_size = 16;                             // an entry: the system, then eight more bytes
constexpr std::size_t ship_scope = 0x70;                           // [rsp + 0x70]: the ship's scope object
constexpr std::size_t scope_bytes = 0x170;                         // its bytes, compared around every pass
constexpr std::size_t system_id = 0x8;                             // a system's id, for the log
constexpr std::size_t type_key = 0x20;                             // the type's key: a string (data or inline text)
constexpr std::int32_t system_limit = 1 << 16;                     // a count above this is not trusted
}
constexpr std::uint32_t mega_check_first = 256, mega_check_every = 32;
constexpr std::size_t mega_minimum = 24;    // fewer systems are not worth a fork
constexpr std::size_t mega_chunk = 4;       // systems a worker claims at once

// True when the search, the scoring routine and the three asks hold their reviewed bytes, the fork's run its reviewed
// original bytes, and the three call sites their calls.
bool mega_scores_routines_match(const unsigned char* base, const MegaScoresLayout& layout) noexcept;
// Arms the feature; call once before the run and the calls are written.
void configure_mega_scores(unsigned char* base, const MegaScoresLayout& layout) noexcept;
// The fork's mid-routine run, for prepare_mid_hooks.
constexpr std::size_t mega_scores_runs = 1;
std::size_t mega_scores_specs(unsigned char* base, const MegaScoresLayout& layout,
                              MidHookSpec (&specs)[mega_scores_runs]) noexcept;
// The three redirected calls, for apply_call_redirects. 0 when a site does not hold its call.
constexpr std::size_t mega_scores_sites = 3;
std::size_t prepare_mega_scores(unsigned char* base, const MegaScoresLayout& layout,
                                CallRedirect (&out)[mega_scores_sites]) noexcept;

// The redirected calls: the engine's own signatures.
bool mega_possible_entry(const void* type, const void* country, const void* system, const void* scope, void* why);
bool mega_queue_entry(const void* type, const void* country, const void* system, void* why, std::uint8_t skip_afford);
std::int64_t* mega_weight_entry(const void* type, std::int64_t* out, const void* country, const void* system);

// Since start-up (the activity line, the 30-day line and the tests).
struct MegaScoresTotals {
    std::uint64_t searches = 0;         // searches seen at the fork
    std::uint64_t passes = 0;           // passes the workers computed
    std::uint64_t systems = 0;          // systems scored on the workers
    std::uint64_t largest = 0;          // the most systems in one pass
    std::uint64_t served = 0;           // the engine's asks answered from a pass
    std::uint64_t engine_checked = 0;   // the engine's asks on engine-checked passes, equal to the pass's
    std::uint64_t outside_update = 0;   // searches outside a country's AI update: the engine's
    std::uint64_t declined = 0;         // searches left to the engine: the profiler on, too few systems, or the framework
                                        // handed the pass back
    std::uint64_t no_entry = 0;         // asks during a pass that were not the pass's next (the pass ends)
    std::uint64_t mismatches = 0;       // the engine's answer differed from the pass's (the feature ends)
    std::uint64_t mismatched[3]{};      // of them, by ask: possible, queue, weight
    std::uint64_t scope_changed = 0;    // the ship's scope changed while the workers ran (the feature ends)
};
MegaScoresTotals mega_scores_totals() noexcept;
// Writes the line for the last `days` game days: the searches, the passes, the systems scored on the workers, the
// searching threads' time in the passes a game day, what was served and checked, and the mismatches by ask.
void mega_scores_report(std::uint32_t days) noexcept;
// Whether the feature still serves (false once a check failed or the framework stepped it aside).
bool mega_scores_active() noexcept;
// For tests: the checks' schedule starts over and the site is active again.
void reset_mega_scores_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;
}
