// Self-location's matcher (src/self_locate.cpp) on a real executable: the executable is mapped as the loader would map
// it (each section at its offset, relocated to this copy; nothing of it runs), a reviewed build's plan is matched against
// it, and the rows and every address the rows hold are printed. tests/test_self_locate.py compares them with the reference
// matcher's (tools/self_locate.py) and, on a reviewed executable, with its reviewed manifest; it also times the match.
//
// Usage: self_locate_test.exe <stellaris.exe> <plan build id>
// Output: "match <plan> <located> <all yes|no> <milliseconds>", one "row <name> <result> <routine rva> <candidates>
// <first difference|none>"
// per row, one "address <old> <new|none>" per address of every row, and one "tls <old> <new>" per TLS offset the plan's
// fingerprints hold that the match mapped, and one "line <old> <new>" per source line the adapter copies.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "self_locate.hpp"
#include "adapters/self_locate.generated.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <vector>

namespace {
[[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::exit(1);
}

// The executable mapped as the loader would map it: sections at their offsets, then its base relocations applied.
unsigned char* map_image(const std::vector<unsigned char>& file, std::uint32_t* size) {
    if (file.size() < 0x1000) fail("the executable is too small");
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 4096) fail("not a PE file");
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) fail("not a 64-bit PE file");
    *size = nt->OptionalHeader.SizeOfImage;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, *size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!image) fail("no memory for the image");
    std::memcpy(image, file.data(), nt->OptionalHeader.SizeOfHeaders);
    const auto* sections = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& s = sections[i];
        std::size_t bytes = s.SizeOfRawData;
        if (s.Misc.VirtualSize && s.Misc.VirtualSize < bytes) bytes = s.Misc.VirtualSize;
        if (s.VirtualAddress + bytes > *size || s.PointerToRawData + bytes > file.size()) fail("a section outside the file");
        std::memcpy(image + s.VirtualAddress, file.data() + s.PointerToRawData, bytes);
    }
    const auto& relocations = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    const std::int64_t delta = reinterpret_cast<std::int64_t>(image) - static_cast<std::int64_t>(nt->OptionalHeader.ImageBase);
    for (std::uint32_t at = 0; at + sizeof(IMAGE_BASE_RELOCATION) <= relocations.Size;) {
        const auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(image + relocations.VirtualAddress + at);
        if (block->SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION)) break;
        const auto* entries = reinterpret_cast<const std::uint16_t*>(block + 1);
        const std::size_t count = (block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / 2;
        for (std::size_t k = 0; k < count; ++k) {
            if ((entries[k] >> 12) != IMAGE_REL_BASED_DIR64) continue;
            std::int64_t value;
            std::memcpy(&value, image + block->VirtualAddress + (entries[k] & 0xfff), 8);
            value += delta;
            std::memcpy(image + block->VirtualAddress + (entries[k] & 0xfff), &value, 8);
        }
        at += block->SizeOfBlock;
    }
    return image;
}

const char* result_name(smt::self_locate::RowResult r) {
    using R = smt::self_locate::RowResult;
    switch (r) {
        case R::located: return "located";
        case R::located_normalised: return "located_normalised";
        case R::bytes_differ: return "bytes_differ";
        case R::not_unique: return "not_unique";
        case R::references_disagree: return "references_disagree";
        case R::address_unresolved: return "address_unresolved";
        case R::not_reached: return "not_reached";
    }
    return "?";
}
}

int main(int argc, char** argv) {
    if (argc != 3) fail("usage: self_locate_test <stellaris.exe> <plan build id>");
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) fail("cannot read the executable");
    std::vector<unsigned char> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const smt::self_locate::Plan* plan = nullptr;
    for (std::size_t p = 0; p < smt::adapters::self_locate_plan_count; ++p)
        if (std::strcmp(smt::adapters::self_locate_plans[p].build, argv[2]) == 0) plan = &smt::adapters::self_locate_plans[p];
    if (!plan) fail("no plan for that build");
    std::uint32_t size = 0;
    unsigned char* image = map_image(file, &size);
    const auto begin = std::chrono::steady_clock::now();
    smt::self_locate::Match* match = smt::self_locate::match_image(*plan, {image, size});
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    if (!match) fail("the image could not be matched");
    std::printf("match %s %u %s %.0f\n", plan->build, smt::self_locate::match_located(match),
                smt::self_locate::match_all(match) ? "yes" : "no", ms);
    const smt::self_locate::RowOutcome* rows = nullptr;
    const std::uint32_t n = smt::self_locate::match_rows(match, &rows);
    for (std::uint32_t r = 0; r < n; ++r)
        if (rows[r].first_difference != 0xffffffffu)
            std::printf("row %s %s %#x %u %#x\n", rows[r].name, result_name(rows[r].result), rows[r].routine_rva,
                        rows[r].candidates, rows[r].first_difference);
        else
            std::printf("row %s %s %#x %u none\n", rows[r].name, result_name(rows[r].result), rows[r].routine_rva,
                        rows[r].candidates);
    std::set<std::uint32_t> seen;
    for (std::uint32_t r = 0; r < plan->row_count; ++r) {
        const auto& row = plan->rows[r];
        for (std::uint32_t k = 0; k < row.address_count; ++k) {
            const std::uint32_t old = plan->row_addresses[row.address_begin + k];
            if (!seen.insert(old).second) continue;
            std::int64_t now = 0;
            if (smt::self_locate::match_resolve(match, old, &now)) std::printf("address %#x %#llx\n", old, static_cast<unsigned long long>(now));
            else std::printf("address %#x none\n", old);
        }
    }
    std::set<std::uint32_t> offsets;
    for (std::uint32_t i = 0; i < plan->fingerprint_count; ++i) {
        const auto& fp = plan->fingerprints[i];
        for (std::uint32_t k = 0; k < fp.field_count; ++k) {
            const auto& f = plan->fields[fp.field_begin + k];
            if (f.kind == static_cast<std::uint8_t>(smt::self_locate::Kind::tls)) offsets.insert(f.value);
        }
    }
    for (std::uint32_t old : offsets) {
        std::uint32_t now = 0;
        if (smt::self_locate::match_tls(match, old, &now)) std::printf("tls %#x %#x\n", old, now);
    }
    std::set<std::uint32_t> copied;
    for (std::uint32_t s = 0; s < plan->line_site_count; ++s) copied.insert(plan->line_sites[s].old);
    for (std::uint32_t old : copied) {
        std::uint32_t now = 0;
        if (smt::self_locate::match_line(match, old, &now)) std::printf("line %#x %#x\n", old, now);
        else std::printf("line %#x none\n", old);
    }
    smt::self_locate::match_free(match);
    return 0;
}
