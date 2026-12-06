// Feature fixed_sine (second word, bit 7): the engine's sine series, its own bytes from the build's fixture, and the
// rewrite (the same prologue, then fixed_sine_code) are each called through a thunk that seeds every general register
// with the same random values, and must leave the same rax, rcx, rdx, r8 to r11, callee-saved registers, arithmetic
// flags and *out. The inputs: every x in [-2^21, 2^21] (the sine and cosine pass [0, 157080]), 40,000 values of every
// magnitude up to 2^63 and their negatives (the products' slow path), the 64-bit edges, and a million random values. Then
// the patch is written into a fake image that holds the routine, run there, and put back; a changed routine is refused.
// Usage: fixed_sine_test.exe <build-id> <fixed_sine.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include "fixed_sine.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

// regs[16..27] in: r8 r9 r10 r11 rbx rbp rsi rdi r12 r13 r14 r15. regs[0..15] out: rax rcx rdx r8 r9 r10 r11 rflags
// rbx rbp rsi rdi r12 r13 r14 r15.
extern "C" void fixed_sine_call_capture(const void* fn, std::int64_t* out, const std::int64_t* x, std::uint64_t* regs);
asm(R"(
    .text
    .globl fixed_sine_call_capture
fixed_sine_call_capture:
    .intel_syntax noprefix
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 0x28
    mov [rsp + 0x20], r9
    mov rax, rcx
    mov rcx, rdx
    mov rdx, r8
    mov r8, [r9 + 0x80]
    mov r10, [r9 + 0x90]
    mov r11, [r9 + 0x98]
    mov rbx, [r9 + 0xa0]
    mov rbp, [r9 + 0xa8]
    mov rsi, [r9 + 0xb0]
    mov rdi, [r9 + 0xb8]
    mov r12, [r9 + 0xc0]
    mov r13, [r9 + 0xc8]
    mov r14, [r9 + 0xd0]
    mov r15, [r9 + 0xd8]
    mov r9, [r9 + 0x88]
    call rax
    pushfq
    push rax
    mov rax, [rsp + 0x30]
    mov [rax + 0x08], rcx
    mov [rax + 0x10], rdx
    mov [rax + 0x18], r8
    mov [rax + 0x20], r9
    mov [rax + 0x28], r10
    mov [rax + 0x30], r11
    mov [rax + 0x40], rbx
    mov [rax + 0x48], rbp
    mov [rax + 0x50], rsi
    mov [rax + 0x58], rdi
    mov [rax + 0x60], r12
    mov [rax + 0x68], r13
    mov [rax + 0x70], r14
    mov [rax + 0x78], r15
    pop rcx
    mov [rax + 0x00], rcx
    pop rcx
    mov [rax + 0x38], rcx
    add rsp, 0x28
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
    .att_syntax prefix
)");

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}

static const char* const names[16] = {"rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "flags", "rbx", "rbp", "rsi", "rdi",
                                      "r12", "r13", "r14", "r15"};
static std::mt19937_64 rng(0xf5e);
static std::uint64_t compared = 0;

// The two routines on x, from the same seeds: every register and flag after the return, *out and rax.
static void same(const void* engine, const void* rewrite, std::int64_t x) {
    std::uint64_t a[28], b[28];
    for (int k = 16; k < 28; ++k) a[k] = b[k] = rng();
    std::int64_t out_a = 0x5a5a, out_b = 0x5a5a;
    fixed_sine_call_capture(engine, &out_a, &x, a);
    fixed_sine_call_capture(rewrite, &out_b, &x, b);
    ++compared;
    for (int k = 0; k < 16; ++k) {
        if (k == 0) continue;                                    // rax is the out pointer, compared below
        const std::uint64_t mask = k == 7 ? 0x8d5 : ~0ull;     // CF PF AF ZF SF OF
        if ((a[k] & mask) != (b[k] & mask)) {
            std::fprintf(stderr, "x %lld: %s engine %llx rewrite %llx\n", static_cast<long long>(x), names[k],
                         static_cast<unsigned long long>(a[k]), static_cast<unsigned long long>(b[k]));
            check(false, "a register or flag differs");
        }
    }
    if (out_a != out_b) {
        std::fprintf(stderr, "x %lld: engine %lld rewrite %lld\n", static_cast<long long>(x), static_cast<long long>(out_a),
                     static_cast<long long>(out_b));
        check(false, "*out differs");
    }
    check(a[0] == reinterpret_cast<std::uint64_t>(&out_a) && b[0] == reinterpret_cast<std::uint64_t>(&out_b),
          "rax is the out pointer");
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: fixed_sine_test <build-id> <fixed_sine.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::fixed_sine)) != 0, "the build offers fixed_sine");
    const smt::FixedSineLayout& L = build->fixed_sine;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private fixture");
    char magic[8];
    std::uint64_t rva = 0;
    std::uint32_t size = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTFSN01", 8) && std::fread(&rva, 8, 1, input) == 1 &&
          std::fread(&size, 4, 1, input) == 1, "fixture header");
    std::vector<unsigned char> routine(size);
    check(std::fread(routine.data(), 1, size, input) == size, "fixture routine");
    std::fclose(input);
    check(rva == L.series.rva && size == smt::fixed_sine_offset + smt::fixed_sine_length &&
          smt::routine_matches(L.series, routine.data(), routine.size()), "the fixture is the build's series");

    // 1. The engine's routine against the rewrite.
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(code != nullptr, "executable memory");
    std::memcpy(code, routine.data(), size);
    std::memcpy(code + 0x800, routine.data(), smt::fixed_sine_offset);
    std::memcpy(code + 0x800 + smt::fixed_sine_offset, smt::fixed_sine_code, smt::fixed_sine_length);
    FlushInstructionCache(GetCurrentProcess(), code, 0x1000);
    const void* engine = code;
    const void* rewrite = code + 0x800;
    for (std::int64_t x = -(1 << 21); x <= (1 << 21); ++x) same(engine, rewrite, x);
    constexpr std::int64_t max = (std::numeric_limits<std::int64_t>::max)(), min = (std::numeric_limits<std::int64_t>::min)();
    for (const std::int64_t x : {max, max - 1, min, min + 1, 0xb504f333ll, -0xb504f333ll, 0xb504f334ll, -0xb504f334ll,
                                 0x16a09e666ll, -0x16a09e666ll, 157080ll, -157080ll})
        same(engine, rewrite, x);
    for (int bits = 1; bits <= 63; ++bits)
        for (int i = 0; i < 20000; ++i) {
            const std::int64_t v = static_cast<std::int64_t>(rng() >> (64 - bits));
            same(engine, rewrite, v);
            same(engine, rewrite, -v);
        }
    for (int i = 0; i < 1000000; ++i) same(engine, rewrite, static_cast<std::int64_t>(rng()));
    std::printf("the engine's series against the rewrite: %llu inputs, every register, flag, *out and rax equal\n",
                static_cast<unsigned long long>(compared));

    // 2. The patch, in a fake image holding the routine; the patched routine runs there.
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "the fake image");
    std::memcpy(image + rva, routine.data(), size);
    check(smt::fixed_sine_matches(image, L), "the fake image holds the reviewed series");
    smt::LivePatch patch{};
    check(smt::prepare_fixed_sine(image, L, patch), "prepare the patch");
    check(smt::apply_live_patches(&patch, 1), "write the patch");
    check(std::memcmp(image + rva, routine.data(), smt::fixed_sine_offset) == 0 &&
          std::memcmp(image + rva + smt::fixed_sine_offset, smt::fixed_sine_code, smt::fixed_sine_length) == 0,
          "the routine holds its prologue and the rewrite");
    FlushInstructionCache(GetCurrentProcess(), image + rva, size);
    for (int i = 0; i < 100000; ++i) same(engine, image + rva, static_cast<std::int64_t>(rng() >> (rng() % 64)));
    check(smt::apply_live_patches(&patch, 1, true), "restore the patch");
    check(std::memcmp(image + rva, routine.data(), size) == 0 && smt::fixed_sine_matches(image, L),
          "the routine holds the engine's bytes again");
    // Another patch of this DLL at the routine's entry (in the kept prologue): the routine is checked beneath it, and the
    // rewrite still goes in. One inside the body this feature writes is refused: the before-image would hold it.
    {
        std::uint8_t entry_original[6], entry_patched[6] = {0xe9, 0, 0, 0, 0, 0x90};
        std::memcpy(entry_original, image + rva, 6);
        smt::LivePatch entry{image + rva, 6, entry_original, entry_patched};
        check(smt::apply_live_patches(&entry, 1), "write a jump of ours at the routine's entry");
        check(smt::fixed_sine_matches(image, L) && smt::prepare_fixed_sine(image, L, patch) &&
              smt::apply_live_patches(&patch, 1) && smt::apply_live_patches(&patch, 1, true),
              "the rewrite goes in beside a patch of ours at the entry, and back out");
        check(smt::apply_live_patches(&entry, 1, true), "the entry's jump put back");
        const std::size_t inner = smt::fixed_sine_offset + 0x40;
        std::uint8_t inner_original[6], inner_patched[6] = {0xe9, 0, 0, 0, 0, 0x90};
        std::memcpy(inner_original, image + rva + inner, 6);
        smt::LivePatch inside{image + rva + inner, 6, inner_original, inner_patched};
        check(smt::apply_live_patches(&inside, 1), "write a jump of ours inside the body");
        check(!smt::fixed_sine_matches(image, L) && !smt::prepare_fixed_sine(image, L, patch),
              "a patch of ours inside the body this feature writes is refused");
        check(smt::apply_live_patches(&inside, 1, true) && smt::fixed_sine_matches(image, L), "that jump put back");
    }
    image[rva + smt::fixed_sine_offset + 5] ^= 1;
    check(!smt::fixed_sine_matches(image, L) && !smt::prepare_fixed_sine(image, L, patch),
          "a body that does not hold the reviewed bytes is refused");
    image[rva + smt::fixed_sine_offset + 5] ^= 1;
    check(smt::fixed_sine_matches(image, L), "the body put back");
    image[rva + 1] ^= 1;
    check(!smt::fixed_sine_matches(image, L) && !smt::prepare_fixed_sine(image, L, patch),
          "a changed prologue is refused");
    std::printf("PASS fixed_sine: %llu inputs equal; the patch written, run, checked and put back; game was not launched\n",
                static_cast<unsigned long long>(compared));
    return 0;
}
