#include "task_context.hpp"
#include "feature_activity.hpp"
#include <intrin.h>

namespace smt {
TaskContextGetter original_task_context=nullptr;
TaskContextLayout task_context_layout{};

// The activity summary (feature_activity.hpp): slot 0 is the detour, watched by extension.cpp; slot 1 counts the calls
// the slot could not answer, which go to the engine's getter. The answered calls are not counted: they are the hot path.
ActivityCounter task_context_activity{"task_context", task_context,
                                      {{activity_in_place, "detour live"},
                                       {activity_declined, "left to the engine's getter (slot not set)"}}};
namespace {
void* counted_original(void* manager) {
    task_context_activity.add(1);
    return original_task_context(manager);
}
}

void* task_context_entry(void* manager) {
    // Matches the verified GS:[0x58] -> TLS vector -> slot 0 sequence exactly.
    // This function must not be invoked in an unsupported host process.
    const auto* vector=reinterpret_cast<const std::byte*>(__readgsqword(0x58));
    const void* tls;
    std::memcpy(&tls,vector,sizeof(tls));
    return task_context_with_tls(manager,tls,&counted_original,task_context_layout);
}
}
