#pragma once
#include <cstddef>
#include <cstdint>

namespace smt {
// Address and fingerprint per build are in the build adapter (resource_scale).
using ResourceScale=void(*)(void* destination,const void* factors);

// Each argument points to a descriptor pointer. Descriptor +0 is its element
// pointer; destination descriptor +12 is the signed element count. The native
// routine does not consult the factor count. Pointers must remain valid for the
// accesses the original performs; this is not a general container API.
void scale_resources(void* destination,const void* factors) noexcept;
}
