#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature logistics_class_cache (bit 2^43), the second agent, fleet row 7 (research/Fleet Performance.md).
//
// Task 114, the economy graph's parallel pass over fleets, asks the engine's logistics class routine (build
// `class_routine`) once per fleet which LOGISTIC_FLEET_UPKEEP_* factor its ships pay. After a docked test on the fleet
// itself, the answer depends only on two countries: the owner of the system the fleet is in and the fleet's owner (a
// virtual test on the first, then up to three relation calls). The pass reads the world and writes only its output,
// so within one run of the pass that answer is fixed for each pair.
//
// The hook keeps it per thread, per run, for calls that return into the pass's own call site (build `site`). It still
// makes the docked test and the two owner lookups for every fleet, exactly as the engine does, and returns the docked
// factor itself for a docked fleet. For any other fleet, the first fleet of a pair on a thread in a run calls the
// engine's routine and its answer is kept; later fleets of that pair skip the system owner's test and the relation
// calls. Every other caller of the routine, the pass's own serial path for small counts included, gets the engine's
// routine.
//
// A run is one entry of the pass's driver (build `driver`), which is hooked: each entry starts a new generation, and
// an answer kept in an older generation is never used. Exact: the result equals the engine's for every fleet.
namespace smt {
// True when the class routine, the kernel and the driver hold exactly their reviewed bytes, and `site` follows a
// 5-byte call to the class routine inside the kernel.
bool logistics_cache_routines_match(const unsigned char* base, const LogisticsCacheLayout& layout) noexcept;
// Binds the hooks to the running image.
void configure_logistics_cache(const unsigned char* base, const WeeklyAiLayout& weekly, const LogisticsCacheLayout& layout) noexcept;

// The class routine: (fleet, out) -> out, which holds one define value.
using LogisticsClassRoutine = std::uint64_t* (*)(void* fleet, std::uint64_t* out);
extern LogisticsClassRoutine original_logistics_class;
std::uint64_t* logistics_class_entry(void* fleet, std::uint64_t* out);

// What one thread's calls did since its counters were last read (for the tests): answers served from the cache,
// answers the engine computed and the cache kept, docked fleets, and calls from other sites.
struct LogisticsCounts { std::uint64_t hits, misses, docked, passed; };
LogisticsCounts logistics_thread_counts() noexcept;
std::uint64_t logistics_generation() noexcept;
// The cache slot of a (system owner, fleet owner) pair; the tests use it to make two pairs share a slot.
std::size_t logistics_slot(const void* system_owner, const void* fleet_owner) noexcept;
}

extern "C" {
// The driver's trampoline (MinHook writes it) and its naked entry, which starts a generation and jumps on with every
// register and the stack untouched.
extern void* smt_logistics_original_driver;
void smt_logistics_driver_entry();
}
