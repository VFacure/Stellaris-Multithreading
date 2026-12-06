#pragma once
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include <cstddef>
#include <cstdint>

// Feature isqrt_exact (second mask word, bit 33; research/Exact Square Root.md): the engine's inlined integer square
// roots, each a Newton loop from n/2 with a 64-bit idiv per step, become a hardware square root with an exact integer
// correction, then the loop's own last iteration, replayed once.
//
// Why it is exact. For n >= 2 the loop's Newton steps from n/2 decrease until the first step that does not, and that
// last step starts from s = floor(sqrt(n)). The thunk computes s, puts it in the loop's iterate register, runs the loop
// body's own bytes once (copied from the game after the routine's hash check) and jumps to the loop's exit. So every
// general register and every flag ends exactly as the loop leaves them; n <= 1 never reaches the loop (its guard skips
// it). The thunk uses only rax and rdx before the replay, which the body writes anyway, and the low half of xmm0, which
// it puts back (pinsrq: SSE4.1). It touches no memory and moves no stack pointer.
//
// tools/isqrt_sites.py finds every loop by its exact shape on both builds (62 in 45 routines) and proves each site:
// the guard, the start value, the body, its registers and that no branch lands inside the 6 bytes the jump covers.
namespace smt {
// True when every site's routine holds its reviewed bytes beneath this DLL's own patches (features that install first
// may write inside it), none of them lies in the bytes a thunk copies (the loop to its exit), and each site's body ends
// in `jl loop` at loop + body_length.
bool isqrt_sites_match(const unsigned char* base, const IsqrtLayout& layout) noexcept;
// Writes one thunk per site into executable memory within 2 GB of the image and fills `out` with each site's before and
// after images (`jmp rel32 thunk ; nop` over the loop's first 6 bytes). Nothing in the engine changes yet. Returns the
// number of patches, 0 on any failure (no memory in reach, a site that does not match).
std::size_t prepare_isqrt_patches(const unsigned char* base, const IsqrtLayout& layout, LivePatch* out, std::size_t capacity) noexcept;
// The thunk for one site at `thunk` (absolute), from the body bytes at `body` (the game's), exiting to `exit`. Returns
// its length; `out` needs isqrt_thunk_max bytes. Exposed for the tests.
inline constexpr std::size_t isqrt_thunk_max = 160;
std::size_t build_isqrt_thunk(unsigned char* out, std::uintptr_t thunk, const unsigned char* body, std::size_t body_length,
                              std::uint8_t n, std::uint8_t x, std::uintptr_t exit) noexcept;
// True when the processor has SSE4.1 (pinsrq); without it the feature stays off.
bool isqrt_cpu_supported() noexcept;
}
