// Feature modifier_mark_once (second word, bit 12): the five routines that mark a modifier definition as used,
// extracted from the installed executable and placed at their RVAs in a fake image; each mark site patched by the real
// preparation and writer, and run through its thunk with every general register loaded, until the instruction after
// the site. It fails unless:
//   - a definition whose mark is clear gets it, with every other bit kept, as the engine's own `or` leaves it;
//   - a definition whose mark is set is not written at all (its page is read-only for that run, so a store faults);
//   - every general register leaves the site as it came in;
//   - a changed routine byte, a changed site, a SIB the thunk does not take or a site outside its routine is refused,
//     and each site holds its reviewed bytes again once restored.
// Usage: modifier_mark_once_test.exe <build-id> <modifier_mark_once.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include "modifier_mark_once.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}

static unsigned char* image = nullptr;
static std::size_t image_size = 0;

// ---- the harness: every general register from mm_in, a jump to the site, and at the instruction after it every
// register into mm_out ------------------------------------------------------------------------------------------------
extern "C" {
std::uint64_t mm_in[16], mm_out[16], mm_saved_rsp = 0;
const void* mm_target = nullptr;
}
extern "C" __attribute__((naked)) void mm_enter() {
    asm volatile(
        "pushq %rbx\n\tpushq %rbp\n\tpushq %rsi\n\tpushq %rdi\n\tpushq %r12\n\tpushq %r13\n\tpushq %r14\n\tpushq %r15\n\t"
        "subq $8, %rsp\n\t"
        "movq %rsp, mm_saved_rsp(%rip)\n\t"
        "movq mm_in+8(%rip), %rcx\n\tmovq mm_in+16(%rip), %rdx\n\tmovq mm_in+24(%rip), %rbx\n\t"
        "movq mm_in+40(%rip), %rbp\n\tmovq mm_in+48(%rip), %rsi\n\tmovq mm_in+56(%rip), %rdi\n\t"
        "movq mm_in+64(%rip), %r8\n\tmovq mm_in+72(%rip), %r9\n\tmovq mm_in+80(%rip), %r10\n\tmovq mm_in+88(%rip), %r11\n\t"
        "movq mm_in+96(%rip), %r12\n\tmovq mm_in+104(%rip), %r13\n\tmovq mm_in+112(%rip), %r14\n\tmovq mm_in+120(%rip), %r15\n\t"
        "movq mm_in(%rip), %rax\n\t"
        "jmpq *mm_target(%rip)\n\t");
}
extern "C" __attribute__((naked)) void mm_leave() {
    asm volatile(
        "movq %rax, mm_out(%rip)\n\tmovq %rcx, mm_out+8(%rip)\n\tmovq %rdx, mm_out+16(%rip)\n\tmovq %rbx, mm_out+24(%rip)\n\t"
        "movq %rsp, mm_out+32(%rip)\n\tmovq %rbp, mm_out+40(%rip)\n\tmovq %rsi, mm_out+48(%rip)\n\tmovq %rdi, mm_out+56(%rip)\n\t"
        "movq %r8, mm_out+64(%rip)\n\tmovq %r9, mm_out+72(%rip)\n\tmovq %r10, mm_out+80(%rip)\n\tmovq %r11, mm_out+88(%rip)\n\t"
        "movq %r12, mm_out+96(%rip)\n\tmovq %r13, mm_out+104(%rip)\n\tmovq %r14, mm_out+112(%rip)\n\tmovq %r15, mm_out+120(%rip)\n\t"
        "movq mm_saved_rsp(%rip), %rsp\n\t"
        "addq $8, %rsp\n\t"
        "popq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rdi\n\tpopq %rsi\n\tpopq %rbp\n\tpopq %rbx\n\t"
        "retq\n\t");
}
extern "C" void mm_enter();

static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx (data %#llx)\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at),
                 static_cast<unsigned long long>(info->ExceptionRecord->NumberParameters > 1 ? info->ExceptionRecord->ExceptionInformation[1] : 0));
    std::fflush(stderr);
    std::_Exit(1);
}

// Runs the code at `site` (patched or not) with the SIB's base and index naming `field`; returns the field after.
static std::uint32_t run_site(std::uint64_t site, std::uint8_t sib, std::uint32_t* field, std::uint64_t k) {
    for (int r = 0; r < 16; ++r) mm_in[r] = 0x1111111111111111ull * static_cast<std::uint64_t>(r + 1) ^ 0x5a5a00;
    const int base_reg = sib & 7, index_reg = (sib >> 3) & 7;
    mm_in[index_reg] = k;
    mm_in[base_reg] = reinterpret_cast<std::uint64_t>(field) - 0xa8 - k;
    mm_target = image + site;
    mm_enter();
    for (int r = 0; r < 16; ++r)
        if (r != 4) check(mm_out[r] == mm_in[r], "every general register leaves the site as it came in");
    return *field;
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: modifier_mark_once_test <build-id> <modifier_mark_once.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::modifier_mark_once)) != 0, "the build offers modifier_mark_once");
    const smt::ModifierMarkLayout& L = build->modifier_mark_once;
    image_size = build->image_size;
    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "allocate the fake image");

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private modifier mark fixture");
    char magic[8];
    std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTMMO01", 8) && std::fread(&count, 4, 1, input) == 1 &&
          count == L.count, "fixture header");
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint64_t rva = 0;
        std::uint32_t size = 0;
        check(std::fread(&rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        std::vector<unsigned char> bytes(size);
        check(std::fread(bytes.data(), 1, size, input) == size, "routine bytes");
        check(rva == L.sites[i].routine.rva && smt::routine_matches(L.sites[i].routine, bytes.data(), bytes.size()),
              "the fixture's routine is the build's");
        std::memcpy(image + rva, bytes.data(), size);
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);

    // The checks: the reviewed image passes; a changed byte anywhere in a routine, at a site, or a layout naming another
    // SIB, a scaled index, or a site past its routine is refused.
    check(smt::modifier_mark_sites_match(image, L), "the fake image holds the reviewed routines and sites");
    for (std::size_t i = 0; i < L.count; ++i) {
        const smt::ModifierMarkSite& s = L.sites[i];
        for (const std::uint64_t at : {s.routine.rva + 1, s.site + 2, s.site + 10, s.routine.rva + s.routine.size - 1}) {
            image[at] ^= 0x24;
            check(!smt::modifier_mark_sites_match(image, L), "a changed routine or site is refused");
            image[at] ^= 0x24;
        }
        smt::ModifierMarkLayout wrong = L;
        wrong.sites[i].sib ^= 0x01;
        check(!smt::modifier_mark_sites_match(image, wrong), "another SIB is refused");
        wrong = L;
        wrong.sites[i].sib |= 0x40;
        check(!smt::modifier_mark_sites_match(image, wrong), "a scaled index is refused");
        wrong = L;
        wrong.sites[i].site = s.routine.rva + s.routine.size - 5;
        check(!smt::modifier_mark_sites_match(image, wrong), "a site past its routine is refused");
    }

    smt::LivePatch patches[smt::modifier_mark_capacity];
    check(smt::prepare_modifier_mark(image, L, patches, smt::modifier_mark_capacity) == L.count, "the patches are prepared");
    std::vector<std::vector<unsigned char>> originals;
    for (std::size_t i = 0; i < L.count; ++i)
        originals.emplace_back(image + L.sites[i].site, image + L.sites[i].site + smt::modifier_mark_site_length);

    // One definition dword on its own page, so a store to it can be made to fault.
    auto* page = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(page != nullptr, "allocate the definition's page");
    auto* field = reinterpret_cast<std::uint32_t*>(page + 0x7a8);
    const std::uint32_t others[] = {0, 0x41, 0x80000001u, 0xdfffffffu};
    unsigned runs = 0;
    for (std::size_t i = 0; i < L.count; ++i) {
        const smt::ModifierMarkSite& s = L.sites[i];
        // The instruction after the site leaves to the harness: `jmp qword ptr [rip]` and mm_leave's address.
        unsigned char saved[14];
        std::memcpy(saved, image + s.site + smt::modifier_mark_site_length, 14);
        unsigned char* after = image + s.site + smt::modifier_mark_site_length;
        after[0] = 0xff; after[1] = 0x25; std::memset(after + 2, 0, 4);
        const void* leave = reinterpret_cast<const void*>(&mm_leave);
        std::memcpy(after + 6, &leave, 8);
        FlushInstructionCache(GetCurrentProcess(), image, image_size);
        for (const std::uint32_t other : others) {
            for (const std::uint64_t k : {std::uint64_t{0}, std::uint64_t{0x58}, std::uint64_t{0x2f0}}) {
                // The engine's own `or`, on a clear and on a set mark.
                check(!std::memcmp(image + s.site, originals[i].data(), originals[i].size()), "the site holds the engine's bytes");
                *field = other & ~0x20000000u;
                const std::uint32_t engine_clear = run_site(s.site, s.sib, field, k);
                *field = other | 0x20000000u;
                const std::uint32_t engine_set = run_site(s.site, s.sib, field, k);
                // Through the thunk.
                check(smt::apply_live_patches(&patches[i], 1), "the site is patched");
                *field = other & ~0x20000000u;
                check(run_site(s.site, s.sib, field, k) == engine_clear && engine_clear == (other | 0x20000000u),
                      "a clear mark is set, every other bit kept, as the engine sets it");
                *field = other | 0x20000000u;
                DWORD old = 0;
                check(VirtualProtect(page, 0x1000, PAGE_READONLY, &old) != 0, "make the definition read-only");
                const std::uint32_t thunk_set = run_site(s.site, s.sib, field, k);
                check(VirtualProtect(page, 0x1000, PAGE_READWRITE, &old) != 0, "make the definition writable again");
                check(thunk_set == engine_set, "a set mark is left as it is, and not written at all");
                check(smt::apply_live_patches(&patches[i], 1, true), "the site is restored");
                runs += 3;
            }
        }
        std::memcpy(after, saved, 14);
        check(!std::memcmp(image + s.site, originals[i].data(), originals[i].size()), "the site holds its reviewed bytes again");
    }
    FlushInstructionCache(GetCurrentProcess(), image, image_size);
    check(smt::modifier_mark_sites_match(image, L), "the image is the reviewed one again");
    std::printf("modifier_mark_once_test on %s: %zu mark sites; through each thunk a clear mark is set as the engine sets "
                "it and a set one is not written, every register kept, over %u runs; changed routines and sites refused\n",
                argv[1], L.count, runs);
    return 0;
}
