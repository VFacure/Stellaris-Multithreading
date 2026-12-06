// Feature strike_angle_wrap (second word, bit 63): the engine's angle-wrap loops, with their own bytes from the build's
// reviewed layout, and the replacement are each run as a small function on the same inputs, and must leave the same
// rax and r10. The loops get the engine's period P = 628400 in r8 (its global's one writer stores it); the replacement
// holds P itself and gets junk in r8, which shows it does not read it. The inputs: every difference within four periods
// of zero, both sides of every turn's boundary up to 2,000 turns, and random differences up to a million turns. Where
// the engine's loop would take too many turns to run (the 64-bit edges), the replacement is compared with the loops'
// arithmetic in 128 bits, a reference that itself equals the loop on every input above. Then the patch is written into
// a fake image that holds the strike craft body (the fixture) with the square root's jump inside it, as isqrt_exact
// leaves it in the game before this feature installs, checked, and put back.
// Usage: strike_angle_wrap_test.exe <build-id> <strike_angle_wrap.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include "strike_angle_wrap.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}

// f(x, r8, unused, out): `mov rax, rcx ; mov r8, rdx`, the 70 bytes, `mov [r9], rax ; mov [r9+8], r10 ; ret`. The loops'
// branches land inside the 70 bytes or at their end, which is the epilogue.
using Wrap = void (*)(std::int64_t x, std::int64_t r8, std::int64_t unused, std::int64_t* out);
static Wrap make(unsigned char* at, const std::uint8_t* region) {
    static const std::uint8_t head[] = {0x48, 0x89, 0xc8, 0x49, 0x89, 0xd0};
    static const std::uint8_t tail[] = {0x49, 0x89, 0x01, 0x4d, 0x89, 0x51, 0x08, 0xc3};
    std::memcpy(at, head, sizeof head);
    std::memcpy(at + sizeof head, region, smt::strike_angle_wrap_length);
    std::memcpy(at + sizeof head + smt::strike_angle_wrap_length, tail, sizeof tail);
    return reinterpret_cast<Wrap>(at);
}

constexpr std::int64_t B = 314200;   // the loops' bound (pi)
constexpr std::int64_t P = 2 * B;    // the engine's period (2 pi): its global's one writer stores 628400

// The two loops' arithmetic in 128 bits: subtract P while above B, then add P while below -B.
static std::int64_t reference(std::int64_t x) {
    __int128 v = x;
    const __int128 p = P, b = B;
    if (v > b) v -= ((v - b + p - 1) / p) * p;
    if (v < -b) v += ((-b - v + p - 1) / p) * p;
    return static_cast<std::int64_t>(v);
}

static Wrap engine_wrap = nullptr, closed_wrap = nullptr;
static std::uint64_t compared = 0, referenced = 0;
// What the replacement finds in r8: the period, or junk.
static std::int64_t junk(std::uint64_t i) {
    static const std::int64_t values[] = {P, 0, 1, -1, (std::numeric_limits<std::int64_t>::max)(), 7, -P};
    return values[i % (sizeof values / sizeof values[0])];
}
// Where the engine's loop cannot run in time: the replacement against the reference.
static void same_as_reference(std::int64_t x) {
    std::int64_t b[2] = {};
    closed_wrap(x, junk(referenced), 0, b);
    ++referenced;
    if (b[0] != reference(x) || b[1] != b[0]) {
        std::fprintf(stderr, "x %lld: the reference %lld, the replacement rax %lld r10 %lld\n", static_cast<long long>(x),
                     static_cast<long long>(reference(x)), static_cast<long long>(b[0]), static_cast<long long>(b[1]));
        check(false, "the replacement differs from the loops' arithmetic");
    }
}
static void same(std::int64_t x) {
    std::int64_t a[2] = {}, b[2] = {};
    engine_wrap(x, P, 0, a);
    closed_wrap(x, junk(compared), 0, b);
    ++compared;
    check(a[0] == reference(x) && a[1] == a[0], "the reference is the engine's loops");
    if (a[0] != b[0] || a[1] != b[1]) {
        std::fprintf(stderr, "x %lld: the loops leave rax %lld r10 %lld, the replacement rax %lld r10 %lld\n",
                     static_cast<long long>(x), static_cast<long long>(a[0]), static_cast<long long>(a[1]),
                     static_cast<long long>(b[0]), static_cast<long long>(b[1]));
        check(false, "the replacement leaves another rax or r10 than the engine's loops");
    }
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: strike_angle_wrap_test <build-id> <strike_angle_wrap.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::strike_angle_wrap)) != 0, "the build offers strike_angle_wrap");
    const smt::StrikeAngleWrapLayout& L = build->strike_angle_wrap;

    // 1. The loops against the replacement.
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(code != nullptr, "executable memory");
    engine_wrap = make(code, L.original);
    closed_wrap = make(code + 0x100, smt::strike_angle_wrap_code);
    FlushInstructionCache(GetCurrentProcess(), code, 0x1000);
    for (std::int64_t x = -4 * P - 3; x <= 4 * P + 3; ++x) same(x);
    for (std::int64_t k = 0; k <= 2000; ++k)
        for (std::int64_t d = -2; d <= 2; ++d) {
            same(B + k * P + d);
            same(-(B + k * P + d));
        }
    std::mt19937_64 rng(0x5a3);
    for (int i = 0; i < 400; ++i) {
        const std::int64_t turns = std::uniform_int_distribution<std::int64_t>(1000, 1000000)(rng);
        const std::int64_t rest = std::uniform_int_distribution<std::int64_t>(-P, P)(rng);
        same(turns * P + rest);
        same(-(turns * P + rest));
    }
    // The 64-bit edges, where the engine's loop would take about 10^13 turns: against the reference.
    constexpr std::int64_t max = (std::numeric_limits<std::int64_t>::max)(), min = (std::numeric_limits<std::int64_t>::min)();
    for (const std::int64_t x : {max, max - 1, max - B, max - B - 1, max - P, min, min + 1, min + B, min + B + 1, min + P,
                                 B + 1, -B - 1, B, -B})
        same_as_reference(x);
    for (std::int64_t k = 1; k <= 64; ++k)   // turn boundaries near the edges (one turn in, so nothing overflows)
        for (std::int64_t d = -1; d <= 1; ++d) {
            const std::int64_t edge = B + 1 + ((max - B - 1) / P / k - 1) * P + d;
            same_as_reference(edge);
            same_as_reference(-edge);
        }
    for (int i = 0; i < 1000000; ++i) same_as_reference(static_cast<std::int64_t>(rng()));
    std::printf("loops against the replacement: %llu inputs, every rax and r10 equal; %llu more against the loops' "
                "arithmetic in 128 bits\n", static_cast<unsigned long long>(compared), static_cast<unsigned long long>(referenced));

    // 2. The patch, in a fake image holding the body.
    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private fixture");
    char magic[8];
    std::uint64_t rva = 0;
    std::uint32_t size = 0, externals = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSAW01", 8) && std::fread(&rva, 8, 1, input) == 1 &&
          std::fread(&size, 4, 1, input) == 1, "fixture header");
    std::vector<unsigned char> body(size);
    check(std::fread(body.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "fixture body");
    std::fclose(input);
    check(rva == L.body.rva && smt::routine_matches(L.body, body.data(), body.size()), "the fixture is the build's body");
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "the fake image");
    std::memcpy(image + rva, body.data(), body.size());
    check(smt::strike_angle_wrap_matches(image, L), "the fake image holds the reviewed body and site");
    // In the game, isqrt_exact installs first and writes its jump (jmp rel32 ; nop) over a square root loop inside this
    // body, so the body is checked beneath this DLL's own patches. The same jump, written here first and kept until the
    // end, as the game has it. (Without it this test once passed while the game refused the feature.)
    struct Jump { std::uint8_t original[6], patched[6]; };
    std::vector<Jump> jumps;
    std::vector<std::uintptr_t> loops;
    for (std::size_t i = 0; i < build->isqrt_exact.count; ++i) {
        const smt::IsqrtSite& s = build->isqrt_exact.sites[i];
        if (s.routine.rva != L.body.rva) continue;
        Jump j{};
        std::memcpy(j.original, image + s.loop, 6);
        const auto rel =   // anywhere in the image: never run here
            static_cast<std::int32_t>(static_cast<std::int64_t>(L.body.rva) - static_cast<std::int64_t>(s.loop + 5));
        j.patched[0] = 0xe9;
        std::memcpy(j.patched + 1, &rel, 4);
        j.patched[5] = 0x90;
        jumps.push_back(j);
        loops.push_back(s.loop);
    }
    check(!jumps.empty(), "the build has a square root loop inside the body");
    std::vector<smt::LivePatch> isqrt_jumps;
    for (std::size_t k = 0; k < jumps.size(); ++k)
        isqrt_jumps.push_back(smt::LivePatch{image + loops[k], 6, jumps[k].original, jumps[k].patched});
    check(smt::apply_live_patches(isqrt_jumps.data(), isqrt_jumps.size()), "write the square root's jump inside the body");
    check(smt::strike_angle_wrap_matches(image, L), "the body is the reviewed one beneath the square root's jump");
    smt::LivePatch patch{};
    check(smt::prepare_strike_angle_wrap(image, L, patch), "prepare the patch");
    check(smt::apply_live_patches(&patch, 1), "write the patch");
    check(std::memcmp(image + L.site, smt::strike_angle_wrap_code, smt::strike_angle_wrap_length) == 0, "the site holds the replacement");
    check(smt::apply_live_patches(&patch, 1, true), "restore the patch");
    check(std::memcmp(image + L.site, L.original, smt::strike_angle_wrap_length) == 0 && smt::strike_angle_wrap_matches(image, L),
          "the site holds the engine's loops again");
    image[L.site + 3] ^= 1;
    check(!smt::strike_angle_wrap_matches(image, L) && !smt::prepare_strike_angle_wrap(image, L, patch),
          "a site that does not hold the reviewed bytes is refused");
    image[L.site + 3] ^= 1;
    check(L.site > rva && smt::strike_angle_wrap_matches(image, L), "the site put back");
    image[rva] ^= 1;
    check(!smt::strike_angle_wrap_matches(image, L) && !smt::prepare_strike_angle_wrap(image, L, patch),
          "a body changed outside the site is refused");
    image[rva] ^= 1;
    image[loops[0] + 1] ^= 1;
    check(!smt::strike_angle_wrap_matches(image, L) && !smt::prepare_strike_angle_wrap(image, L, patch),
          "a jump of ours that no longer holds what this DLL wrote is refused");
    image[loops[0] + 1] ^= 1;
    check(smt::apply_live_patches(isqrt_jumps.data(), isqrt_jumps.size(), true) && smt::strike_angle_wrap_matches(image, L),
          "the square root's jump put back, the body is the engine's again");
    std::printf("PASS strike_angle_wrap: %llu inputs equal; the patch written, checked and put back; game was not launched\n",
                static_cast<unsigned long long>(compared));
    return 0;
}
