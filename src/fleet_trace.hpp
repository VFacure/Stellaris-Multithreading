#pragma once
#include "build_adapter.hpp"
#include "task_trace.hpp"
#include <cstddef>
#include <cstdint>

// Feature fleet_trace (bit 2048): time every worker span of the engine's fleet and ship parallel-for kernels (ship
// daily and monthly updates, movement, auras, modifiers, upkeep, fleet order pathfinding), so a profile shows what
// fleets cost. It observes only: each hook calls the original kernel once with its one argument and records the span
// in the same exported buffer as feature task_trace (SMT_TraceData), under task ids 101 and up.
//
// The kernels and their ids come from the reviewed manifest (research/builds/<id>/manifest.json, "fleet_trace").
namespace smt {
// Upper bound on fleet trace targets one build may list; the generator enforces it.
constexpr std::size_t fleet_trace_capacity = 16;
constexpr std::uint32_t fleet_trace_first_id = 101;

// True when every listed kernel holds exactly its reviewed bytes. Nothing is hooked unless this holds.
bool fleet_kernels_match(const unsigned char* base, const BuildAdapter& build) noexcept;

// Creates and queues one MinHook hook per kernel, observing into `buffer`. MH_Initialize must have run; the caller
// applies the queue. False on any MinHook error (the caller treats the process as unqualified).
bool queue_fleet_trace_hooks(unsigned char* base, const BuildAdapter& build, TraceBuffer& buffer) noexcept;

// The original kernel behind the hook of target `index`, for tests. Null before queue_fleet_trace_hooks.
ObservedTask fleet_trace_trampoline(std::size_t index) noexcept;
}
