#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "build_adapter.hpp"
#include "feature_activity.hpp"

namespace smt {
// Private ABI: slot zero and the layout offsets come from the build adapter of
// one exact executable. They are not portable Windows TLS API contracts.
using TaskContextGetter=void*(*)(void* manager);

// The caller supplies this thread's current engine TLS block on every call.
// Never cache a returned pointer: registration or other engine work can replace
// the slot. Leave all initialization, allocation and registration to vanilla.
inline void* task_context_with_tls(void* manager,const void* tls,TaskContextGetter original,
                                   const TaskContextLayout& layout) {
    const auto* bytes=static_cast<const std::byte*>(tls);
    std::uint32_t flags;
    std::memcpy(&flags,bytes+layout.flags_offset,sizeof(flags));
    if(flags&1u) {
        void* context;
        std::memcpy(&context,bytes+layout.pointer_offset,sizeof(context));
        if(context)return context;
    }
    return original(manager);
}

// Written before hook activation and never changed while workers can enter.
extern TaskContextGetter original_task_context;
extern TaskContextLayout task_context_layout;
void* task_context_entry(void* manager);
// Its activity counter (feature_activity.hpp); extension.cpp watches its detour.
extern ActivityCounter task_context_activity;
}
