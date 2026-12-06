#include "fixed_sine.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include <cstring>

namespace smt {
// The routine's body from +0x1d, its prologue's end, to its end (fixed_sine.hpp). From +0x1d to the pair: the setup and
// the two terms by constant divisions (x^3 / 6: the high half of x^3 * 0x2aaaaaaaaaaaaaab plus its sign bit; x^5 / 120:
// the high half of x^5 * 0x8888888888888889 plus x^5, shifted right by 6, plus its sign bit; both truncate toward zero
// as idiv does). Then the engine's pair of products (its branches all land inside it or on the counter after it), the
// counter, and the engine's epilogue. The branches land at the same offsets in every build: the routine's bytes are the
// same on 4.6.0 and 4.6.1.
const std::uint8_t fixed_sine_code[fixed_sine_length] = {
    /* +0x01d */ 0x4c, 0x8b, 0x02,                                    // mov r8, qword ptr [rdx]
    /* +0x020 */ 0x41, 0xb9, 0x33, 0xf3, 0x04, 0xb5,                  // mov r9d, 0xb504f333
    /* +0x026 */ 0x4c, 0x89, 0xc3,                                    // mov rbx, r8
    /* +0x029 */ 0x4f, 0x8d, 0x2c, 0x09,                              // lea r13, [r9 + r9]
    /* +0x02d */ 0x49, 0xbc, 0x09, 0xe1, 0xd1, 0xc6, 0x11, 0x6b, 0xf1, 0x29, // movabs r12, 0x29f16b11c6d1e109
    /* +0x037 */ 0x4f, 0x8d, 0x1c, 0x08,                              // lea r11, [r8 + r9]
    /* +0x03b */ 0x4c, 0x89, 0xc6,                                    // mov rsi, r8
    /* +0x03e */ 0xbd, 0x03, 0x00, 0x00, 0x00,                        // mov ebp, 3
    /* +0x043 */ 0xeb, 0x46,                                          // jmp 0x8b
    /* +0x045 */ 0x4c, 0x89, 0xc0,                                    // mov rax, r8
    /* +0x048 */ 0x83, 0xfd, 0x01,                                    // cmp ebp, 1
    /* +0x04b */ 0x74, 0x1c,                                          // je 0x69
    /* +0x04d */ 0x48, 0xb9, 0xab, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0x2a, // movabs rcx, 0x2aaaaaaaaaaaaaab
    /* +0x057 */ 0x48, 0xf7, 0xe9,                                    // imul rcx
    /* +0x05a */ 0x48, 0x89, 0xd0,                                    // mov rax, rdx
    /* +0x05d */ 0x48, 0xc1, 0xea, 0x3f,                              // shr rdx, 0x3f
    /* +0x061 */ 0x48, 0x01, 0xd0,                                    // add rax, rdx
    /* +0x064 */ 0x48, 0x29, 0xc6,                                    // sub rsi, rax
    /* +0x067 */ 0xeb, 0x22,                                          // jmp 0x8b
    /* +0x069 */ 0x48, 0xb9, 0x89, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, // movabs rcx, 0x8888888888888889
    /* +0x073 */ 0x48, 0xf7, 0xe9,                                    // imul rcx
    /* +0x076 */ 0x4a, 0x8d, 0x04, 0x02,                              // lea rax, [rdx + r8]
    /* +0x07a */ 0x48, 0x89, 0xc1,                                    // mov rcx, rax
    /* +0x07d */ 0x48, 0xc1, 0xe9, 0x3f,                              // shr rcx, 0x3f
    /* +0x081 */ 0x48, 0xc1, 0xf8, 0x06,                              // sar rax, 6
    /* +0x085 */ 0x48, 0x01, 0xc8,                                    // add rax, rcx
    /* +0x088 */ 0x48, 0x01, 0xc6,                                    // add rsi, rax
    /* +0x08b */ 0x4b, 0x8d, 0x04, 0x08,                              // lea rax, [r8 + r9]   <- the engine's pair of products, its own bytes, from here
    /* +0x08f */ 0x49, 0x3b, 0xc5,                                    // cmp rax, r13
    /* +0x092 */ 0x77, 0x26,                                          // ja 0xba
    /* +0x094 */ 0x4e, 0x8d, 0x1c, 0x0b,                              // lea r11, [rbx + r9]
    /* +0x098 */ 0x4d, 0x3b, 0xdd,                                    // cmp r11, r13
    /* +0x09b */ 0x77, 0x1d,                                          // ja 0xba
    /* +0x09d */ 0x48, 0x8b, 0xcb,                                    // mov rcx, rbx
    /* +0x0a0 */ 0x49, 0x8b, 0xc4,                                    // mov rax, r12
    /* +0x0a3 */ 0x49, 0x0f, 0xaf, 0xc8,                              // imul rcx, r8
    /* +0x0a7 */ 0x48, 0xf7, 0xe9,                                    // imul rcx
    /* +0x0aa */ 0x48, 0xc1, 0xfa, 0x0e,                              // sar rdx, 0xe
    /* +0x0ae */ 0x48, 0x8b, 0xc2,                                    // mov rax, rdx
    /* +0x0b1 */ 0x48, 0xc1, 0xe8, 0x3f,                              // shr rax, 0x3f
    /* +0x0b5 */ 0x48, 0x03, 0xd0,                                    // add rdx, rax
    /* +0x0b8 */ 0xeb, 0x57,                                          // jmp 0x111
    /* +0x0ba */ 0x49, 0x3b, 0xd8,                                    // cmp rbx, r8
    /* +0x0bd */ 0x4c, 0x8b, 0xcb,                                    // mov r9, rbx
    /* +0x0c0 */ 0x4c, 0x8b, 0xd3,                                    // mov r10, rbx
    /* +0x0c3 */ 0x49, 0x8b, 0xc4,                                    // mov rax, r12
    /* +0x0c6 */ 0x4d, 0x0f, 0x4c, 0xc8,                              // cmovl r9, r8
    /* +0x0ca */ 0x4d, 0x0f, 0x4f, 0xd0,                              // cmovg r10, r8
    /* +0x0ce */ 0x49, 0xf7, 0xe9,                                    // imul r9
    /* +0x0d1 */ 0x48, 0x8b, 0xca,                                    // mov rcx, rdx
    /* +0x0d4 */ 0x48, 0xc1, 0xf9, 0x0e,                              // sar rcx, 0xe
    /* +0x0d8 */ 0x48, 0x8b, 0xc1,                                    // mov rax, rcx
    /* +0x0db */ 0x48, 0xc1, 0xe8, 0x3f,                              // shr rax, 0x3f
    /* +0x0df */ 0x48, 0x03, 0xc8,                                    // add rcx, rax
    /* +0x0e2 */ 0x48, 0x69, 0xc1, 0xa0, 0x86, 0x01, 0x00,            // imul rax, rcx, 0x186a0
    /* +0x0e9 */ 0x49, 0x0f, 0xaf, 0xca,                              // imul rcx, r10
    /* +0x0ed */ 0x4c, 0x2b, 0xc8,                                    // sub r9, rax
    /* +0x0f0 */ 0x49, 0x8b, 0xc4,                                    // mov rax, r12
    /* +0x0f3 */ 0x4d, 0x0f, 0xaf, 0xca,                              // imul r9, r10
    /* +0x0f7 */ 0x49, 0xf7, 0xe9,                                    // imul r9
    /* +0x0fa */ 0x41, 0xb9, 0x33, 0xf3, 0x04, 0xb5,                  // mov r9d, 0xb504f333
    /* +0x100 */ 0x48, 0xc1, 0xfa, 0x0e,                              // sar rdx, 0xe
    /* +0x104 */ 0x48, 0x8b, 0xc2,                                    // mov rax, rdx
    /* +0x107 */ 0x48, 0xc1, 0xe8, 0x3f,                              // shr rax, 0x3f
    /* +0x10b */ 0x48, 0x03, 0xd0,                                    // add rdx, rax
    /* +0x10e */ 0x48, 0x03, 0xd1,                                    // add rdx, rcx
    /* +0x111 */ 0x4e, 0x8d, 0x14, 0x0a,                              // lea r10, [rdx + r9]
    /* +0x115 */ 0x4d, 0x3b, 0xd5,                                    // cmp r10, r13
    /* +0x118 */ 0x77, 0x25,                                          // ja 0x13f
    /* +0x11a */ 0x4d, 0x3b, 0xdd,                                    // cmp r11, r13
    /* +0x11d */ 0x77, 0x20,                                          // ja 0x13f
    /* +0x11f */ 0x48, 0x8b, 0xcb,                                    // mov rcx, rbx
    /* +0x122 */ 0x49, 0x8b, 0xc4,                                    // mov rax, r12
    /* +0x125 */ 0x48, 0x0f, 0xaf, 0xca,                              // imul rcx, rdx
    /* +0x129 */ 0x48, 0xf7, 0xe9,                                    // imul rcx
    /* +0x12c */ 0x4c, 0x8b, 0xc2,                                    // mov r8, rdx
    /* +0x12f */ 0x49, 0xc1, 0xf8, 0x0e,                              // sar r8, 0xe
    /* +0x133 */ 0x49, 0x8b, 0xc0,                                    // mov rax, r8
    /* +0x136 */ 0x48, 0xc1, 0xe8, 0x3f,                              // shr rax, 0x3f
    /* +0x13a */ 0x4c, 0x03, 0xc0,                                    // add r8, rax
    /* +0x13d */ 0xeb, 0x62,                                          // jmp 0x1a1
    /* +0x13f */ 0x48, 0x3b, 0xda,                                    // cmp rbx, rdx
    /* +0x142 */ 0x4c, 0x8b, 0xc3,                                    // mov r8, rbx
    /* +0x145 */ 0x4c, 0x8b, 0xcb,                                    // mov r9, rbx
    /* +0x148 */ 0x49, 0x8b, 0xc4,                                    // mov rax, r12
    /* +0x14b */ 0x4c, 0x0f, 0x4c, 0xc2,                              // cmovl r8, rdx
    /* +0x14f */ 0x4c, 0x0f, 0x4f, 0xca,                              // cmovg r9, rdx
    /* +0x153 */ 0x49, 0xf7, 0xe8,                                    // imul r8
    /* +0x156 */ 0x48, 0x8b, 0xca,                                    // mov rcx, rdx
    /* +0x159 */ 0x48, 0xc1, 0xf9, 0x0e,                              // sar rcx, 0xe
    /* +0x15d */ 0x48, 0x8b, 0xc1,                                    // mov rax, rcx
    /* +0x160 */ 0x48, 0xc1, 0xe8, 0x3f,                              // shr rax, 0x3f
    /* +0x164 */ 0x48, 0x03, 0xc8,                                    // add rcx, rax
    /* +0x167 */ 0x48, 0x69, 0xc1, 0xa0, 0x86, 0x01, 0x00,            // imul rax, rcx, 0x186a0
    /* +0x16e */ 0x49, 0x0f, 0xaf, 0xc9,                              // imul rcx, r9
    /* +0x172 */ 0x4c, 0x2b, 0xc0,                                    // sub r8, rax
    /* +0x175 */ 0x49, 0x8b, 0xc4,                                    // mov rax, r12
    /* +0x178 */ 0x4d, 0x0f, 0xaf, 0xc1,                              // imul r8, r9
    /* +0x17c */ 0x41, 0xb9, 0x33, 0xf3, 0x04, 0xb5,                  // mov r9d, 0xb504f333
    /* +0x182 */ 0x49, 0xf7, 0xe8,                                    // imul r8
    /* +0x185 */ 0x4a, 0x8d, 0x04, 0x0b,                              // lea rax, [rbx + r9]
    /* +0x189 */ 0x48, 0xc1, 0xfa, 0x0e,                              // sar rdx, 0xe
    /* +0x18d */ 0x4c, 0x8b, 0xc2,                                    // mov r8, rdx
    /* +0x190 */ 0x49, 0xc1, 0xe8, 0x3f,                              // shr r8, 0x3f
    /* +0x194 */ 0x4c, 0x03, 0xc2,                                    // add r8, rdx
    /* +0x197 */ 0x4c, 0x03, 0xc1,                                    // add r8, rcx
    /* +0x19a */ 0x4d, 0x3b, 0xd5,                                    // cmp r10, r13
    /* +0x19d */ 0x4c, 0x0f, 0x47, 0xd8,                              // cmova r11, rax
    /* +0x1a1 */ 0x83, 0xed, 0x01,                                    // sub ebp, 1   <- the counter, after the pair
    /* +0x1a4 */ 0x0f, 0x85, 0x9b, 0xfe, 0xff, 0xff,                  // jne 0x45
    /* +0x1aa */ 0x4c, 0x8b, 0x64, 0x24, 0x30,                        // mov r12, qword ptr [rsp + 0x30]
    /* +0x1af */ 0x48, 0x8b, 0x5c, 0x24, 0x38,                        // mov rbx, qword ptr [rsp + 0x38]
    /* +0x1b4 */ 0x49, 0x8b, 0xc4,                                    // mov rax, r12
    /* +0x1b7 */ 0x48, 0x8b, 0x6c, 0x24, 0x40,                        // mov rbp, qword ptr [rsp + 0x40]
    /* +0x1bc */ 0x49, 0x89, 0x34, 0x24,                              // mov qword ptr [r12], rsi
    /* +0x1c0 */ 0x48, 0x8b, 0x74, 0x24, 0x48,                        // mov rsi, qword ptr [rsp + 0x48]
    /* +0x1c5 */ 0x41, 0x5f,                                          // pop r15
    /* +0x1c7 */ 0x41, 0x5e,                                          // pop r14
    /* +0x1c9 */ 0x41, 0x5d,                                          // pop r13
    /* +0x1cb */ 0x41, 0x5c,                                          // pop r12
    /* +0x1cd */ 0x5f,                                                // pop rdi
    /* +0x1ce */ 0xc3,                                                // ret
    /* +0x1cf */ 0xcc,                                                // int3   (padding to the end of the routine)
};

namespace {
// The engine's body, copied at prepare time once the routine's hash has matched: the before-image of the patch.
std::uint8_t engine_body[fixed_sine_length]{};
// The patch, for the 30-day activity summary (feature_activity.hpp): the code counts nothing (it touches no memory but
// *out), so the evidence is the patch itself, read at each summary.
LivePatch prepared{};
void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    if (prepared.at) ++out[std::memcmp(prepared.at, prepared.patched, prepared.length) == 0 ? 0 : 1];
}
ActivityCounter activity{"fixed_sine", Feature2::fixed_sine,
                         {{activity_in_place, "sine series patched"}, {activity_missing, "sine series not patched"}},
                         &read_activity};
}

// What a porter re-checks on a new build. tools/fixed_sine.py finds the series by its hash and proves its unwind data
// and that nothing branches into or names the body. The rewrite replaces the whole body: fixed_sine_code holds the
// engine's pair of products and epilogue byte for byte, with every branch offset fixed to this layout. So a series whose
// bytes changed at all needs fixed_sine_code rebuilt from the new bytes, and tests/fixed_sine_test.cpp run on them, before
// the manifest takes the new hash.
bool fixed_sine_matches(const unsigned char* base, const FixedSineLayout& l) noexcept {
    // The routine is checked beneath this DLL's own patches (code_patch.hpp), whatever order the features install in.
    // The body this feature writes must hold none of them: its before-image is copied from the live bytes.
    return l.series.size == fixed_sine_offset + fixed_sine_length &&
           reviewed_beneath_our_patches(base + l.series.rva, l.series.size, l.series.sha256) &&
           our_ranges_in(base + l.series.rva + fixed_sine_offset, fixed_sine_length) == 0;
}

bool prepare_fixed_sine(unsigned char* base, const FixedSineLayout& l, LivePatch& out) noexcept {
    if (!fixed_sine_matches(base, l)) return false;
    std::memcpy(engine_body, base + l.series.rva + fixed_sine_offset, fixed_sine_length);
    out = LivePatch{base + l.series.rva + fixed_sine_offset, static_cast<std::uint32_t>(fixed_sine_length), engine_body,
                    fixed_sine_code};
    prepared = out;
    return true;
}
}
