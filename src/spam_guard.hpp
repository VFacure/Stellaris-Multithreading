#pragma once
#include "build_adapter.hpp"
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

// The ethics repair (the first operation): its routines and sites hold their reviewed bytes.
bool ethics_repair_routines_match(const unsigned char* base, const EthicsRepairLayout& layout) noexcept;
// Its declaration, reading the cap through `cap` (the define's global in the game).
SpamOperation ethics_repair_operation(const EthicsRepairLayout& layout, const std::int32_t* cap) noexcept;
}
