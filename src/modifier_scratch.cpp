#include "modifier_scratch.hpp"
#include "feature_activity.hpp"
#include <intrin.h>

namespace smt {
ModifierScratchGetter original_modifier_scratch=nullptr;
ModifierScratchLayout modifier_scratch_layout{};
// The activity summary (feature_activity.hpp): slot 0 is the detour, watched by extension.cpp; slot 1 counts the
// lookups the inline entries could not answer. The answered lookups are not counted: they are the hot path.
ActivityCounter modifier_scratch_activity{"modifier_scratch", modifier_scratch,
                                          {{activity_in_place, "detour live"},
                                           {activity_declined, "left to the engine's getter (no inline entry)"}}};
void* modifier_scratch_entry(void* descriptor) {
    // Verified executable uses the same TLS-vector slot as its original getter.
    const auto* vector=reinterpret_cast<const std::byte*>(__readgsqword(0x58));
    const void* tls;std::memcpy(&tls,vector,sizeof(tls));
    void* cached;
    if(cached_modifier_scratch(tls,descriptor,modifier_scratch_layout,cached))return cached;
    modifier_scratch_activity.add(1);
    return original_modifier_scratch(descriptor);
}
}
