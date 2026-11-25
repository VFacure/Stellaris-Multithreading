#pragma once
#include <cstdint>

namespace smt {
constexpr std::uint32_t api_magic = 0x534d5431;
enum Feature : std::uint32_t { byte_compare = 1, string_equal = 2, economic_batch = 4, task_context = 8, task_trace = 16, modifier_scratch = 32, resource_scale = 64 };
constexpr std::uint32_t all_features=byte_compare|string_equal|economic_batch|task_context|task_trace|modifier_scratch|resource_scale;
enum Status : std::uint32_t {
    ok=0, invalid_config=1, unsupported_build=2, modified_code=3,
    hook_error=4, already_initialized=5, system_error=6,
    // The executable is supported, but a requested feature is not qualified for it. Nothing is hooked.
    unavailable_feature=7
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
