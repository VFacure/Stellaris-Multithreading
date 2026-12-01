#pragma once
#include "country_split.hpp"
#include <cstddef>
#include <cstdint>

// The safety net (task A6, the first agent): the country split for engine code that has not been proven to write only its own
// country. A candidate runs speculatively for every country in parallel, behind a write fence, and a country whose run
// would write past the fence is discarded and run again serially. Under the owner's bar (single-player; no race, no
// corruption, no crash) the fence is what makes this safe; the A3 write watch only says how often it fires.
//
// One pass:
//   1. The calling thread draws one random stream per country, in index order (country_split.hpp), when `seed` is set.
//   2. The fence goes up: every page that holds a byte of a fence range (every country object, the watched globals) is
//      made read-only for the whole process.
//   3. `work(context, index)` runs once per country on the guarded pool (parallel_pool.hpp), with the country's stream
//      bound and its defer() calls recorded. The work writes its results only to memory outside the fence: buffers of
//      its own. Reads are free: nothing inside the fence changes while it is up.
//   4. A run ends one of two ways.
//      Kept: it returned, and nothing it did reached the fence.
//      Discarded: engine code tried to write a fenced page (the write never happens: the fault comes first), or engine
//      code faulted in another way. The run is abandoned at that instruction: the thread resumes at the run's start,
//      the engine frames below are dropped without running (what they allocated is leaked, never freed twice), and its
//      recorded calls and results are thrown away. Nothing it would have written past the fence was written.
//   5. After the full join the fence comes down. On the calling thread, in index order: each kept run's recorded calls
//      are replayed and `commit(context, index)` takes its results; then each discarded country runs
//      `serial(context, index)`, with the fence down, the main random generator and defer() making its calls at once:
//      exactly the serial engine call.
//
// Code outside the engine (the C runtime, the system, this DLL) is never abandoned, because it may hold a lock. When it
// writes a fenced page inside a run, the page is opened for that one instruction (a single step) and protected again.
// If the write lands inside a fence range the run is discarded as well, and `tainted` counts it: the one case where a
// discarded run left a write behind. A thread that is not in a run (a game thread beside the pass) and writes a fenced
// page waits until the fence comes down, then makes its write; past `bystander_wait_ms` it is stepped through instead.
// While a page is stepped open, every other thread inside a run is suspended, so no run's write can pass the open page
// unseen; a thread does not start a run during a step. A thread is never left suspended inside ntdll, where it may
// hold the vectored-handler list or the heap that the stepping thread passes through on its way back.
//
// Limits, by construction:
//   - Only the fence ranges are watched. A write to the heap outside them (a list another country owns, a manager's
//     map) is not seen. The A3 write watch log (research/A3 Diagnostic Run.md) is the evidence for what a candidate
//     writes; the fence only enforces the country objects and the globals.
//   - An engine routine abandoned while it holds a lock outside the fence keeps it. Candidates are checked for that
//     statically (research/Country Daily Split.md, *The safety net*).
//   - The page size is the grain of the protection, not of the fence. A range may name the run that owns it (`owner`,
//     a pass index): that run's engine code may write it, and each such write is stepped over its page like code outside
//     the engine (`own_steps`), with every other runner held. So objects smaller than a page, several to a page (fleets),
//     can each be one run's own while the rest of the page stays fenced. Those writes land in place, so the net keeps a
//     copy of every owned range from before the pass and puts a discarded run's ranges back before its serial call (and
//     every run's, when the fence breaks or `work` throws). Owned ranges must not overlap one another. A write by engine code to an unfenced byte of a
//     fenced page discards the run (`neighbour_writes`), unless the pass steps neighbours (`step_neighbours`,
//     `neighbour_steps`). Either way it is never a wrong result.
//
// When the fence cannot be put up whole (a page whose protection cannot be changed), or the pass is nested inside a
// split, or the net is not configured, no run is speculative: every country goes through `serial`, in index order.
// If `work` throws (an exception of this DLL's code), the fence comes down, nothing is committed, and it is rethrown.
namespace smt {
constexpr std::size_t no_owner=static_cast<std::size_t>(-1);
// [begin, end), fenced for every run but `owner` (no_owner: for every run).
struct FenceRange { std::uintptr_t begin=0, end=0; std::size_t owner=no_owner; };

struct SafetyNetPass {
    std::size_t count=0;
    CountryWork work=nullptr;      // fenced, parallel: writes only its own buffers
    CountryWork commit=nullptr;    // calling thread, fence down, index order: takes a kept run's results (optional)
    CountryWork serial=nullptr;    // calling thread, fence down, index order: the engine's own serial call
    void* context=nullptr;
    SeedSource seed=nullptr; void* seed_context=nullptr;   // optional: the main generator, for per-country streams
    const FenceRange* fence=nullptr; std::size_t fence_count=0;
    bool step_neighbours=false;    // engine writes to unfenced bytes of fenced pages are stepped, not discarded
};

struct SafetyNetStats {
    std::uint64_t passes=0;
    std::uint64_t countries=0;
    std::uint64_t kept=0;
    std::uint64_t fallbacks=0;          // countries that ran `serial` (discarded runs, and every country of an unfenced pass)
    std::uint64_t violations=0;         // engine code tried to write a fence range: discarded
    std::uint64_t neighbour_writes=0;   // engine code tried to write another byte of a fenced page: discarded
    std::uint64_t own_steps=0;          // engine code wrote a range its run owns: stepped
    std::uint64_t neighbour_steps=0;    // engine code wrote another byte of a fenced page, with step_neighbours: stepped
    std::uint64_t faults=0;             // engine code faulted elsewhere inside a run: discarded
    std::uint64_t tainted=0;            // code outside the engine wrote a fence range inside a run: let through, discarded
    std::uint64_t foreign_steps=0;      // code outside the engine stepped over a fenced page inside a run
    std::uint64_t bystander_waits=0;    // a thread outside the pass waited for the fence to come down
    std::uint64_t bystander_steps=0;    // ... and was stepped through instead, past the wait
    std::uint64_t unfenced_passes=0;    // passes whose fence could not be put up whole, or that were nested
    std::uint64_t protect_failures=0;
    std::uint64_t deferred_calls=0;     // replayed calls of kept runs
};

// Binds the net to the engine's code, [code, code + size): the only code a run is ever abandoned in. Installs the
// exception handler. Call once, before the first pass; false when the handler cannot be installed.
bool configure_safety_net(const void* code,std::size_t size,std::uint32_t bystander_wait_ms=100) noexcept;
// Runs one pass, as above. Returns this pass's counts; the totals since start-up add up every pass.
SafetyNetStats run_guarded_country_split(const SafetyNetPass& pass);
SafetyNetStats safety_net_totals() noexcept;
// True while the calling thread runs `work` inside a pass.
bool inside_guarded_run() noexcept;
}
