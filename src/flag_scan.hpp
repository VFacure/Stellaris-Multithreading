#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Two features on the engine's flag container (Caspar; adopted from stellaris-perf by Yidhar, MIT: flag_simd and
// flag_expiry_skip). A flag container keeps its flag ids, 16 bits each, in an unordered array, with one entry of days
// left per flag: a number above -1 for a timed flag.
//
// Feature flag_simd. A `has_*_flag` trigger scans the whole id array, one id per step, and a miss reads every id.
// The hook answers the same question, "is the id among the first `count` ids", eight ids per step with SSE2. It
// reads nothing at or past `count`. A trigger whose flag is dynamic (its name is built when it is evaluated) runs
// the engine's routine.
//
// Feature flag_expiry_skip. Once a day the engine walks every flag container to count its timed flags down. A
// container with no timed flag is only read. The hook looks for a timed flag four entries per step, and calls the
// engine's routine only when it finds one. A container with fewer entries than `flag_expiry_min_count` goes straight
// to the engine: its walk is shorter than the test.
//
// Hooks: the trigger's evaluator and the container's daily update.
namespace smt {
// Containers smaller than this are left to the engine's daily update.
constexpr std::int32_t flag_expiry_min_count = 16;

// True when the routine the feature hooks has its reviewed bytes.
bool flag_simd_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept;
bool flag_expiry_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept;
// Gives the hooks the reviewed field offsets. Call once, before either hook is enabled.
void configure_flag_scan(const FlagScanLayout& layout) noexcept;

using HasFlag = bool (*)(const void* trigger, void* scope);
using UpdateFlags = void (*)(void* flags);
extern HasFlag original_has_flag;
extern UpdateFlags original_update_flags;
bool has_flag_entry(const void* trigger, void* scope);
void update_flags_entry(void* flags);

// True when `id` is among ids[0..count). Reads nothing at or past `count`.
bool flag_ids_contain(const std::uint16_t* ids, std::int32_t count, std::uint16_t id) noexcept;
// True when one of days[0..count) is above -1. Reads nothing at or past `count`.
bool flag_days_any_timed(const std::int32_t* days, std::int32_t count) noexcept;

// What the hooks did since start-up: every thread's counts added in batches, plus the calling thread's own remainder.
struct FlagScanCounts {
    std::uint64_t answered;  // has-flag evaluations answered by the hook
    std::uint64_t dynamic;   // has-flag evaluations passed to the engine: a dynamic flag, or no container
    std::uint64_t skipped;   // daily updates not made: no timed flag in the container
    std::uint64_t updated;   // daily updates passed to the engine
};
FlagScanCounts flag_scan_counts() noexcept;
}
