#pragma once
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include <cstddef>
#include <cstdint>

// Feature strike_angle_wrap (second mask word, bit 63): the strike craft movement pass's angle wrap, in closed form.
//
// Every micro update the strike craft manager runs one engine parallel pass over its craft (the per-craft body, 4.6.1
// 0x91b360), and the main thread waits for it. The body opens by taking the angle from a craft's heading to the
// direction it turns to, and wraps it into [-B, B] in fixed point (B = 314200, pi) with two loops that subtract or add
// the period P once per turn (P = 628400, 2 pi, a constant the engine stores once at start-up). A craft's heading is
// not kept wrapped, so on a late-game save the loops turn many times: on bench run M they were a third of the pass's
// work on the worker threads.
//
// The feature writes the loops' result over their 70 bytes in closed form, with one multiplication for the number of
// turns:
//   |x| > B, |x| - B - 1 = qP + r:  the loops leave x - (q + 1)P for x > B, and x + (q + 1)P for x < -B
//   otherwise:                      x
// That is exact for every 64-bit x when 0 < P <= 2B + 1; with a larger P the add loop could undo part of the
// subtract loop. The engine's P is 2B: the global the loops read has one writer in the code, a start-up initializer
// storing 628400, so the replacement holds P as a constant and divides by it with a multiplication by its reciprocal,
// where a 64-bit division would cost 40 to 90 cycles on the processors of the Skylake family. It leaves the result in
// rax and r10, as the loops do. It also writes rdx and the flags, which the next instructions write before they read
// either. It reads no memory and not r8, writes none, and moves no stack pointer. tools/strike_angle_wrap.py proves the
// site on both builds (its bytes, no branch landing inside it, the period's one writer, the registers after it);
// tests/strike_angle_wrap_test.cpp runs the engine's own loop bytes and the replacement on the same inputs and requires
// the same rax and r10.
namespace smt {
// The replacement written over the loops (exposed for the tests).
extern const std::uint8_t strike_angle_wrap_code[strike_angle_wrap_length];
// True when the per-craft body holds its reviewed bytes beneath this DLL's own patches (the square root's jump in it,
// isqrt_exact) and the site its reviewed original bytes.
bool strike_angle_wrap_matches(const unsigned char* base, const StrikeAngleWrapLayout& layout) noexcept;
// The site's before and after images, for apply_live_patches; false when the site does not match. Keeps the patch for
// the activity line (in place or not).
bool prepare_strike_angle_wrap(unsigned char* base, const StrikeAngleWrapLayout& layout, LivePatch& out) noexcept;
}
