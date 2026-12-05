#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature flag_simd, on the engine's flag container (adopted from stellaris-perf by Yidhar, MIT: flag_simd). A flag
// container keeps its flag ids, 16 bits each, in an unordered array.
//
// A `has_*_flag` trigger scans the whole id array, one id per step, and a miss reads every id.
// The hook answers the same question, "is the id among the first `count` ids", eight ids per step with SSE2. It
// reads nothing at or past `count`. A trigger whose flag is dynamic (its name is built when it is evaluated) runs
// the engine's routine.
//
// Hook: the trigger's evaluator.
namespace smt {
// True when the routine the feature hooks has its reviewed bytes.
bool flag_simd_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept;
// Gives the hook the reviewed field offsets. Call once, before the hook is enabled.
void configure_flag_scan(const FlagScanLayout& layout) noexcept;

using HasFlag = bool (*)(const void* trigger, void* scope);
extern HasFlag original_has_flag;
bool has_flag_entry(const void* trigger, void* scope);

// True when `id` is among ids[0..count). Reads nothing at or past `count`.
bool flag_ids_contain(const std::uint16_t* ids, std::int32_t count, std::uint16_t id) noexcept;

// What the hook did since start-up: every thread's counts added in batches, plus the calling thread's own remainder.
struct FlagScanCounts {
    std::uint64_t answered;  // has-flag evaluations answered by the hook
    std::uint64_t dynamic;   // has-flag evaluations passed to the engine: a dynamic flag, or no container
};
FlagScanCounts flag_scan_counts() noexcept;
}
