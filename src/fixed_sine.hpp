#pragma once
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include <cstddef>
#include <cstdint>

// Feature fixed_sine (second mask word, bit 7): the engine's fixed-point sine series without its divisions.
//
// The engine's sine and cosine reduce the angle to [0, pi/2] and call one routine, the series (4.6.1 0x1d03ec0, 4.6.0
// 0x1cfc7c0, the same bytes), from 18 places: strike craft movement, ship movement and others. In fixed point (1e5 = 1)
// it sums three terms, x - x^3/3! + x^5/5!: each is the current power divided by its factorial with a 64-bit idiv (by 1,
// 6 and 120), and after each the routine raises the power by x^2 with a pair of fixed-point products (a third pair,
// after the last term, is not used). A 64-bit idiv costs 40 to 90 cycles on the processors of the Skylake family; on
// bench run M the instruction after it was the hottest point of the strike craft pass on the worker threads.
//
// The feature writes the routine's body again (fixed_sine_length bytes from fixed_sine_offset), keeping its prologue and
// epilogue, so its unwind data still describes it:
// - the terms divide by the constants 6 and 120 with a multiplication by their reciprocal, truncating toward zero as
//   idiv does, for every 64-bit power; the first term is the power itself;
// - the pair of products is the routine's own bytes, run three times as in the engine, and the counter ends at zero as
//   the engine's does. At the return every register and flag therefore holds what the engine's routine leaves, rax and
//   *out included, and the routine writes no other memory: no caller can tell the two apart.
// tools/fixed_sine.py proves the routine on both builds (its hash, its unwind data, the pair it copies, no branch or data
// naming its body); tests/fixed_sine_test.cpp runs the engine's routine and the rewrite on the same inputs and compares
// every general register and flag after the return.
namespace smt {
// The body written over the routine's from fixed_sine_offset (exposed for the tests).
extern const std::uint8_t fixed_sine_code[fixed_sine_length];
// True when the series routine holds its reviewed bytes beneath this DLL's own patches (whatever order the features
// install in), and the body this feature writes holds none of them.
bool fixed_sine_matches(const unsigned char* base, const FixedSineLayout& layout) noexcept;
// The body's before and after images, for apply_live_patches; false when the routine does not match. Keeps the patch for
// the activity line (in place or not).
bool prepare_fixed_sine(unsigned char* base, const FixedSineLayout& layout, LivePatch& out) noexcept;
}
