#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "build_adapter.hpp"
#include "feature_activity.hpp"

namespace smt {
using ModifierScratchGetter=void*(*)(void* descriptor);

// Reuse only an entry the original getter would already accept. Tokens are
// opaque 64-bit engine values, not project-owned generations or object IDs.
// A matching entry whose value is null is still a hit and must return null.
// The layout comes from the build adapter of one exact executable.
inline bool cached_modifier_scratch(const void* tls,const void* descriptor,const ModifierScratchLayout& layout,
                                    void*& value) noexcept {
    const auto* thread=static_cast<const std::byte*>(tls);
    const auto* request=static_cast<const std::byte*>(descriptor);
    std::uint32_t flags,index;
    std::memcpy(&flags,thread+layout.flags_offset,4);
    if(!(flags&1u))return false;
    std::memcpy(&index,request+16,4);
    if(index>=layout.inline_count)return false;
    const auto* entry=thread+layout.entries_offset+std::size_t(index)*16;
    std::uint64_t expected,actual;
    std::memcpy(&expected,request+8,8);std::memcpy(&actual,entry,8);
    if(actual!=expected)return false;
    std::memcpy(&value,entry+8,sizeof(value));return true;
}
// Written before hook activation and never changed while workers can enter.
extern ModifierScratchGetter original_modifier_scratch;
extern ModifierScratchLayout modifier_scratch_layout;
void* modifier_scratch_entry(void* descriptor);
// Its activity counter (feature_activity.hpp); extension.cpp watches its detour.
extern ActivityCounter modifier_scratch_activity;
}
