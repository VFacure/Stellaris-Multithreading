#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// Feature job_values (second mask word, bit 14): the job values the AI's construction-currency guard asks for, computed
// on the worker pool (offload.hpp, shape 1; research/Offload Framework.md, *The construction-currency guard*).
//
// When an AI empire plans (the planner's third stage), its interior minister runs a guard on its main construction
// currency (the define AI_MAIN_CONSTRUCTION_CURRENCY; AI_DEATH_SPIRAL_MONTHS_OF_COVER and
// AI_MAIN_CONSTRUCTION_CURRENCY_* set its target). Short of the target with too little income it walks every planet
// of the country and every job of each planet and asks that job's value: the job routine's two resource tables
// (what one job produces and what it costs, with the planet's and the country's triggered modifiers) and its three
// counters, added into a zeroed record on the guard's frame. A job that costs the currency gets a command queued that
// lowers it. With enough stock it walks again, over the planets whose jobs were lowered, and queues the commands that
// raise them back. The job value is the guard's cost, it is asked once per job of a large empire, and the guard runs
// inside the country's AI update: on the engine's workers, or on the main thread when it takes the AI dispatcher's
// items. A large empire's weekly planning is the AI phase's long item, and this guard is the largest part of it on
// the canon save.
//
// This feature computes every job's value on the worker pool right before each of the guard's two loops, and the
// loops' calls take them from that pass:
//   fork     (before each loop, a mid-routine run)  one offloaded pass: each job's value record, in the loop's order
//                                                   (the loop's own planet checks, made on the guard's thread)
//   serve    (the two loops' calls of the job       a call for a job at or after the pass's next one (same type and
//             routine, redirected)                  planet), with the pass's country, the planet's scope and the guard's
//                                                   multiplier, takes that job's record
// The checks of the currency, the commands and their queue stay the engine's, on the guard's thread, in its order.
//
// What keeps a pass valid: the guard's thread waits in the fork while the workers run, and between the fork and the
// loop's last call it runs only the loop: the registries' lookups, the planets' checks, the command check (which reads)
// and the queue of the AI's commands (which runs after the AI phase). The job routine reads none of what those write.
// The job routine gets the job's type, the multiplier, the country, the planet and the planet's scope, nothing of the
// job itself, so its record is a function of those and of the state it reads. A served call takes the first job at or
// after the pass's next one with its type and planet: both loops leave a planet at its first queued command, so the
// engine asks an ordered part of the pass's jobs, and the jobs it leaves are passed over (computed, not used). The fork
// starts a new pass on every entry of a loop, and the loops are entered only through the forks (tools/job_values.py
// proves both).
//
// What keeps the workers' evaluation to reads: a pass is forked only inside a country's AI update (the window of the
// country-update hook, ai_weight_cache.hpp), where the AI only queues its actions; never with the script profiler's
// flag set (the job routine's profiler path writes the profiler's globals). The workers run outside every update, so
// the AI-update caches answer nothing there; on the guard's thread, which takes items of the pass too and runs the
// serial side of checked passes, the caches are suspended while it computes (AiCacheSuspend), so both sides evaluate
// the same way. Each worker builds the record's two tables with the engine's own constructor and frees them as the
// guard does.
//
// The checks: the framework computes checked passes both ways and compares; on engine-checked passes (the first
// job_check_first, then one in job_check_every) nothing is served and each of the engine's records is compared with
// the pass's. A difference ends the feature for the session with a log line that names the job, the planet, the field,
// both values and the engine's again with the AI caches suspended, so the line tells a cache from a thread.
namespace smt {
// The guard's frame and the objects it walks (tools/job_values.py pins every line these were read from).
namespace job_values_shape {
constexpr std::size_t frame_country = 0x60;                 // [rbp + 0x60]: the country the job routine is asked for
constexpr std::size_t country_planets = 0x2b40, country_planet_count = 0x2b4c;   // the planets' ids and their count
constexpr std::size_t planet_valid = 0x8;                   // an object whose vtable slot 1 answers "valid"
constexpr std::size_t planet_id = 0x10;                     // a planet's id (the registry's check)
constexpr std::size_t planet_populated = 0x2c;              // a planet the loops pass over when this dword is zero
constexpr std::size_t planet_jobs = 0x38, planet_job_count = 0x44;               // the jobs' ids and their count
constexpr std::size_t planet_scope = 0x170;                 // the scope the job routine gets (fifth argument)
constexpr std::size_t job_id = 0x10, job_type = 0x18;       // a job's id (the registry's check) and its type
constexpr std::size_t type_key = 0x20;                      // a job type's key: a string (data or inline text)
constexpr std::size_t registry_entries = 0x18, registry_count = 0x20;   // a registry: 16-byte entries, the object at +8
constexpr std::uint32_t id_mask = 0xffffff;                 // an id's index into its registry
constexpr std::int64_t multiplier = 100000;                 // the guard asks each job at 1.0 (second argument)
constexpr std::size_t resource_count = 0x64;                // [resource database + 0x64]: the tables' length
// The record (sixth argument): three counters, two tables, a counter and a flag byte; the guard zeroes it.
constexpr std::size_t out_first = 0x0, out_second = 0x8, out_third = 0x10, out_table1 = 0x18, out_table2 = 0x38,
                      out_fourth = 0x58, out_flag = 0x60, out_size = 0x68;
// A table: a pointer to its header; the header holds the data, its capacity and length (dwords), and the allocator
// whose vtable slot 2 frees the data.
constexpr std::size_t header_data = 0x0, header_capacity = 0x8, header_length = 0xc, header_allocator = 0x10;
constexpr std::size_t free_slot = 0x10;
constexpr std::int32_t planet_limit = 1 << 16, job_limit = 1 << 12, resource_limit = 1 << 12;
}
constexpr std::uint32_t job_check_first = 256, job_check_every = 32;
constexpr std::size_t job_minimum = 32;     // fewer jobs are not worth a fork
constexpr std::size_t job_chunk = 8;        // jobs a worker claims at once

// True when the guard, the job routine, the table constructor and the reduced-slots routine hold their reviewed bytes,
// the two forks' runs their reviewed original bytes, and the two call sites their calls.
bool job_values_routines_match(const unsigned char* base, const JobValuesLayout& layout) noexcept;
// Arms the feature; call once before the runs and the calls are written.
void configure_job_values(unsigned char* base, const JobValuesLayout& layout) noexcept;
// The two forks' mid-routine runs, for prepare_mid_hooks.
constexpr std::size_t job_values_runs = 2;
std::size_t job_values_specs(unsigned char* base, const JobValuesLayout& layout,
                             MidHookSpec (&specs)[job_values_runs]) noexcept;
// The two redirected calls, for apply_call_redirects. 0 when a site does not hold its call.
constexpr std::size_t job_values_sites = 2;
std::size_t prepare_job_values(unsigned char* base, const JobValuesLayout& layout,
                               CallRedirect (&out)[job_values_sites]) noexcept;

// The redirected call: the engine's own signature (type, multiplier, country, planet, scope, record).
void* job_value_entry(const void* type, std::int64_t multiplier, const void* country, const void* planet,
                      const void* scope, unsigned char* record);

// Since start-up (the activity line, the 30-day line and the tests).
struct JobValuesTotals {
    std::uint64_t loops = 0;            // loops seen at the forks
    std::uint64_t passes = 0;           // passes the workers computed
    std::uint64_t jobs = 0;             // jobs valued on the workers
    std::uint64_t largest = 0;          // the most jobs in one pass
    std::uint64_t served = 0;           // the engine's calls answered from a pass
    std::uint64_t engine_checked = 0;   // the engine's calls on engine-checked passes, equal to the pass's
    std::uint64_t outside_update = 0;   // loops outside a country's AI update: the engine's
    std::uint64_t declined = 0;         // loops left to the engine: the profiler on, too few jobs, or the framework
                                        // handed the pass back
    std::uint64_t passed_over = 0;      // jobs of a pass the loop left (a planet left at its first command)
    std::uint64_t no_entry = 0;         // calls during a pass with no job ahead of the same type and planet (the pass
                                        // ends)
    std::uint64_t mismatches = 0;       // the engine's record differed from the pass's (the feature ends)
};
JobValuesTotals job_values_totals() noexcept;
// Writes the line for the last `days` game days: the loops, the passes, the jobs valued on the workers, the guard
// threads' time in the passes a game day, what was served and checked, and the mismatches.
void job_values_report(std::uint32_t days) noexcept;
// Whether the feature still serves (false once a check failed or the framework stepped it aside).
bool job_values_active() noexcept;
// For tests: the checks' schedule starts over and the site is active again.
void reset_job_values_for_tests(std::uint32_t check_first, std::uint32_t check_every) noexcept;
}
