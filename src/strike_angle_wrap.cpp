#include "strike_angle_wrap.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <cstring>

namespace smt {
// research/private/b80/wrap.s, assembled. y / P is (y M) >> 83 with M = ceil(2^83 / P), exact for every y below 2^63
// since M P - 2^83 < 2^20; it takes a few cycles where a 64-bit idiv takes 40 to 90 on the processors of the
// Skylake family. The last four bytes are one NOP, so the code falls through to the instruction after the loops.
// Why q + 1 turns: for x > B the subtract loop runs until x - kP <= B, that is k = ceil((x - B) / P) times, and with
// y = x - B - 1 that is floor(y / P) + 1; the add loop mirrors it for x < -B, which is why the code works on |x| and puts
// the sign back. |x| of the lowest x is 2^63, unsigned, and y stays below 2^63, inside M's exact range.
// A porter re-checks on a new build (tools/strike_angle_wrap.py does each): the site's 70 bytes are still the two loops,
// the period's global still has one writer storing 628400 (B and P are constants here), and the registers after the
// site are still read as described in strike_angle_wrap.hpp (rax and r10 the result, rdx and the flags written first).
const std::uint8_t strike_angle_wrap_code[strike_angle_wrap_length] = {
    0x49, 0x89, 0xc2,                          // mov r10, rax                   x
    0x48, 0x99,                                // cqo
    0x48, 0x31, 0xd0,                          // xor rax, rdx
    0x48, 0x29, 0xd0,                          // sub rax, rdx                   |x| (2^63 for the lowest x)
    0x48, 0x3d, 0x58, 0xcb, 0x04, 0x00,        // cmp rax, 0x4cb58
    0x76, 0x2c,                                // jbe done                       |x| <= B, unsigned: x as it is
    0x48, 0x2d, 0x59, 0xcb, 0x04, 0x00,        // sub rax, 0x4cb59               y = |x| - B - 1
    0x48, 0xba, 0xfb, 0xe5, 0xc7, 0x9c,
    0xe1, 0x21, 0x96, 0xd5,                    // movabs rdx, M
    0x48, 0xf7, 0xe2,                          // mul rdx
    0x48, 0xc1, 0xea, 0x13,                    // shr rdx, 19                    q = y / P
    0x48, 0xff, 0xc2,                          // inc rdx
    0x48, 0x69, 0xc2, 0xb0, 0x96, 0x09, 0x00,  // imul rax, rdx, 628400          (q + 1) P, modulo 2^64
    0x4d, 0x85, 0xd2,                          // test r10, r10
    0x79, 0x03,                                // jns sub
    0x48, 0xf7, 0xd8,                          // neg rax
    0x49, 0x29, 0xc2,                          // sub: sub r10, rax              x - sign(x) (q + 1) P
    0x4c, 0x89, 0xd0,                          // done: mov rax, r10
    0x0f, 0x1f, 0x40, 0x00,                    // nop
};

namespace {
// The patch, for the 30-day activity summary (feature_activity.hpp): the code counts nothing (it touches no memory), so
// the evidence is the patch itself, read at each summary.
LivePatch prepared{};
void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    if (prepared.at) ++out[std::memcmp(prepared.at, prepared.patched, prepared.length) == 0 ? 0 : 1];
}
ActivityCounter activity{"strike_angle_wrap", Feature2::strike_angle_wrap,
                         {{activity_in_place, "angle wrap sites patched"}, {activity_missing, "angle wrap sites not patched"}},
                         &read_activity};
}

bool strike_angle_wrap_matches(const unsigned char* base, const StrikeAngleWrapLayout& l) noexcept {
    // The body is checked beneath this DLL's own patches (code_patch.hpp): isqrt_exact rewrites a square root loop in
    // it (4.6.1 0x91b8f0, 4.6.0 0x91a300) and installs first. The site itself must hold the engine's loops.
    return l.body.size && reviewed_beneath_our_patches(base + l.body.rva, l.body.size, l.body.sha256) &&
           l.site >= l.body.rva && l.site + strike_angle_wrap_length <= l.body.rva + l.body.size &&
           std::memcmp(base + l.site, l.original, strike_angle_wrap_length) == 0;
}

bool prepare_strike_angle_wrap(unsigned char* base, const StrikeAngleWrapLayout& l, LivePatch& out) noexcept {
    if (!strike_angle_wrap_matches(base, l)) return false;
    out = LivePatch{base + l.site, static_cast<std::uint32_t>(strike_angle_wrap_length), l.original, strike_angle_wrap_code};
    prepared = out;
    return true;
}
}
