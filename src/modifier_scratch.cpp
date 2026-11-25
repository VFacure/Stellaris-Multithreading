#include "modifier_scratch.hpp"
#include <intrin.h>

namespace smt {
ModifierScratchGetter original_modifier_scratch=nullptr;
ModifierScratchLayout modifier_scratch_layout{};
void* modifier_scratch_entry(void* descriptor) {
    // Verified executable uses the same TLS-vector slot as its original getter.
    const auto* vector=reinterpret_cast<const std::byte*>(__readgsqword(0x58));
    const void* tls;std::memcpy(&tls,vector,sizeof(tls));
    void* cached;
    if(cached_modifier_scratch(tls,descriptor,modifier_scratch_layout,cached))return cached;
    return original_modifier_scratch(descriptor);
}
}
