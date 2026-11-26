#pragma once
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include <cstddef>
#include <cstdint>

// Numeric fixes (Melchior, M-59; backlog P4, the numeric group). Adopted from stellaris-engine-fixes by Anodarai (MIT,
// https://github.com/Anodarai/stellaris-engine-fixes: resource_amount_rounding) and re-implemented on the reviewed
// 4.6.0 sites (tools/numeric_fixes.py). They are correctness fixes at extreme values, not speed-ups, and are adopted
// only where they cost nothing.
//
// - Feature2::numeric_resource_amount: CEconomyCountryModule::AddResource keeps the whole-unit amount in 64 bits on
//   both of its branches instead of narrowing it to int32, so an amount above 2,147,483,647 units no longer wraps.
//   Two same-length in-place patches (`cdqe` -> NOP, `movsxd rax,edx` -> `mov rax,rdx`): nothing moves, nothing is
//   called, and the patched code runs as fast as the original.
namespace smt {
// True when the routine holding the requested features' patches holds its reviewed bytes and each site its original
// bytes. `features2` is the second mask word.
bool numeric_fixes_match(const unsigned char* base, const NumericFixesLayout& layout, std::uint64_t features2) noexcept;
// The in-place patches of the requested features, as live patches at absolute addresses, in `out` (room for 2); their
// count. Write them with apply_live_patches (code_patch.hpp), which suspends the other threads.
std::size_t numeric_fix_patches(unsigned char* base, const NumericFixesLayout& layout, std::uint64_t features2, LivePatch* out) noexcept;
}
