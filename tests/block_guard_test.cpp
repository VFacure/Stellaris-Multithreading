// Feature2::freed_block_guard (Balthazar, B-38): the diagnostic for the modded load crash, through the production heap
// hook entries (src/heap_swap.cpp) on mimalloc, with this executable standing in for the game's image.
//
// Checked: before the guard starts, every size is mimalloc's. Once it starts, sizes 193 to 224 and 3,585 bytes to 1 MiB
// get pages of their own and every other size stays mimalloc's; a guarded block is 16-aligned, zeroed, sized as asked and writable to its end;
// calloc of a guarded total is guarded; no freed address is ever handed out again. Then the 2026-11-29 crash, modelled:
// a 32-bit store of 0x1e87a at +0x80 of a freed 216-byte block must not reach any live block, and the log must name the
// storing instruction (inside this test's stale_write), the offset, the size, the value, and where the block was
// allocated and freed. A second instruction storing into the same freed block is caught too (the page is closed again
// after each step), a stale read sees zeros and is logged as a read, a store past a block's end is logged as an
// overflow, a second free is logged and ignored. The Star's later crashes, modelled: a store at +0xa80 of a freed 12 KiB
// block, and one past its end, repeats are counted. realloc out of the guard, inside it and to zero
// keeps the contents and frees the old block. Eight threads allocate, free and write into their freed blocks at once:
// every stale write is caught, and the counts add up.
// Usage: block_guard_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "block_guard.hpp"
#include "heap_swap.hpp"
#include "mimalloc.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

void* crt_malloc(std::size_t s) { return std::malloc(s); }
void* crt_calloc(std::size_t c, std::size_t s) { return std::calloc(c, s); }
void* crt_realloc(void* b, std::size_t s) { return std::realloc(b, s); }
void crt_free(void* b) { std::free(b); }
std::size_t crt_msize(void* b) { return _msize(b); }

// The stale accesses, each its own instruction, so the log can be checked against their addresses.
__attribute__((noinline)) void stale_write(void* block, std::uint32_t value) {
    *reinterpret_cast<volatile std::uint32_t*>(static_cast<unsigned char*>(block) + 0x80) = value;
}
__attribute__((noinline)) void other_stale_write(void* block) {
    *reinterpret_cast<volatile std::uint64_t*>(static_cast<unsigned char*>(block) + 0x10) = 0x1122334455667788ull;
}
__attribute__((noinline)) std::uint64_t stale_read(const void* block) {
    return *reinterpret_cast<const volatile std::uint64_t*>(static_cast<const unsigned char*>(block) + 0x40);
}
__attribute__((noinline)) void medium_stale_write(void* block) {
    *reinterpret_cast<volatile std::uint32_t*>(static_cast<unsigned char*>(block) + 0xa80) = 0x1e97c;
}
__attribute__((noinline)) void medium_write_at(void* block, std::size_t offset) {
    static_cast<volatile unsigned char*>(block)[offset] = 0xa5;
}
__attribute__((noinline)) void write_at(void* block, std::size_t offset) {
    static_cast<volatile unsigned char*>(block)[offset] = 0x5a;
}

std::wstring log_path;
std::string read_log() {
    smt::flush_block_guard();
    std::string text;
    if (FILE* f = _wfopen(log_path.c_str(), L"rb")) {
        char buffer[65536];
        std::size_t n;
        while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0) text.append(buffer, n);
        std::fclose(f);
    }
    return text;
}
// The trip line of `instruction` (any address inside the function that holds it) of `kind`, or "".
std::string trip_line(const std::string& log, const char* kind, const void* function, std::size_t span = 64) {
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto from = reinterpret_cast<std::uintptr_t>(function) - base;
    std::size_t at = 0;
    while ((at = log.find("{\"trip\":", at)) != std::string::npos) {
        const std::size_t end = log.find('\n', at);
        const std::string line = log.substr(at, end - at);
        at = end;
        if (line.find(std::string("\"trip\":\"") + kind + "\"") == std::string::npos) continue;
        const std::size_t i = line.find("\"instruction\":\"game+0x");
        if (i == std::string::npos) continue;
        const auto rva = std::strtoull(line.c_str() + i + 22, nullptr, 16);
        if (rva >= from && rva < from + span) return line;
    }
    return "";
}
bool has(const std::string& line, const char* text) { return line.find(text) != std::string::npos; }
}

int main() {
    smt::original_malloc_base = &crt_malloc;
    smt::original_calloc_base = &crt_calloc;
    smt::original_realloc_base = &crt_realloc;
    smt::original_free_base = &crt_free;
    smt::original_msize_base = &crt_msize;

    // Before the guard: a guarded size is mimalloc's.
    void* before = smt::malloc_base_entry(216);
    check(before && smt::heap_swap_owns(before) && !smt::guard_owns(before), "before the guard starts, 216 bytes come from mimalloc");
    smt::free_base_entry(before);

    wchar_t folder[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    log_path = std::wstring(folder) + L"smt_block_guard_test_" + std::to_wstring(GetCurrentProcessId()) + L".log";
    DeleteFileW(log_path.c_str());
    check(smt::start_block_guard(GetModuleHandleW(nullptr), log_path.c_str()), "the guard starts");
    check(has(read_log(), "{\"start\":\"freed_block_guard\",\"sizes\":[[193,224],[3585,1048576]]"), "the log opens with its start line");

    // Sizes: 193 to 224 are guarded, the sizes either side are not.
    for (std::size_t size : {192, 193, 216, 224, 225, 64, 3584, 3585, 4096, 0x3000, 1 << 20, (1 << 20) + 1}) {
        void* p = smt::malloc_base_entry(size);
        const bool guarded = (size >= 193 && size <= 224) || (size >= 3585 && size <= (1 << 20));
        char what[96];
        std::snprintf(what, sizeof what, "%zu bytes are %s", size, guarded ? "guarded" : "mimalloc's");
        check(p && smt::guard_owns(p) == guarded && smt::heap_swap_owns(p) == !guarded, what);
        smt::free_base_entry(p);
    }

    // A guarded block: aligned, zeroed, sized as asked, writable to its end.
    auto* block = static_cast<unsigned char*>(smt::malloc_base_entry(216));
    bool zero = true;
    for (int i = 0; i < 216; ++i) zero = zero && block[i] == 0;
    std::memset(block, 0xab, 216);
    check(reinterpret_cast<std::uintptr_t>(block) % 16 == 0 && zero && smt::msize_base_entry(block) == 216,
          "a guarded block is 16-aligned, zeroed, sized as asked and writable to its end");
    void* zeroed = smt::calloc_base_entry(8, 27);
    check(smt::guard_owns(zeroed) && smt::msize_base_entry(zeroed) == 216 && static_cast<unsigned char*>(zeroed)[100] == 0,
          "calloc of 8 x 27 bytes is guarded and zeroed");
    smt::free_base_entry(zeroed);

    // The crash, modelled: a 32-bit store at +0x80 of a freed block.
    smt::free_base_entry(block);
    stale_write(block, 0x1e87a);
    std::string log = read_log();
    std::string trip = trip_line(log, "after_free", reinterpret_cast<const void*>(&stale_write));
    check(!trip.empty(), "the store into the freed block is logged as after_free, naming its instruction");
    check(has(trip, "\"access\":\"write\"") && has(trip, "\"offset\":\"0x80\"") && has(trip, "\"block_size\":216") &&
          has(trip, "\"value\":\"0x1e87a\""), "the trip gives the access, the offset, the size and the value stored");
    check(has(trip, "\"alloc_sites\":[\"game+0x") && has(trip, "\"free_sites\":[\"game+0x") && has(trip, "\"stack\":[\"game+0x"),
          "the trip names where the block was allocated and freed, and the stack");
    other_stale_write(block);
    log = read_log();
    trip = trip_line(log, "after_free", reinterpret_cast<const void*>(&other_stale_write));
    check(!trip.empty() && has(trip, "\"offset\":\"0x10\"") && has(trip, "\"value\":\"0x1122334455667788\""),
          "a second instruction storing into the same freed block is caught too");
    check(stale_read(block) == 0, "a stale read sees zeros");
    log = read_log();
    trip = trip_line(log, "after_free", reinterpret_cast<const void*>(&stale_read));
    check(!trip.empty() && has(trip, "\"access\":\"read\"") && !has(trip, "\"value\""), "the stale read is logged as a read");
    for (int i = 0; i < 3; ++i) stale_write(block, 0x1e87a);
    log = read_log();
    check(has(log, "{\"count\":{\"key\":") && has(log, "\"seen\":4}"), "repeats are counted, at powers of two");

    // No freed address is handed out again.
    std::vector<void*> many;
    bool reused = false;
    for (int i = 0; i < 2000; ++i) {
        many.push_back(smt::malloc_base_entry(200 + i % 25));
        reused = reused || many.back() == block;
    }
    for (void* p : many) smt::free_base_entry(p);
    check(!reused, "2,000 allocations after the free never reuse its address");

    // Past the end: the page after a block is never committed.
    void* edge = smt::malloc_base_entry(216);
    write_at(edge, 223);  // the padding up to 16 bytes is still the block's page
    write_at(edge, 224);
    log = read_log();
    trip = trip_line(log, "overflow", reinterpret_cast<const void*>(&write_at));
    check(!trip.empty() && has(trip, "\"offset\":\"0xe0\""), "a store past the block's end is logged as an overflow");

    // The later crashes: a freed 12 KiB block written at +0xa80, and a store past its end.
    auto* medium = static_cast<unsigned char*>(smt::malloc_base_entry(0x3000));
    std::memset(medium, 0x11, 0x3000);
    check(reinterpret_cast<std::uintptr_t>(medium) % 4096 == 0 && smt::msize_base_entry(medium) == 0x3000,
          "a 12 KiB block is guarded, starts on a page and is writable to its end");
    smt::free_base_entry(medium);
    medium_stale_write(medium);
    trip = trip_line(read_log(), "after_free", reinterpret_cast<const void*>(&medium_stale_write));
    check(!trip.empty() && has(trip, "\"offset\":\"0xa80\"") && has(trip, "\"block_size\":12288") &&
          has(trip, "\"value\":\"0x1e97c\""), "a store at +0xa80 of a freed 12 KiB block is caught, with its value");
    void* medium_edge = smt::malloc_base_entry(0x2345);
    medium_write_at(medium_edge, 0x2344);  // its last byte
    medium_write_at(medium_edge, 0x2345 + 0x100);
    trip = trip_line(read_log(), "overflow", reinterpret_cast<const void*>(&medium_write_at));
    check(!trip.empty() && has(trip, "\"offset\":\"0x2445\",\"block_size\":9029"), "a store past a medium block's end is an overflow");
    smt::free_base_entry(medium_edge);

    // A second free.
    const auto doubles = smt::block_guard_counts().double_frees;
    smt::free_base_entry(edge);
    smt::free_base_entry(edge);
    check(smt::block_guard_counts().double_frees == doubles + 1 && has(read_log(), "{\"double_free\":\""),
          "a second free is logged and ignored");

    // realloc: inside the guard, out of it, and to zero.
    auto* r = static_cast<unsigned char*>(smt::malloc_base_entry(200));
    for (int i = 0; i < 200; ++i) r[i] = static_cast<unsigned char>(i);
    auto* r2 = static_cast<unsigned char*>(smt::realloc_base_entry(r, 220));
    bool kept = smt::guard_owns(r2) && r2 != r && smt::msize_base_entry(r2) == 220;
    for (int i = 0; i < 200; ++i) kept = kept && r2[i] == static_cast<unsigned char>(i);
    check(kept, "realloc inside the guarded sizes moves to a new guarded block with the contents");
    write_at(r, 5);
    check(!trip_line(read_log(), "after_free", reinterpret_cast<const void*>(&write_at)).empty(), "the block realloc left is freed");
    auto* r3 = static_cast<unsigned char*>(smt::realloc_base_entry(r2, 3000));
    kept = smt::heap_swap_owns(r3);
    for (int i = 0; i < 200; ++i) kept = kept && r3[i] == static_cast<unsigned char>(i);
    check(kept, "realloc out of the guarded sizes moves to mimalloc with the contents");
    void* r4 = smt::realloc_base_entry(smt::malloc_base_entry(216), 0);
    check(r4 == nullptr, "realloc to 0 frees a guarded block and returns NULL");
    smt::free_base_entry(r3);
    void* grown = smt::realloc_base_entry(nullptr, 210);
    check(smt::guard_owns(grown), "realloc of NULL to a guarded size is guarded");
    smt::free_base_entry(grown);

    // Threads: each allocates and frees, and stores into some of its freed blocks, all at once.
    const auto trips_before = smt::block_guard_counts().trips;
    std::atomic<std::uint64_t> stale{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([t, &stale] {
            std::uint32_t seed = 12345u + static_cast<std::uint32_t>(t);
            std::vector<void*> held;
            for (int i = 0; i < 4000; ++i) {
                seed = seed * 1664525u + 1013904223u;
                held.push_back(smt::malloc_base_entry(180 + (seed >> 24) % 60));
                if (held.size() > 32) {
                    void* p = held[seed % held.size()];
                    held[seed % held.size()] = held.back();
                    held.pop_back();
                    const bool guarded = smt::guard_owns(p) && smt::msize_base_entry(p) >= 0x84;
                    smt::free_base_entry(p);
                    if (guarded && i % 16 == 0) { stale_write(p, 0x1e920); ++stale; }
                }
            }
            for (void* p : held) smt::free_base_entry(p);
        });
    for (auto& thread : threads) thread.join();
    const auto counts = smt::block_guard_counts();
    check(stale > 0 && counts.trips - trips_before == stale, "every stale store of eight threads is caught");
    check(counts.allocations - counts.frees == counts.live && counts.live == 0, "the counts add up, and nothing is left live");

    std::printf("allocations %llu, frees %llu, trips %llu, distinct %llu\n",
                static_cast<unsigned long long>(counts.allocations), static_cast<unsigned long long>(counts.frees),
                static_cast<unsigned long long>(counts.trips), static_cast<unsigned long long>(counts.distinct));
    if (!failures) DeleteFileW(log_path.c_str());
    std::printf(failures ? "block_guard_test: %d failed\n" : "block_guard_test: all passed\n", failures);
    return failures ? 1 : 0;
}
