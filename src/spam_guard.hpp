#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "settings_file.hpp"
#include <cstddef>
#include <cstdint>

// Feature spam_guard (second mask word, bit 26): a governor for engine operations that repeat pointlessly.
//
// Spam, defined once, here. An operation is spamming for one scope (a country, a planet, a fleet) on one game day when
// it runs more than `threshold` units without reaching its goal. A unit is a pass of the operation's loop, or a run of
// the routine when it has no loop. The threshold sits orders of magnitude above valid use and below the spinning case:
// a valid ethics repair moves one ethic per pass and reaches the cap within a handful of passes, while the spinning
// one runs the engine's whole limit of 1,000 passes, every day (research/Spam Guard.md). Only declared operations are
// counted, so heavy valid work (pathfinding, modifier rebuilds, AI weights) can never trip it.
//
// When a scope trips, the governor cuts it to the least that keeps the game correct, in this order:
// - pass_budget: each later call of that scope runs `budget` passes, then ends its loop the engine's own way. The scope
//   keeps moving toward its goal, a few passes a day instead of hundreds. The passes it runs are the engine's own, in
//   the engine's order: a cut call is a prefix of the call the engine would have made.
// - every_n_days: an operation without passes runs once every `every_days` days for that scope.
// - skip: only when neither is possible, the scope's calls are skipped.
// The cut lifts when the scope reaches its goal, when its inputs change (something else changed what the operation
// reads), or when a save is loaded or a game started (the game epoch moves). Multiplayer sessions run the engine alone.
//
// Every governed call is counted while the feature is on. Every 30 game days one line per operation goes to
// stellaris_mt.log; each trip and each lifted cut also gets a line (at most eight a window per operation).
//
// The detector. `detect` (on by default) writes those per-scope lines; `cut` (on by default) lets a tripped scope be
// cut. With `cut = off` the guard only watches: a scope over the threshold gets one "observed" line a day and the game
// runs exactly as without the guard. Neither setting changes what is counted.
//
// The hooks. An operation's routine is hooked at its entry and acts only when called from its reviewed call site (the
// return address); every other caller runs the engine's code untouched. An operation with a loop also has the routine
// it calls once per pass hooked, acting only when called from the reviewed site inside the loop. Arguments are taken as
// four integers or pointers (rcx, rdx, r8, r9) and the result as one integer (rax): a guarded routine must fit that.
namespace smt {
enum class SpamReduction : std::uint8_t { pass_budget, every_n_days, skip };

struct SpamArgs { std::uintptr_t a, b, c, d; };
using SpamRoutine = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);

// One guarded operation: adding one is one of these, plus its reviewed routines and sites in the build manifest.
struct SpamOperation {
    const char* name;                                     // in the log
    SpamReduction reduction;                              // what a cut scope gets (pass_budget needs counts_passes)
    std::uint32_t engine_limit;                           // the engine's own pass limit, for the "held back" estimate
    bool counts_passes;                                   // units are passes (pass hook) or runs
    bool (*applies)(const SpamArgs&);                     // the call is the one declared (else the engine runs it)
    std::uint64_t (*scope)(const SpamArgs&);              // the scope key, shown in the log
    std::uint64_t (*inputs)(const SpamArgs&);             // what decides the outcome, read at entry and after the run
    bool (*goal)(const SpamArgs&);                        // after a run: the state it drives toward is reached
    bool (*pass_goal)(const SpamArgs&, std::uintptr_t);   // a pass's result reached the goal (counts_passes)
    std::uintptr_t (*stop)(const SpamArgs&);              // what the pass routine returns to end the loop the engine's way
    std::uintptr_t skip_result;                           // what a skipped run returns
    std::uint32_t threshold_floor = 0;                    // the least threshold this operation trips at (0: the setting)
};

// What the governor reads from the game, and where its lines go.
struct SpamWorld {
    std::int64_t (*day_key)(void* context);               // game_day_key: (epoch << 32) | (day + 1); 0 without a game
    bool (*allowed)(void* context);                       // single player; nullptr: always
    void* context;
    void (*sink)(const char* line);                       // nullptr: stellaris_mt.log
};

constexpr std::size_t spam_operation_capacity = 8;
constexpr std::size_t spam_scope_capacity = 4096;
constexpr std::int32_t spam_window_days = 30;
constexpr std::uint32_t spam_event_lines = 8;             // trip and lift lines per operation and window

// Forgets every operation, scope and count, and takes the settings and the world. Call before adding operations.
void configure_spam_guard(const SpamGuardSettings& settings, const SpamWorld& world) noexcept;
// Registers an operation; returns its index, or spam_operation_capacity when full. `entry_resume` is the return address
// of the reviewed call of the routine, `pass_resume` that of the reviewed per-pass call (nullptr without passes).
std::size_t add_spam_operation(const SpamOperation& operation, const void* entry_resume, const void* pass_resume) noexcept;
// The detours to install for an index, and where the hook library writes each trampoline.
SpamRoutine spam_entry_detour(std::size_t index) noexcept;
SpamRoutine spam_pass_detour(std::size_t index) noexcept;
SpamRoutine* spam_entry_original(std::size_t index) noexcept;
SpamRoutine* spam_pass_original(std::size_t index) noexcept;
// The governed paths behind the detours' site checks (tests call them directly).
std::uintptr_t spam_govern_call(std::size_t index, const SpamArgs& args);
std::uintptr_t spam_govern_pass(std::size_t index, std::uintptr_t result) noexcept;

// Counts since configure_spam_guard (tests and diagnostics).
struct SpamTotals {
    std::uint64_t calls, units, goal_calls, max_goal_units, trips, cut_calls, cut_units, skipped, lifted, held_back;
};
SpamTotals spam_totals(std::size_t index) noexcept;
bool spam_scope_cut(std::size_t index, std::uint64_t scope) noexcept;
// One window line for an operation's counts (no newline); its length, or 0 when it does not fit.
int spam_window_line(const char* name, const SpamTotals& window, const std::uint64_t* cut_scopes, std::size_t cut_count,
                     bool counts_passes, const char* local_time, std::int32_t first_day, std::int32_t last_day, char* out,
                     std::size_t size) noexcept;

// ---- Retry loops ---------------------------------------------------------------------------------------------------
// Engine loops that try up to `bound` times to make something (a name, a species name, a trait set) and then take a
// fallback the engine itself defines. Each loop's control run (the instructions that decide whether to try again) is
// a mid-routine hook: the handler does the run's work exactly, counts the try, and, when the guard has cut that call
// site, leaves through the engine's own exhaustion branch, the state the engine reaches when every try fails.
// Per kind (tools/spam_loops.py proves the bytes; continuations in this order):
// - name_pick, `inc ebx; cmp ebx, bound; jl again`: continuations {again, done}.
// - name_unique, `inc r15d; cmp r15d, bound; mov rbx, [rbp+0x60]`, then `mov esi, 0; jl again`: {site + length}.
// - species_name, `cmp r15d, bound; lea rax, [lea_target]`, then `jl again`: {site + length}.
// - species_traits, `test ebx, ebx; jle done` at the loop's top, ebx counting bound tries down: {site + length, done}.
// A call is known from the loop's own counter: it restarts at its first value. The scope is the routine's caller
// (its return address as an RVA), so one spinning call site is cut and every other caller runs untouched. A unit is a
// try; only tries of calls that ran out (the whole bound, or a cut) count toward the threshold, which for these loops
// is at least `threshold_floor` = 10 whole calls a day. A call that ends before its bound has reached its goal and
// lifts its scope's cut (seen when the next call on that thread starts).
enum class SpamLoopKind : std::uint8_t { name_pick, name_unique, species_name, species_traits };
constexpr std::size_t spam_loop_kind_count = 4;
const char* spam_loop_name(SpamLoopKind kind) noexcept;
std::uint32_t spam_loop_continuation_count(SpamLoopKind kind) noexcept;

struct SpamLoop {
    SpamLoopKind kind{};
    const unsigned char* site = nullptr;                  // the control run
    const unsigned char* lea_target = nullptr;            // species_name: what the run's lea loads
    std::uint32_t bound = 0;                              // the engine's try limit
    // The scope: the loop routine's caller. nullptr: spam_loop_caller.
    std::uint64_t (*caller)(const MidContext& context, const unsigned char* site) = nullptr;
};
// Registers a retry loop as an operation; its index, or spam_operation_capacity when full or malformed.
std::size_t add_spam_loop(const SpamLoop& loop) noexcept;
// The handler of the loop's control run.
MidHandler spam_loop_handler(std::size_t index) noexcept;
// One try of a loop's call: `tries` are the tries the call has finished, `exhausted` that the engine is about to take
// its exhaustion branch on its own. True: stop now through that branch (the scope is cut and its budget is spent).
bool spam_govern_try(std::size_t index, std::uint32_t tries, bool exhausted, const MidContext& context) noexcept;
// The caller of the routine holding `site`, as an offset from the executable's base, by unwinding from the site.
std::uint64_t spam_loop_caller(const MidContext& context, const unsigned char* site) noexcept;

// The build's retry loops: every routine holds its reviewed bytes and every run its original bytes.
bool spam_loops_match(const unsigned char* base, const SpamGuardLayout& layout) noexcept;
// Registers each loop (after configure_spam_guard) and fills one mid-hook spec per loop; the number filled, or
// spam_loop_capacity + 1 when one could not be registered.
std::size_t spam_loop_specs(unsigned char* base, const SpamGuardLayout& layout, MidHookSpec* out) noexcept;

// The ethics repair (the first operation): its routines and sites hold their reviewed bytes.
bool ethics_repair_routines_match(const unsigned char* base, const EthicsRepairLayout& layout) noexcept;
// Its declaration, reading the cap through `cap` (the define's global in the game).
SpamOperation ethics_repair_operation(const EthicsRepairLayout& layout, const std::int32_t* cap) noexcept;
}
