#include "fleet_trace.hpp"
#include "build_guard.hpp"
#include "MinHook.h"
#include <array>
#include <utility>

namespace smt {
namespace {
// Written once by queue_fleet_trace_hooks, before MH_ApplyQueued enables any hook; read-only afterwards.
TraceBuffer* observed_buffer = nullptr;
ObservedTask trampolines[fleet_trace_capacity]{};
std::uint32_t task_ids[fleet_trace_capacity]{};

template <std::size_t Index> void observer(void* argument) {
    observe_task(*observed_buffer, task_ids[Index], trampolines[Index], argument);
}
template <std::size_t... Index> constexpr auto make_observers(std::index_sequence<Index...>) {
    return std::array<ObservedTask, sizeof...(Index)>{&observer<Index>...};
}
constexpr auto observers = make_observers(std::make_index_sequence<fleet_trace_capacity>{});
}

bool fleet_kernels_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    if (!build.fleet_trace_count || build.fleet_trace_count > fleet_trace_capacity) return false;
    for (std::size_t i = 0; i < build.fleet_trace_count; ++i) {
        const auto& target = build.fleet_traces[i];
        if (!target.size || !expected_code(base + target.rva, target.size, target.sha256)) return false;
    }
    return true;
}

bool queue_fleet_trace_hooks(unsigned char* base, const BuildAdapter& build, TraceBuffer& buffer) noexcept {
    if (!build.fleet_trace_count || build.fleet_trace_count > fleet_trace_capacity) return false;
    observed_buffer = &buffer;
    for (std::size_t i = 0; i < build.fleet_trace_count; ++i) {
        const auto& target = build.fleet_traces[i];
        task_ids[i] = target.id;
        void* kernel = base + target.rva;
        if (MH_CreateHook(kernel, reinterpret_cast<void*>(observers[i]), reinterpret_cast<void**>(&trampolines[i])) != MH_OK ||
            MH_QueueEnableHook(kernel) != MH_OK)
            return false;
    }
    return true;
}

ObservedTask fleet_trace_trampoline(std::size_t index) noexcept {
    return index < fleet_trace_capacity ? trampolines[index] : nullptr;
}
}
