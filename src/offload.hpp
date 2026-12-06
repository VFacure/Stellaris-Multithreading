#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

// The offload framework: the shared machinery that moves work off the main thread (research/Offload Framework.md).
// An offload is one site: a place in the engine's day where work runs on other threads by one of three shapes.
//
//   1. Items (offload_items): the work splits into items. Workers compute each item's result into a slot of its own
//      while the calling thread waits; the calling thread then applies the results in index order. The engine's state
//      is written only by apply, on the calling thread, so the merge is deterministic. A site whose apply writes only
//      its own per-index slots may let the workers apply instead (OffloadItems::apply_anywhere, the lean passes).
//   2. Snapshot, compute, apply (offload_start, offload_join): the caller copies what the work reads into the task's
//      context, a background lane computes while the main thread goes on, and the caller joins at a fixed point and
//      applies the result there.
//   3. Overlap (the same two calls, with OffloadGuardRange): the task reads live state beside a stretch of the main
//      thread that only reads it too. offload_join is the hard barrier: the task has ended when it returns, and the
//      caller places it before the first write of the tick.
//
// Safety is the same for every shape:
//   - The check. On a checked pass the work also runs the serial way on the calling thread, on the same input, and the
//     two results are compared byte for byte. The serial result is the one applied. A difference fails the site.
//   - The guard. On a checked pass the ranges the site declared are fenced read-only while the workers run. A worker
//     that writes one fails the site. Another thread that writes one (the main thread, in an overlap) fails the site
//     too, and its write waits until the task has ended, so the task never sees it.
//   - The fallback. A failed site refuses every later pass (offload_items and offload_start return false), and the
//     caller runs the engine's serial path. A site also steps aside, the same way, when its checked passes show that
//     the offload is not faster than the serial run on this machine. Each change of state writes one log line.
//
// Nothing here assumes a core count: the item pool is parallel_pool.hpp's (hardware threads less one), and the
// background lanes are what is left beside the main thread and the engine's own workers (offload_lane_count).
namespace smt {
enum class OffloadState : std::uint32_t {
    active = 0,       // passes run offloaded
    stepped_aside,    // the checked passes showed no gain on this machine: serial for the session
    failed,           // a check or the guard failed: serial for the session
};

// Why a site left `active`.
enum class OffloadReason : std::uint32_t { none = 0, mismatch, guard_worker_write, guard_outside_write, no_gain, error };

// [begin, end): memory the site's workers read and nothing may write while they run.
struct OffloadGuardRange { const void* begin = nullptr; const void* end = nullptr; };

// When passes are checked: the first `first` passes, then one pass in every `every` (0: never again).
// `step_aside`: judge the site's gain from its checked passes (offload.cpp, gain_checks) and step aside without one.
// A site whose serial alternative is not its own compute (the engine computes more than the offload does) turns it off.
struct OffloadCheckPolicy { std::uint32_t first = 16; std::uint32_t every = 256; bool step_aside = true; };

struct OffloadTotals {
    std::uint64_t offloaded = 0;      // passes that ran on the workers
    std::uint64_t refused = 0;        // passes handed back to the serial path (state, guard, too few items, no pool)
    std::uint64_t checked = 0;        // offloaded passes that were also run serially and compared
    std::uint64_t mismatches = 0;     // checked passes whose results differed
    std::uint64_t guard_hits = 0;     // writes to a declared range while workers ran
    std::uint64_t neighbour_writes = 0; // writes beside a declared range on a fenced page (the page is opened: not a failure)
    std::uint64_t items = 0;          // items computed on the workers
    std::uint64_t pass_ticks = 0;     // the calling thread's time in offloaded passes (QueryPerformanceCounter ticks)
    std::uint64_t check_parallel_ticks = 0, check_serial_ticks = 0; // checked passes: the compute both ways
};

// One site. Declare it at namespace scope; it registers itself. `name` is the feature's name in the log.
class OffloadSite {
public:
    explicit OffloadSite(const char* name, OffloadCheckPolicy policy = {}) noexcept;
    OffloadSite(const OffloadSite&) = delete;
    OffloadSite& operator=(const OffloadSite&) = delete;
    const char* name() const noexcept { return name_; }
    OffloadState state() const noexcept { return state_.load(std::memory_order_acquire); }
    OffloadReason reason() const noexcept { return reason_.load(std::memory_order_acquire); }
    OffloadTotals totals() const noexcept;
    OffloadSite* next() const noexcept { return next_; }
    // Leaves `active` for the session and writes the log line; the first call wins. For a site's own checks too.
    void leave(OffloadState state, OffloadReason reason, std::uint64_t detail = 0) noexcept;
    // Writes "offload <name>: <text>" to the log: a change in how the site works that is not a change of state.
    void note(const char* text) const noexcept;
    // For tests: back to `active`, totals cleared.
    void reset_for_tests(OffloadCheckPolicy policy) noexcept;

private:
    friend struct OffloadAccess;
    const char* name_;
    OffloadCheckPolicy policy_;
    OffloadSite* next_ = nullptr;
    std::atomic<OffloadState> state_{OffloadState::active};
    std::atomic<OffloadReason> reason_{OffloadReason::none};
    std::atomic<std::uint64_t> offloaded_{0}, refused_{0}, checked_{0}, mismatches_{0}, guard_hits_{0}, neighbours_{0},
        items_{0}, pass_ticks_{0}, check_parallel_ticks_{0}, check_serial_ticks_{0}, passes_seen_{0},
        reported_ticks_{0};
};

// Every site declared so far, newest first.
OffloadSite* offload_sites() noexcept;

// Where state changes and offload_report write their lines. Set once at start-up; without it nothing is written.
using OffloadLineSink = void (*)(const char* line) noexcept;
void set_offload_log(OffloadLineSink sink) noexcept;
// One line per site that ran at least one pass: its passes, checks and state since start-up, and the calling thread's
// time in its passes per game day over the `days` since the report before this one.
void offload_report(std::uint32_t days) noexcept;

// --- Shape 1: items ---------------------------------------------------------------------------------------------
// compute: on any thread, any order, each index exactly once. It reads shared state and writes only `result`
// (result_size bytes, zeroed before the call). It must give the same bytes for the same input.
using OffloadCompute = void (*)(void* context, std::size_t index, void* result);
// apply: on the calling thread, index 0 first. The only step that writes shared state.
using OffloadApply = void (*)(void* context, std::size_t index, const void* result);

struct OffloadItems {
    std::size_t count = 0;
    std::size_t result_size = 0;
    void* context = nullptr;
    OffloadCompute compute = nullptr;
    OffloadApply apply = nullptr;
    const OffloadGuardRange* guard = nullptr;   // fenced on checked passes
    std::size_t guard_count = 0;
    std::size_t chunk = 16;                     // items a worker claims at once
    std::size_t minimum = 64;                   // fewer items than this are not worth a fork
    // The site's apply writes only what belongs to its own index (no two indices write the same byte, no shared
    // counter), and only into the site's own tables, which the site reads after offload_items returned true. Then, on
    // an unchecked pass with the lean passes on (set_offload_lean), each worker applies an item right after computing
    // it, into a result zeroed for it alone: the calling thread neither applies nor holds the results, and no buffer of
    // every result is filled or read. Checked passes keep the order above. A pass that throws may have applied some
    // items; it returns false as before, and the site reads none of them.
    bool apply_anywhere = false;
};

// Runs one pass. True: every item was computed and applied. False: nothing was done (the site is not active, the pool
// may not split work now, or there are too few items) and the caller runs the engine's serial path.
bool offload_items(OffloadSite& site, const OffloadItems& pass);

// The lean passes (feature offload_lean, second word, bit 61; off by default until its bench). On: sites that allow it
// (OffloadItems::apply_anywhere) apply on the workers on unchecked passes, and every pass of the pool joins lean (the
// calling thread spins briefly for the last worker before it sleeps, and is woken once, by the last worker to leave:
// parallel_pool.hpp). Set once at start-up, before any pass.
void set_offload_lean(bool on) noexcept;
bool offload_lean() noexcept;
struct OffloadLeanTotals {
    std::uint64_t passes = 0;           // unchecked passes whose items the workers applied
    std::uint64_t items = 0;            // items applied on the workers
    std::uint64_t joins = 0;            // the pool's lean joins (every parallel pass while on)
    std::uint64_t joins_slept = 0;      // of them, joins whose caller slept for the last worker after its spin
};
OffloadLeanTotals offload_lean_totals() noexcept;

// --- Shapes 2 and 3: a task beside the main thread -------------------------------------------------------------
// The task: runs once, on a background lane or, when no lane took it before the join, on the joining thread. It
// writes only `result`.
using OffloadTask = void (*)(void* context, void* result);

struct OffloadWork {
    void* context = nullptr;                    // shape 2: owns the snapshot the task reads
    OffloadTask task = nullptr;
    void* result = nullptr;                     // result_size bytes the caller owns until the join returns
    std::size_t result_size = 0;
    const OffloadGuardRange* guard = nullptr;   // shape 3: the live state the task reads; fenced on checked passes
    std::size_t guard_count = 0;
    bool exact = true;                          // the result must equal a serial run at the join (checked passes)
};

// An offloaded task in flight. One per site at a time.
struct OffloadTicket { std::uint32_t slot = 0; std::uint64_t serial = 0; bool valid() const noexcept { return serial != 0; } };

// Starts the task. An invalid ticket: nothing was started (the site is not active, or it has a task in flight) and
// the caller computes serially at its fixed point.
OffloadTicket offload_start(OffloadSite& site, const OffloadWork& work);
// The barrier. Returns once the task has ended and the fence, if any, is down. True: `result` holds the result to
// apply; on a checked pass, or after a guard hit, it is the result of a second run made here, on the joining thread.
// False: the ticket is not valid, and nothing was computed.
bool offload_join(OffloadSite& site, OffloadTicket ticket);

// --- The machine -----------------------------------------------------------------------------------------------
// Background lanes for a machine with `hardware_threads` logical processors whose engine runs `engine_workers` job
// threads: what is left beside the main thread and those workers, never more than 8. 0 means a started task runs at
// its join, on the joining thread.
std::size_t offload_lane_count(unsigned hardware_threads, unsigned engine_workers) noexcept;
// Starts the item pool and `lanes` background lanes (idempotent). Returns the lanes running.
std::size_t start_offload(std::size_t lanes) noexcept;
// For tests: checked passes run without parallel_guard's armed single-player reading.
void allow_offload_without_guard_for_tests(bool allow) noexcept;
}
