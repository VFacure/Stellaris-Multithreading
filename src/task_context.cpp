#include "task_context.hpp"
#include <intrin.h>

namespace smt {
TaskContextGetter original_task_context=nullptr;
TaskContextLayout task_context_layout{};

void* task_context_entry(void* manager) {
    // Matches the verified GS:[0x58] -> TLS vector -> slot 0 sequence exactly.
    // This function must not be invoked in an unsupported host process.
    const auto* vector=reinterpret_cast<const std::byte*>(__readgsqword(0x58));
    const void* tls;
    std::memcpy(&tls,vector,sizeof(tls));
    return task_context_with_tls(manager,tls,original_task_context,task_context_layout);
}
}
