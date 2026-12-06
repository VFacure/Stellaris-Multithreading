#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature tech_scan (second mask word, bit 59): an offload of shape 1 (offload.hpp) in the country daily update.
//
// Every day each country refreshes its research alternatives one area at a time (the daily refresh, 4.6.1 0x8f9a70),
// through the scan (0x8fe530, technology_status.cpp). When an area has too few alternatives left, after research
// completes, the scan walks every tech of the area. For each tech that is not already an alternative and not disabled
// it asks the can-research check (0x85b090): the tech's `potential` trigger, the research queue, what is researched,
// the prerequisites and the previous tier's count. A tech that passes is then weighed, and the new alternatives are
// drawn with the shared random generator. The check is most of the scan's time (run I: 3.3 of its 3.8 ms a game day;
// the weight was never sampled).
//
// The feature asks the check for every tech the loop will ask about, on the worker pool, before the loop, and the loop
// takes each answer from that pass instead of calling:
//   fork   (before the loop)                one offloaded pass: the check of every tech the loop will reach
//   serve  (the check's arguments)          a tech with a usable answer takes it and skips the call
//   check  (after the call)                 on engine-checked passes the engine's answer is compared with the pass's
//
// What keeps an answer valid from the fork to its use:
//   - the workers run while the main thread waits in the fork, and they only read: with the script profiler's flag clear
//     and no tooltip, the check writes only its stack and its temporaries, and the engine's AI update already
//     evaluates the same potentials and prerequisites on its own workers;
//   - inside the loop the scan writes only its own stack arrays, and asks the weight, which reads. Engine-checked passes
//     watch that rule in the running game: nothing is served, the engine asks every check itself, and each answer must
//     equal the pass's. A difference turns the feature off for the session, with a log line;
//   - a pass forks only on the game's main thread, for the daily refresh's call of the scan (its return address), with
//     the profiler's flag clear, so never inside an engine pass.
// The weight, the marks, the draws and every write stay the engine's.
namespace smt {
namespace tech_scan_shape {
// The scan's frame: rbp is the entry's rsp less 0xe8. The return address, then the homes of the technology status
// (this), the area and the reroll flag; the area's tech list (its entries and their count).
constexpr std::ptrdiff_t frame_return = 0xe8, frame_status = 0xf0, frame_flag = 0x100, frame_list_entries = 0x88,
                         frame_list_count = 0x94;
// The status's country. A tech's index (its slot in the marks, the scan's per-tech bytes) and flags.
constexpr std::size_t status_country = 0x10, tech_index = 8, tech_flags = 0xa60;
// Flag bit 2: a tech the scan never offers. Mark 0xff: the tech is one of the area's alternatives already.
constexpr std::uint32_t tech_flag_never = 1u << 2;
constexpr std::uint8_t mark_alternative = 0xff;
}
constexpr std::uint32_t tech_scan_check_first = 32, tech_scan_check_every = 32;
// Fewer techs than this are not worth a fork; more than this is not a list the scan builds.
constexpr std::size_t tech_scan_minimum = 16, tech_scan_limit = 1u << 16;

// (tech, country, tooltip) -> the country may research the tech. The engine's can-research check.
using TechCheck = std::uint8_t (*)(const void* tech, const void* country, void* tooltip);
// Whether the scan's loop asks the check for `tech`: not an alternative already (unless the scan rerolls) and not
// flagged never. `marks` are the scan's per-tech bytes as they stand before the loop.
bool tech_scan_asks(const unsigned char* tech, const unsigned char* marks, bool reroll) noexcept;

// True when the scan and the check hold their reviewed bytes, each run holds its reviewed original bytes inside the
// scan, and the daily refresh's instruction before the return address calls the scan.
bool tech_scan_routines_match(const unsigned char* base, const TechScanLayout& layout) noexcept;
// Arms the feature; call once before the runs are written. `main_thread` 0 takes the process's first thread.
void configure_tech_scan(unsigned char* base, const TechScanLayout& layout, std::uint32_t main_thread = 0) noexcept;
// The three mid-routine hooks, for prepare_mid_hooks.
constexpr std::size_t tech_scan_runs = 3;
std::size_t tech_scan_specs(unsigned char* base, const TechScanLayout& layout,
                            MidHookSpec (&specs)[tech_scan_runs]) noexcept;

// Since start-up (the activity line and the tests).
struct TechScanTotals {
    std::uint64_t served = 0;          // checks answered from a pass: the call skipped
    std::uint64_t passes = 0;          // scans whose checks the workers computed
    std::uint64_t checks = 0;          // checks computed on the workers
    std::uint64_t engine_checked = 0;  // checks the engine ran on an engine-checked pass, equal to the pass's
    std::uint64_t other_caller = 0;    // scans left to the engine: not the daily refresh's call, or not the main thread
    std::uint64_t declined = 0;        // scans left to the engine: profiler on, too few techs, the framework's refusal
    std::uint64_t no_entry = 0;        // checks the loop asked without a usable answer
    std::uint64_t mismatches = 0;      // engine-checked: the engine's answer differed (the feature ends)
};
TechScanTotals tech_scan_totals() noexcept;
bool tech_scan_active() noexcept;
// For tests: the checks' schedule starts over and the site is active again.
void reset_tech_scan_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;
}
