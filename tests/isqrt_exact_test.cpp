// Feature isqrt_exact (second mask word, bit 33): every inlined integer square root loop of the build, run for real at
// its own RVA in a fake image, against the thunk the DLL builds for it. Each loop is entered at its first instruction
// with N = n, X = n / 2 (as the engine's start value leaves it) and every other register seeded; a capture stub at the
// loop's exit records every general register and the flags. The thunk path must leave exactly the same.
// Then the arithmetic alone: the thunk's root against an exact integer root, exhaustively below 2^24, on 10^8 random
// 64-bit values and on the edges; and a microbenchmark of one site, loop against thunk.
// Usage: isqrt_exact_test.exe <build-id> <isqrt_exact.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "isqrt_exact.hpp"
#include "smt_api.hpp"
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <utility>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Regs { std::uint64_t gpr[16]; std::uint64_t flags; };
static Regs in_regs, out_regs;
static std::uint64_t saved_rsp;

// enter(): saves the callee-saved registers, loads every general register but rsp from in_regs, jumps to `target`.
// The capture stub at an exit stores every register and the flags in out_regs, restores the stack and returns.
static unsigned char* code_area = nullptr;
using Enter = void (*)();

static unsigned char* emit_enter(unsigned char* p, std::uint64_t target) {
    const std::uint8_t saves[] = {0x53, 0x55, 0x56, 0x57};  // push rbx, rbp, rsi, rdi
    for (auto b : saves) *p++ = b;
    for (int r = 12; r <= 15; ++r) { *p++ = 0x41; *p++ = static_cast<std::uint8_t>(0x50 + r - 8); }  // push r12..r15
    *p++ = 0x48; *p++ = 0x83; *p++ = 0xec; *p++ = 0x08;                                           // sub rsp, 8
    *p++ = 0x48; *p++ = 0xb8; std::uint64_t a = reinterpret_cast<std::uint64_t>(&saved_rsp); std::memcpy(p, &a, 8); p += 8;
    *p++ = 0x48; *p++ = 0x89; *p++ = 0x20;                                                          // mov [rax], rsp
    *p++ = 0x48; *p++ = 0xb8; a = reinterpret_cast<std::uint64_t>(&in_regs); std::memcpy(p, &a, 8); p += 8;
    for (int r = 1; r < 16; ++r) {
        if (r == 4) continue;
        // mov r, [rax + 8r]
        *p++ = static_cast<std::uint8_t>(0x48 | (r >= 8 ? 4 : 0)); *p++ = 0x8b;
        *p++ = static_cast<std::uint8_t>(0x40 | ((r & 7) << 3)); *p++ = static_cast<std::uint8_t>(8 * r);
    }
    *p++ = 0x48; *p++ = 0x8b; *p++ = 0x00;                                                          // mov rax, [rax]
    *p++ = 0xff; *p++ = 0x25; *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0;                               // jmp [rip]
    std::memcpy(p, &target, 8); p += 8;
    return p;
}

static unsigned char* emit_capture(unsigned char* p) {
    *p++ = 0x9c;                                                    // pushfq
    *p++ = 0x50;                                                    // push rax
    *p++ = 0x48; *p++ = 0xb8; std::uint64_t a = reinterpret_cast<std::uint64_t>(&out_regs); std::memcpy(p, &a, 8); p += 8;
    for (int r = 1; r < 16; ++r) {
        if (r == 4) continue;
        // mov [rax + 8r], r
        *p++ = static_cast<std::uint8_t>(0x48 | (r >= 8 ? 4 : 0)); *p++ = 0x89;
        *p++ = static_cast<std::uint8_t>(0x40 | ((r & 7) << 3)); *p++ = static_cast<std::uint8_t>(8 * r);
    }
    *p++ = 0x8f; *p++ = 0x00;                                       // pop qword [rax]       (rax)
    *p++ = 0x8f; *p++ = 0x80; std::uint32_t off = 8 * 16; std::memcpy(p, &off, 4); p += 4;  // pop qword [rax + 128] (flags)
    *p++ = 0x48; *p++ = 0xb8; a = reinterpret_cast<std::uint64_t>(&saved_rsp); std::memcpy(p, &a, 8); p += 8;
    *p++ = 0x48; *p++ = 0x8b; *p++ = 0x20;                          // mov rsp, [rax]
    *p++ = 0x48; *p++ = 0x83; *p++ = 0xc4; *p++ = 0x08;             // add rsp, 8
    for (int r = 15; r >= 12; --r) { *p++ = 0x41; *p++ = static_cast<std::uint8_t>(0x58 + r - 8); }
    const std::uint8_t restores[] = {0x5f, 0x5e, 0x5d, 0x5b, 0xc3};  // pop rdi, rsi, rbp, rbx ; ret
    for (auto b : restores) *p++ = b;
    return p;
}

static void put_jump(unsigned char* at, const unsigned char* to) {
    at[0] = 0xe9;
    const auto rel = static_cast<std::int32_t>(to - (at + 5));
    std::memcpy(at + 1, &rel, 4);
}

constexpr std::uint64_t flag_mask = 0x8d5;  // CF PF AF ZF SF OF

static std::uint64_t isqrt_ref(std::uint64_t n) {
    std::uint64_t r = 0;
    for (std::uint64_t bit = 1ull << 31; bit; bit >>= 1) {
        const std::uint64_t t = r | bit;
        if (static_cast<unsigned __int128>(t) * t <= n) r = t;
    }
    return r;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features2 & smt::bit(smt::Feature2::isqrt_exact)), "named build offers the exact square root");
    const smt::IsqrtLayout& L = build->isqrt_exact;
    check(L.count >= 50 && L.count <= smt::isqrt_site_capacity, "the build lists its square root sites");
    check(smt::isqrt_cpu_supported(), "SSE4.1 on the test machine");

    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private square root fixture");
    char magic[8];
    std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSQR01", 8) && std::fread(&routines, 4, 1, input) == 1, "fixture header");
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image, "image");
    for (std::uint32_t i = 0; i < routines; ++i) {
        std::uint64_t rva = 0; std::uint32_t size = 0;
        check(std::fread(&rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && rva + size <= build->image_size, "routine header");
        check(std::fread(image + rva, 1, size, input) == size, "routine bytes");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(smt::isqrt_sites_match(image, L), "every site's routine holds its reviewed bytes");
    {
        image[L.sites[0].loop + 2] ^= 1;
        check(!smt::isqrt_sites_match(image, L), "a modified routine is refused");
        image[L.sites[0].loop + 2] ^= 1;
        smt::IsqrtLayout shifted = L;
        shifted.sites[3].body_length += 1;
        check(!smt::isqrt_sites_match(image, shifted), "a body that does not end in `jl loop` is refused");
        // Another patch of this DLL in a site's routine, written before this feature installs (a mid-routine run, a code
        // patch): the routine is checked beneath it. One inside the bytes the thunk copies is refused.
        const smt::IsqrtSite& s = L.sites[0];
        const std::uintptr_t clear = s.loop >= s.routine.rva + 6 ? s.routine.rva : s.exit;
        check(clear + 6 <= s.routine.rva + s.routine.size && (clear + 6 <= s.loop || clear >= s.exit),
              "six bytes of the routine outside the loop");
        std::uint8_t clear_before[6], inside_before[6];
        const std::uint8_t jump[6] = {0xe9, 0, 0, 0, 0, 0x90};
        std::memcpy(clear_before, image + clear, 6);
        std::memcpy(inside_before, image + s.loop + 8, 6);
        const smt::LivePatch ours{image + clear, 6, clear_before, jump}, inside{image + s.loop + 8, 6, inside_before, jump};
        check(smt::apply_live_patches(&ours, 1), "write a jump of ours in a site's routine, outside its loop");
        check(smt::isqrt_sites_match(image, L), "the routine is checked beneath this DLL's own patches");
        check(smt::apply_live_patches(&ours, 1, true), "that jump put back");
        check(smt::apply_live_patches(&inside, 1), "write a jump of ours inside a loop's body");
        check(!smt::isqrt_sites_match(image, L), "a patch of ours in the bytes a thunk copies is refused");
        check(smt::apply_live_patches(&inside, 1, true) && smt::isqrt_sites_match(image, L), "that jump put back");
    }

    code_area = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x100000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    // The thunks must be within 2 GB of the image: a page near it.
    unsigned char* thunks = nullptr;
    for (std::uintptr_t probe = reinterpret_cast<std::uintptr_t>(image) + build->image_size + 0x10000; !thunks && probe < reinterpret_cast<std::uintptr_t>(image) + 0x40000000; probe += 0x100000)
        thunks = static_cast<unsigned char*>(VirtualAlloc(reinterpret_cast<void*>(probe), 0x10000 * 2, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(code_area && thunks, "code memory");
    unsigned char* capture = code_area;
    unsigned char* enter_at = emit_capture(capture) + 16;

    std::mt19937_64 rng(0x5a17);
    std::vector<std::uint64_t> values = {2, 3, 4, 5, 8, 9, 15, 16, 17, 24, 25, 26, 99, 100, 101, 1ull << 31, (1ull << 32) - 1,
                                         1ull << 32, 1ull << 62, (1ull << 62) + 1, 0x7fffffffffffffffull, 0x7ffffffffffffffeull,
                                         9223372030926249001ull, 9223372030926249000ull, 9223372030926249002ull};
    for (std::uint64_t r : {3037000499ull, 3037000498ull, 1000000ull, 46341ull, 65535ull, 65536ull})
        for (std::int64_t d : {-1, 0, 1}) values.push_back(r * r + d);
    for (int i = 0; i < 400; ++i) values.push_back(rng() >> (rng() % 62 + 1) | 2);

    std::size_t thunk_used = 0;
    std::uint64_t compared = 0;
    for (std::size_t i = 0; i < L.count; ++i) {
        const smt::IsqrtSite& s = L.sites[i];
        unsigned char* loop = image + s.loop;
        unsigned char* exit = image + s.exit;
        unsigned char* thunk = thunks + thunk_used;
        thunk_used += smt::build_isqrt_thunk(thunk, reinterpret_cast<std::uintptr_t>(thunk), loop, s.body_length, s.n, s.x,
                                             reinterpret_cast<std::uintptr_t>(exit));
        thunk_used = (thunk_used + 15) & ~std::size_t{15};
        check(thunk_used < 0x20000, "thunk space");
        // The exit's first bytes become a jump to the capture stub (the code after the loop is not under test).
        unsigned char exit_saved[5]; std::memcpy(exit_saved, exit, 5);
        put_jump(exit, capture);
        unsigned char* e_loop = enter_at; unsigned char* e_thunk = emit_enter(e_loop, reinterpret_cast<std::uint64_t>(loop));
        unsigned char* e_end = emit_enter(e_thunk, reinterpret_cast<std::uint64_t>(thunk));
        FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
        for (std::uint64_t n : values) {
            for (int r = 0; r < 16; ++r) in_regs.gpr[r] = 0x1111111111111111ull * (r + 1) ^ n;
            in_regs.gpr[s.n] = n;
            in_regs.gpr[s.x] = n / 2;
            Regs a{}, b{};
            reinterpret_cast<Enter>(e_loop)(); a = out_regs;
            reinterpret_cast<Enter>(e_thunk)(); b = out_regs;
            for (int r = 0; r < 16; ++r)
                if (r != 4 && a.gpr[r] != b.gpr[r]) { std::fprintf(stderr, "site %zu (%#llx) n=%llu: register %d differs\n", i, (unsigned long long)s.loop, (unsigned long long)n, r); check(false, "every register equal"); }
            check((a.flags & flag_mask) == (b.flags & flag_mask), "the flags equal");
            check(a.gpr[s.p] == isqrt_ref(n), "the loop computes floor(sqrt(n))");
            ++compared;
        }
        std::memcpy(exit, exit_saved, 5);
        (void)e_end;
    }

    // The arithmetic alone, through the first site's thunk.
    const smt::IsqrtSite& s0 = L.sites[0];
    unsigned char* exit0 = image + s0.exit;
    put_jump(exit0, capture);
    unsigned char* thunk0 = thunks;  // the first site's thunk
    unsigned char* e0 = emit_enter(enter_at, reinterpret_cast<std::uint64_t>(thunk0));
    unsigned char* eloop0 = e0;
    emit_enter(eloop0, reinterpret_cast<std::uint64_t>(image + s0.loop));
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    auto thunk_root = [&](std::uint64_t n) {
        in_regs.gpr[s0.n] = n; in_regs.gpr[s0.x] = n / 2;
        reinterpret_cast<Enter>(enter_at)();
        return out_regs.gpr[s0.p];
    };
    std::uint64_t exhaustive = 0;
    for (std::uint64_t n = 2; n < (1ull << 24); ++n, ++exhaustive)
        if (thunk_root(n) != isqrt_ref(n)) { std::fprintf(stderr, "n=%llu\n", (unsigned long long)n); check(false, "exhaustive below 2^24"); }
    std::uint64_t randoms = 0;
    for (; randoms < 100000000ull; ++randoms) {
        const std::uint64_t n = (rng() >> 1) | 2;
        const std::uint64_t r = thunk_root(n);
        if (!(static_cast<unsigned __int128>(r) * r <= n && static_cast<unsigned __int128>(r + 1) * (r + 1) > n)) {
            std::fprintf(stderr, "n=%llu r=%llu\n", (unsigned long long)n, (unsigned long long)r); check(false, "10^8 random values");
        }
    }

    // Microbenchmark: the engine's loop against the thunk on movement-sized distances (squared values near 2^40).
    auto time_it = [&](unsigned char* entry) {
        std::mt19937_64 g(7);
        const auto t0 = std::chrono::steady_clock::now();
        std::uint64_t sink = 0;
        for (int i = 0; i < 2000000; ++i) {
            in_regs.gpr[s0.n] = (g() >> 24) | 2; in_regs.gpr[s0.x] = in_regs.gpr[s0.n] / 2;
            reinterpret_cast<Enter>(entry)(); sink += out_regs.gpr[s0.p];
        }
        const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 2000000;
        return std::make_pair(ns, sink);
    };
    const auto loop_time = time_it(eloop0), thunk_time = time_it(enter_at);
    check(loop_time.second == thunk_time.second, "the benchmark's roots agree");
    std::printf("exact square root on %s: %zu sites, %llu loop-vs-thunk runs equal in every register and flag; exhaustive "
                "below 2^24 (%llu) and 10^8 random 64-bit values exact; loop %.1f ns, thunk %.1f ns per root (harness included)\n",
                argv[1], static_cast<std::size_t>(L.count), (unsigned long long)compared, (unsigned long long)exhaustive,
                loop_time.first, thunk_time.first);
    return 0;
}
