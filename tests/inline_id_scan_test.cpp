// Feature inline_id_scan (second word, bit 10): every inlined id search of the build, run for real at its own address in
// a fake image that holds its routine (the fixture), against the thunk the DLL builds for it. Each run enters the loop
// with every general register seeded and xmm0, xmm1 loaded; an int3 at FOUND and at EXIT stops it, and a vectored
// handler records every general register, the flags, xmm0 and xmm1 there. The thunk must leave exactly the same at the
// same exit. The ids sit at the end of a page followed by one that cannot be read, so a read past the last slot the loop
// reads (the count, or its first slot when it starts at or past the count) faults and fails the test. The states: 1 to
// 300 ids, the key absent, first, last, in the middle or repeated, the search starting at 0, inside, at the count or past
// it, the upper halves of the 32-bit registers random. The two counted sites' thunks must count every search. Then the
// patches through prepare_id_scan_patches and apply_live_patches: the jumps written, every site run through them (the
// counted sites' totals growing by exactly their runs), and put back; a changed routine and a patch of ours inside a
// loop are refused, one elsewhere in a routine is not.
// Usage: inline_id_scan_test.exe <build-id> <inline_id_scan.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "code_patch.hpp"
#include "inline_id_scan.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

extern "C" {
std::uint64_t id_scan_saved_rsp = 0;
void id_scan_enter(const void* target, const std::uint64_t* regs, const std::uint8_t* xmm);
void id_scan_landing();
}
// id_scan_enter: saves the callee-saved registers and rsp, loads xmm0 and xmm1, pushes the target, loads every general
// register but rsp from regs[16] and returns into the target. id_scan_landing (where the handler sends an exit) puts rsp
// and the callee-saved registers back and returns to id_scan_enter's caller.
asm(R"(
    .text
    .globl id_scan_enter
    .globl id_scan_landing
    .intel_syntax noprefix
id_scan_enter:
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 0x28
    mov [rip + id_scan_saved_rsp], rsp
    movdqu xmm0, [r8]
    movdqu xmm1, [r8 + 16]
    push rcx
    mov rax, [rdx + 0x00]
    mov rcx, [rdx + 0x08]
    mov rbx, [rdx + 0x18]
    mov rbp, [rdx + 0x28]
    mov rsi, [rdx + 0x30]
    mov rdi, [rdx + 0x38]
    mov r8, [rdx + 0x40]
    mov r9, [rdx + 0x48]
    mov r10, [rdx + 0x50]
    mov r11, [rdx + 0x58]
    mov r12, [rdx + 0x60]
    mov r13, [rdx + 0x68]
    mov r14, [rdx + 0x70]
    mov r15, [rdx + 0x78]
    mov rdx, [rdx + 0x10]
    ret
id_scan_landing:
    mov rsp, [rip + id_scan_saved_rsp]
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

struct Capture {
    DWORD code = 0;
    std::uintptr_t at = 0;
    std::uint64_t gpr[16]{};
    std::uint64_t flags = 0;
    M128A xmm0{}, xmm1{};
};
static Capture capture;
alignas(64) static std::uint64_t test_hits[64][8];

static LONG CALLBACK handler(EXCEPTION_POINTERS* e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_BREAKPOINT && code != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = e->ContextRecord;
    capture.code = code;
    capture.at = reinterpret_cast<std::uintptr_t>(e->ExceptionRecord->ExceptionAddress);
    const DWORD64 regs[16] = {c->Rax, c->Rcx, c->Rdx, c->Rbx, c->Rsp, c->Rbp, c->Rsi, c->Rdi,
                              c->R8, c->R9, c->R10, c->R11, c->R12, c->R13, c->R14, c->R15};
    for (int k = 0; k < 16; ++k) capture.gpr[k] = regs[k];
    capture.flags = c->EFlags;
    capture.xmm0 = c->FltSave.XmmRegisters[0];
    capture.xmm1 = c->FltSave.XmmRegisters[1];
    c->Rip = reinterpret_cast<DWORD64>(&id_scan_landing);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static Capture run(const void* target, const std::uint64_t (&regs)[16], const std::uint8_t (&xmm)[32]) {
    capture = Capture{};
    id_scan_enter(target, regs, xmm);
    return capture;
}

static const char* const names[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                      "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};

static void same(const Capture& a, const Capture& b, const smt::IdScanSite& s, std::uint32_t n, std::uint32_t i0) {
    char what[160];
    std::snprintf(what, sizeof what, "site %#llx n=%u i0=%u", static_cast<unsigned long long>(s.loop), n, i0);
    if (a.code != EXCEPTION_BREAKPOINT || b.code != EXCEPTION_BREAKPOINT) {
        std::fprintf(stderr, "%s: the loop stopped with %#lx, the thunk with %#lx\n", what, a.code, b.code);
        check(false, "a run faulted (a read past the slots the loop reads)");
    }
    if (a.at != b.at) { std::fprintf(stderr, "%s\n", what); check(false, "the thunk left by another exit"); }
    for (int k = 0; k < 16; ++k)
        if (a.gpr[k] != b.gpr[k]) {
            std::fprintf(stderr, "%s: %s loop %#llx thunk %#llx\n", what, names[k], static_cast<unsigned long long>(a.gpr[k]),
                         static_cast<unsigned long long>(b.gpr[k]));
            check(false, "a register differs");
        }
    if ((a.flags & 0x8d5) != (b.flags & 0x8d5)) { std::fprintf(stderr, "%s\n", what); check(false, "the flags differ"); }
    if (std::memcmp(&a.xmm0, &b.xmm0, 16) || std::memcmp(&a.xmm1, &b.xmm1, 16)) {
        std::fprintf(stderr, "%s\n", what);
        check(false, "xmm0 or xmm1 differs");
    }
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: inline_id_scan_test <build-id> <inline_id_scan.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features2 & smt::bit(smt::Feature2::inline_id_scan)), "the build offers inline_id_scan");
    const smt::IdScanLayout& L = build->inline_id_scan;
    check(L.count >= 100 && L.count <= smt::id_scan_site_capacity, "the build lists its id search sites");

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private fixture");
    char magic[8];
    std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTIDS01", 8) && std::fread(&routines, 4, 1, input) == 1,
          "fixture header");
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "the fake image");
    for (std::uint32_t r = 0; r < routines; ++r) {
        std::uint64_t rva = 0;
        std::uint32_t size = 0;
        check(std::fread(&rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && rva + size <= build->image_size,
              "routine header");
        check(std::fread(image + rva, 1, size, input) == size, "routine bytes");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(smt::id_scan_sites_match(image, L), "every site's routine holds its reviewed bytes");
    {
        const smt::IdScanSite& s = L.sites[0];
        image[s.loop + s.inc_off] ^= 1;
        check(!smt::id_scan_sites_match(image, L), "a changed routine is refused");
        image[s.loop + s.inc_off] ^= 1;
        // A patch of ours inside a loop is refused (its bytes go into the thunk); one elsewhere in the routine is not.
        std::uint8_t inside_before[2], outside_before[2];
        const std::uint8_t two_nops[2] = {0x66, 0x90};
        std::memcpy(inside_before, image + s.loop + s.inc_off, 2);
        const smt::LivePatch inside{image + s.loop + s.inc_off, 2, inside_before, two_nops};
        check(smt::apply_live_patches(&inside, 1), "write a patch of ours inside a loop");
        check(!smt::id_scan_sites_match(image, L), "a patch of ours inside a loop is refused");
        check(smt::apply_live_patches(&inside, 1, true), "that patch put back");
        const std::uintptr_t elsewhere = s.loop > s.routine.rva + 2 ? s.routine.rva : s.exit + 8;
        std::memcpy(outside_before, image + elsewhere, 2);
        const smt::LivePatch outside{image + elsewhere, 2, outside_before, two_nops};
        check(smt::apply_live_patches(&outside, 1), "write a patch of ours elsewhere in a site's routine");
        check(smt::id_scan_sites_match(image, L), "the routine is checked beneath this DLL's own patches");
        check(smt::apply_live_patches(&outside, 1, true) && smt::id_scan_sites_match(image, L), "that patch put back");
    }

    check(AddVectoredExceptionHandler(1, handler) != nullptr, "the exception handler");
    // The ids: the last slot the loop may read is at the end of a page; the next page cannot be read.
    auto* ids_area = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x3000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    DWORD old = 0;
    check(ids_area && VirtualProtect(ids_area + 0x2000, 0x1000, PAGE_NOACCESS, &old), "the ids' pages");
    auto* thunk = smt::allocate_code_page_near(reinterpret_cast<std::uintptr_t>(image) + L.sites[0].loop);
    check(thunk != nullptr, "a code page near the image");
    std::mt19937_64 rng(0x1d5);
    std::uint64_t states = 0, found_exits = 0, exit_exits = 0, counted_sites = 0;
    std::vector<std::uint64_t> sizes = {1, 2, 3, 4, 5, 7, 8, 9, 11, 12, 13, 15, 16, 17, 23, 31, 32, 33, 64, 100, 255, 300};
    for (std::size_t si = 0; si < L.count; ++si) {
        const smt::IdScanSite& s = L.sites[si];
        check(!(s.found >= s.loop && s.found < s.exit), "FOUND lies outside the loop");
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(image);
        DWORD was = 0;
        check(VirtualProtect(thunk, 0x1000, PAGE_EXECUTE_READWRITE, &was) != 0, "the thunk page writable");
        std::memset(thunk, 0xcc, 0x1000);
        // The counted sites' thunks count into the test's own shards here.
        const int counted = si == L.counted[0] ? 0 : si == L.counted[1] ? 1 : -1;
        if (counted >= 0) std::memset(test_hits, 0, sizeof test_hits);
        const std::size_t length = smt::build_id_scan_thunk(thunk, reinterpret_cast<std::uintptr_t>(thunk), image + s.loop, s,
                                                            base + s.found, base + s.exit,
                                                            counted >= 0 ? static_cast<const void*>(test_hits) : nullptr);
        check(length <= smt::id_scan_thunk_max, "the thunk fits");
        FlushInstructionCache(GetCurrentProcess(), thunk, 0x1000);
        const std::uint8_t found_byte = image[s.found], exit_byte = image[s.exit];
        image[s.found] = 0xcc;
        image[s.exit] = 0xcc;
        FlushInstructionCache(GetCurrentProcess(), image + s.loop, s.exit - s.loop + 16);
        for (int t = 0; t < 160; ++t) {
            const std::uint32_t n = static_cast<std::uint32_t>(sizes[rng() % sizes.size()]);
            const std::uint32_t choice = static_cast<std::uint32_t>(rng() % 8);
            const std::uint32_t i0 = choice < 4 ? 0 : choice == 4 ? n - 1 : choice == 5 ? n : choice == 6 ? n + 1
                                                    : static_cast<std::uint32_t>(rng() % n);
            const std::uint32_t slots = n > i0 + 1 ? n : i0 + 1;
            auto* ids = reinterpret_cast<std::int32_t*>(ids_area + 0x2000) - slots;
            const std::int32_t key = static_cast<std::int32_t>(rng() % 40) + 1;
            for (std::uint32_t j = 0; j < slots; ++j) {
                std::int32_t v = static_cast<std::int32_t>(rng() % 40);
                ids[j] = v == key ? key + 1 : v;
            }
            const std::uint32_t place = static_cast<std::uint32_t>(rng() % 6);
            if (place == 1) ids[0] = key;
            if (place == 2) ids[n - 1] = key;
            if (place == 3) ids[rng() % slots] = key;
            if (place == 4) { ids[rng() % slots] = key; ids[rng() % slots] = key; }
            if (place == 5) ids[i0 < slots ? i0 : 0] = key;
            std::uint64_t regs[16];
            for (auto& r : regs) r = rng();
            regs[4] = 0;
            regs[s.a] = reinterpret_cast<std::uint64_t>(ids);
            regs[s.k] = (rng() << 32) | static_cast<std::uint32_t>(key);
            regs[s.n] = (rng() << 32) | n;
            regs[s.i] = (rng() << 32) | i0;
            std::uint8_t xmm[32];
            for (auto& x : xmm) x = static_cast<std::uint8_t>(rng());
            const Capture loop = run(image + s.loop, regs, xmm);
            const Capture fast = run(thunk, regs, xmm);
            same(loop, fast, s, n, i0);
            ++states;
            (loop.at == base + s.found ? found_exits : exit_exits) += 1;
        }
        image[s.found] = found_byte;
        image[s.exit] = exit_byte;
        if (counted >= 0) {
            std::uint64_t total = 0;
            for (const auto& shard : test_hits) total += shard[0];
            check(total == 160, "a counted site's thunk counts every search, one thread on its own shard");
            ++counted_sites;
        }
    }
    check(counted_sites == 2, "both counted sites run");
    check(found_exits > 1000 && exit_exits > 1000, "both exits taken often");
    std::printf("loops against their thunks: %zu sites, %llu states (%llu at FOUND, %llu at EXIT), every register, flag, "
                "xmm0 and xmm1 equal, no read past the loop's slots\n", static_cast<std::size_t>(L.count),
                static_cast<unsigned long long>(states), static_cast<unsigned long long>(found_exits),
                static_cast<unsigned long long>(exit_exits));

    // The patches: written, every site run through its jump against the loop's own run, put back.
    check(smt::id_scan_sites_match(image, L), "the image is the reviewed one again");
    std::vector<smt::LivePatch> patches(smt::id_scan_site_capacity);
    const std::size_t count = smt::prepare_id_scan_patches(image, L, patches.data(), patches.size());
    check(count == L.count, "a patch for every site");
    std::vector<std::uint8_t> before(build->image_size);
    std::memcpy(before.data(), image, build->image_size);
    check(smt::apply_live_patches(patches.data(), count), "write every jump");
    std::uint64_t through = 0;
    for (std::size_t si = 0; si < L.count; ++si) {
        const smt::IdScanSite& s = L.sites[si];
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(image);
        check(image[s.loop] == 0xe9, "the loop starts with its jump");
        const std::uint8_t found_byte = image[s.found], exit_byte = image[s.exit];
        const int counted = si == L.counted[0] ? 0 : si == L.counted[1] ? 1 : -1;
        const std::uint64_t hits_before = counted >= 0 ? smt::id_scan_hits(static_cast<std::size_t>(counted)) : 0;
        for (int t = 0; t < 20; ++t) {
            const std::uint32_t n = static_cast<std::uint32_t>(sizes[rng() % sizes.size()]);
            auto* ids = reinterpret_cast<std::int32_t*>(ids_area + 0x2000) - n;
            const std::int32_t key = 7;
            for (std::uint32_t j = 0; j < n; ++j) ids[j] = static_cast<std::int32_t>(rng() % 9);
            std::uint64_t regs[16];
            for (auto& r : regs) r = rng();
            regs[4] = 0;
            regs[s.a] = reinterpret_cast<std::uint64_t>(ids);
            regs[s.k] = (rng() << 32) | static_cast<std::uint32_t>(key);
            regs[s.n] = (rng() << 32) | n;
            regs[s.i] = rng() << 32;
            std::uint8_t xmm[32];
            for (auto& x : xmm) x = static_cast<std::uint8_t>(rng());
            // The loop's own run, from the bytes put back for a moment; then the same state through the jump.
            std::uint8_t jump[8];
            std::memcpy(jump, image + s.loop, s.cover);
            std::memcpy(image + s.loop, before.data() + s.loop, s.cover);
            image[s.found] = 0xcc;
            image[s.exit] = 0xcc;
            FlushInstructionCache(GetCurrentProcess(), image + s.loop, s.exit - s.loop + 16);
            const Capture loop = run(image + s.loop, regs, xmm);
            std::memcpy(image + s.loop, jump, s.cover);
            FlushInstructionCache(GetCurrentProcess(), image + s.loop, s.cover);
            const Capture fast = run(image + s.loop, regs, xmm);
            image[s.found] = found_byte;
            image[s.exit] = exit_byte;
            same(loop, fast, s, n, 0);
            ++through;
        }
        if (counted >= 0)
            check(smt::id_scan_hits(static_cast<std::size_t>(counted)) == hits_before + 20,
                  "a counted site's searches through its written jump are counted in the activity line's total");
    }
    check(smt::id_scan_hits(0) == 20 && smt::id_scan_hits(1) == 20 && smt::id_scan_hits(2) == 0,
          "each counted site's total is its own");
    check(smt::apply_live_patches(patches.data(), count, true), "put every jump back");
    check(std::memcmp(before.data(), image, build->image_size) == 0 && smt::id_scan_sites_match(image, L),
          "the image is the reviewed one again");
    std::printf("PASS inline_id_scan: %llu states against the thunks, %llu through the written jumps; the jumps put back; "
                "game was not launched\n", static_cast<unsigned long long>(states), static_cast<unsigned long long>(through));
    return 0;
}
