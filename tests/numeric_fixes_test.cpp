// Numeric fixes (second mask word: Feature2::numeric_resource_amount; from stellaris-engine-fixes by Anodarai, MIT,
// resource_amount_rounding, re-implemented). Usage:
//     numeric_fixes_test <build-id> <numeric_fixes.bin>
//
// CEconomyCountryModule::AddResource is laid out at its own RVA in a reserved fake image, so the instructions that run
// are the engine's own. Its two windows run alone: the situation branch (division by 100000, the narrowing, the
// multiply back into r9) and the stockpile branch (the same, added to the stockpile entry the resource indexes). Plain
// they must equal the engine's int32 narrowing, patched through the production path (numeric_fix_patches and
// apply_live_patches) the exact 64-bit result, over random and extreme amounts. Restored, plain again. Deliberate
// mutations of the patch must be caught.
#include <windows.h>
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include "numeric_fixes.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <vector>

static void check(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); } }

extern "C" {
std::int64_t nf_run_situation(std::int64_t amount, const void* window);
void nf_run_stockpile(std::int64_t amount, const void* resource, const void* frame, const void* window);
}

asm(R"(
.intel_syntax noprefix
.text
.globl nf_run_situation
nf_run_situation:
    push rbx
    sub rsp, 0x20
    mov rbx, rcx
    xor r9d, r9d
    call rdx
    mov rax, r9
    add rsp, 0x20
    pop rbx
    ret

.globl nf_run_stockpile
nf_run_stockpile:
    push rbx
    push rsi
    push rbp
    sub rsp, 0x20
    mov rbx, rcx
    mov rsi, rdx
    mov rbp, r8
    call r9
    add rsp, 0x20
    pop rbp
    pop rsi
    pop rbx
    ret
.att_syntax prefix
)");

namespace {
std::int64_t whole(std::int64_t amount) { return amount / 100000; }  // the engine's division: towards zero
std::int64_t narrowed(std::int64_t amount) { return static_cast<std::int64_t>(static_cast<std::int32_t>(whole(amount))) * 100000; }
std::int64_t wide(std::int64_t amount) { return whole(amount) * 100000; }
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: numeric_fixes_test <build-id> <numeric_fixes.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const auto& l = build->numeric_fixes;
    const std::uint64_t feature = smt::bit(smt::Feature2::numeric_resource_amount);
    check((build->features2 & feature) && l.add_resource.size && l.lengths[0] == 2 && l.lengths[1] == 3, "build offers the fix");

    std::ifstream file(argv[2], std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 20 && std::memcmp(data.data(), "SMTNUM01", 8) == 0, "fixture header");
    std::uint32_t count, rva, size;
    std::memcpy(&count, data.data() + 8, 4);
    std::memcpy(&rva, data.data() + 12, 4);
    std::memcpy(&size, data.data() + 16, 4);
    check(count == 1 && rva == l.add_resource.rva && size == l.add_resource.size && data.size() == 20 + size, "one routine, AddResource");
    auto* base = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x3400000, MEM_RESERVE, PAGE_NOACCESS));
    check(base != nullptr, "reserve the fake image");
    const std::uintptr_t low = rva & ~std::uintptr_t{0xfff}, high = (rva + size + 0xfff) & ~std::uintptr_t{0xfff};
    check(VirtualAlloc(base + low, high - low, MEM_COMMIT, PAGE_EXECUTE_READWRITE) == base + low, "commit the routine");
    std::memcpy(base + rva, data.data() + 20, size);
    check(smt::routine_matches(l.add_resource, base + rva, size), "the reviewed routine");

    // The production checks.
    check(smt::numeric_fixes_match(base, l, feature), "the routine and sites hold their reviewed bytes");
    check(smt::numeric_fixes_match(base, l, 0), "no feature, nothing checked");
    check(!smt::numeric_fixes_match(base + 1, l, feature), "a moved image is refused");
    {
        smt::NumericFixesLayout wrong = l;
        wrong.original[1][2] ^= 1;
        check(!smt::numeric_fixes_match(base, wrong, feature), "a site that does not hold its original bytes is refused");
        wrong = l;
        wrong.sites[0] = l.add_resource.rva + l.add_resource.size;
        check(!smt::numeric_fixes_match(base, wrong, feature), "a site outside the routine is refused");
        base[rva + 0x20] ^= 1;
        check(!smt::numeric_fixes_match(base, l, feature), "a changed routine is refused");
        base[rva + 0x20] ^= 1;
    }
    smt::LivePatch patches[2];
    check(smt::numeric_fix_patches(base, l, 0, patches) == 0 && smt::numeric_fix_patches(base, l, feature, patches) == 2, "two patches");

    // The windows end where the branches leave the arithmetic: a ret is put there (outside both patch sites).
    const std::uintptr_t situation = l.sites[0] - 27, situation_end = situation + 36;
    const std::uintptr_t stockpile = l.sites[1] - 42, stockpile_end = stockpile + 55;
    check(base[situation] == 0x48 && base[situation + 1] == 0xb8 && base[stockpile] == 0x48 && base[stockpile + 1] == 0xb8,
          "both windows start at the division's constant");
    base[situation_end] = 0xc3;
    base[stockpile_end] = 0xc3;
    FlushInstructionCache(GetCurrentProcess(), base + rva, size);

    // The stockpile branch reads movsxd r8,[rsi+8] (the resource's index), then [[rbp]] (the stockpile array).
    std::int64_t stockpile_values[8] = {};
    std::int64_t* array = stockpile_values;
    std::int64_t** holder = &array;
    unsigned char resource[16] = {};
    const std::int32_t index = 5;
    std::memcpy(resource + 8, &index, 4);

    std::mt19937_64 rng(42);
    std::vector<std::int64_t> amounts = {0, 1, -1, 99999, 100000, -100000, 199999, -199999, 2147483647LL * 100000,
                                         2147483648LL * 100000, 2147483648LL * 100000 - 1, -2147483648LL * 100000,
                                         -2147483649LL * 100000, 4294967296LL * 100000 + 12345, std::numeric_limits<std::int64_t>::max(),
                                         std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::min() + 1};
    for (int i = 0; i < 20000; ++i) {
        const int shift = static_cast<int>(rng() % 63);
        const auto v = static_cast<std::int64_t>(rng() >> shift);
        amounts.push_back(rng() & 1 ? v : -v);
    }
    std::size_t overflowing = 0;
    for (std::int64_t a : amounts) overflowing += narrowed(a) != wide(a);
    check(overflowing > 1000, "the amounts include many above the int32 range");

    auto run_all = [&](bool expect_wide, const char* why) {
        for (std::int64_t a : amounts) {
            const std::int64_t want = expect_wide ? wide(a) : narrowed(a);
            check(nf_run_situation(a, base + situation) == want, why);
            stockpile_values[index] = 7;
            nf_run_stockpile(a, resource, &holder, base + stockpile);
            check(stockpile_values[index] == static_cast<std::int64_t>(7 + static_cast<std::uint64_t>(want)), why);
        }
    };
    run_all(false, "plain: the engine narrows the whole units to int32 on both branches");
    check(smt::apply_live_patches(patches, 2), "write both patches");
    check(std::memcmp(base + l.sites[0], l.patched[0], 2) == 0 && std::memcmp(base + l.sites[1], l.patched[1], 3) == 0, "patched bytes");
    run_all(true, "patched: both branches keep all 64 bits");
    check(smt::apply_live_patches(patches, 2, true), "restore both patches");
    run_all(false, "restored: the engine's narrowing again");

    // Mutations: each patch alone, and wrong replacement bytes.
    int caught = 0, tried = 0;
    auto differs = [&](void) {
        for (std::int64_t a : amounts) {
            if (nf_run_situation(a, base + situation) != wide(a)) return true;
            stockpile_values[index] = 0;
            nf_run_stockpile(a, resource, &holder, base + stockpile);
            if (stockpile_values[index] != wide(a)) return true;
        }
        return false;
    };
    for (std::size_t only = 0; only < 2; ++only) {
        ++tried;
        check(smt::apply_live_patches(&patches[only], 1), "write one patch");
        caught += differs();
        check(smt::apply_live_patches(&patches[only], 1, true), "restore it");
    }
    const std::uint8_t sign_extend[3] = {0x48, 0x63, 0xc0};  // movsxd rax,eax: still narrows
    const std::uint8_t zero_extend[3] = {0x8b, 0xc2, 0x90};  // mov eax,edx: drops the sign
    for (const std::uint8_t* bytes : {sign_extend, zero_extend}) {
        ++tried;
        smt::LivePatch wrong[2] = {patches[0], patches[1]};
        wrong[1].patched = bytes;
        check(smt::apply_live_patches(wrong, 2), "write a wrong patch");
        caught += differs();
        check(smt::apply_live_patches(wrong, 2, true), "restore it");
    }
    check(caught == tried, "every mutation is caught");
    check(std::memcmp(base + l.sites[0], l.original[0], 2) == 0 && std::memcmp(base + l.sites[1], l.original[1], 3) == 0,
          "the sites hold their original bytes again");
    std::printf("numeric_fixes_test: passed (%zu amounts, %zu beyond int32 whole units; %d of %d mutations caught)\n",
                amounts.size(), overflowing, caught, tried);
    return 0;
}
