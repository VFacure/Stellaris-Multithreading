#pragma once
#include <cstdint>

namespace smt {
constexpr std::uint32_t api_magic = 0x534d5431;
enum Feature : std::uint32_t { byte_compare = 1, string_equal = 2, economic_batch = 4, task_context = 8, task_trace = 16, modifier_scratch = 32, resource_scale = 64,
    // Melchior range (32768-262144). Engine defines tuned in memory over their vanilla values (define_tuning.hpp).
    define_tuning = 32768,
    // Balthazar range (2048-16384). Worker spans of the fleet and ship kernels, observed only (fleet_trace.hpp).
    fleet_trace = 2048 };
constexpr std::uint32_t all_features=byte_compare|string_equal|economic_batch|task_context|task_trace|modifier_scratch|resource_scale|define_tuning|fleet_trace;
enum Status : std::uint32_t {
    ok=0, invalid_config=1, unsupported_build=2, modified_code=3,
    hook_error=4, already_initialized=5, system_error=6,
    // The executable is supported, but a requested feature is not qualified for it. Nothing is hooked.
    unavailable_feature=7,
    // The game is in a multiplayer session (the engine's own is_multiplayer reads true). Nothing is hooked: the mod
    // is single-player only. Parallel features also re-check this before every split, so a session that becomes
    // multiplayer later runs the original code (parallel_guard.hpp).
    multiplayer_session=8
};
struct StartConfig {
    std::uint32_t magic=api_magic;
    std::uint32_t size=sizeof(StartConfig);
    std::uint32_t features=0;
    std::uint32_t economic_maximum_chunk=0;
};
static_assert(sizeof(StartConfig)==16);
// Supported executables and their features live in the generated build adapters (build_adapter.hpp).
}
