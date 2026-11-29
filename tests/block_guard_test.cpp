// Feature2::freed_block_guard (Balthazar, B-38, B-39): the diagnostic for the modded load crash, through the production
// heap hook entries (src/heap_swap.cpp) on mimalloc, with this executable standing in for the game's image.
//
// Checked, for the pages: before the guard starts, every size is mimalloc's. Once it starts, 1,793 to 2,048 bytes (the
// shield's class, B-40) and 3,585 bytes up to 1 GiB get pages of their own and other sizes stay mimalloc's; a guarded
// block is 16-aligned, zeroed, sized as asked and writable to its end; calloc of a guarded total is guarded; no freed
// address is ever handed out again. The crash, modelled on pages: a 32-bit store of 0x1e87a at +0x80 of a freed 4,000-byte block must not reach any live block, and the
// log must name the storing instruction, the offset, the size, the value, and where the block was allocated and freed. A
// second instruction storing into the same freed block is caught too, a stale read sees zeros and is logged as a read,
// stores past a block's end are overflows, a second free is logged and ignored, repeats are counted. realloc out of the
// pages, inside them and to zero keeps the contents and frees the old block.
//
// Checked, for the quarantine (every smaller block, B-39: the guard's 3 GiB of one-page blocks ran out mid-load and it
// went blind): a freed 512-byte block is zeroed and its address is not handed out again while it is held. The crash,
// modelled: a 32-bit store of 0x1e873 at +0x80 of it is reported when the block is released, with the offset, the value,
// the size, its first word at the free (the class) and where it was freed, and a block nobody wrote is released without
// a report. The quarantine's slot bound releases the oldest block by itself. A block realloc moves is quarantined. Eight
// threads free and store into their freed blocks at once: every stale store is found, the counts add up, and the log
// goes on whichever side serves.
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
// A class's vtable, as the first word of a freed object: any address in this image's code names it.
__attribute__((noinline)) void fake_vtable() { std::printf("%s", ""); }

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
// The stale_write line of the block at `block`, or "".
std::string stale_line(const std::string& log, const void* block) {
    char key[64];
    std::snprintf(key, sizeof key, "{\"stale_write\":\"0x%llx\"", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(block)));
    const std::size_t at = log.find(key);
    return at == std::string::npos ? "" : log.substr(at, log.find('\n', at) - at);
}
bool has(const std::string& line, const char* text) { return line.find(text) != std::string::npos; }
}

int main() {
    smt::original_malloc_base = &crt_malloc;
    smt::original_calloc_base = &crt_calloc;
    smt::original_realloc_base = &crt_realloc;
    smt::original_free_base = &crt_free;
    smt::original_msize_base = &crt_msize;

    // Before the guard: a guarded size is mimalloc's, and a free is mimalloc's at once.
    void* before = smt::malloc_base_entry(4000);
    check(before && smt::heap_swap_owns(before) && !smt::guard_owns(before), "before the guard starts, 4,000 bytes come from mimalloc");
    smt::free_base_entry(before);
    check(smt::block_guard_counts().quarantined == 0, "before the guard starts, nothing is quarantined");

    wchar_t folder[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    log_path = std::wstring(folder) + L"smt_block_guard_test_" + std::to_wstring(GetCurrentProcessId()) + L".log";
    DeleteFileW(log_path.c_str());
    check(smt::start_block_guard(GetModuleHandleW(nullptr), log_path.c_str()), "the guard starts");
    check(has(read_log(), "{\"start\":\"freed_block_guard\",\"mode\":\"diagnostic\",\"pages\":[[1793,2048],[3585,1073741824]]"),
          "the log opens with its start line");

    // ---- Pages ----
    // Sizes: 1,793 to 2,048 bytes and 3,585 bytes up to 1 GiB get pages; other sizes stay mimalloc's.
    for (std::size_t size : {std::size_t{64}, std::size_t{216}, std::size_t{512}, std::size_t{1792}, std::size_t{1793},
                             std::size_t{1900}, std::size_t{2048}, std::size_t{2049}, std::size_t{3584}, std::size_t{3585},
                             std::size_t{4096}, std::size_t{0x3000}, std::size_t{1} << 20, (std::size_t{1} << 20) + 1,
                             std::size_t{64} << 20}) {
        void* p = smt::malloc_base_entry(size);
        const bool guarded = size >= 3585 || (size >= 1793 && size <= 2048);
        char what[96];
        std::snprintf(what, sizeof what, "%zu bytes are %s", size, guarded ? "page-guarded" : "mimalloc's");
        check(p && smt::guard_owns(p) == guarded && smt::heap_swap_owns(p) == !guarded, what);
        smt::free_base_entry(p);
    }
    smt::drain_quarantine();

    // A guarded block: aligned, zeroed, sized as asked, writable to its end.
    auto* block = static_cast<unsigned char*>(smt::malloc_base_entry(4000));
    bool zero = true;
    for (int i = 0; i < 4000; ++i) zero = zero && block[i] == 0;
    std::memset(block, 0xab, 4000);
    check(reinterpret_cast<std::uintptr_t>(block) % 16 == 0 && zero && smt::msize_base_entry(block) == 4000,
          "a guarded block is 16-aligned, zeroed, sized as asked and writable to its end");
    void* zeroed = smt::calloc_base_entry(8, 500);
    check(smt::guard_owns(zeroed) && smt::msize_base_entry(zeroed) == 4000 && static_cast<unsigned char*>(zeroed)[100] == 0,
          "calloc of 8 x 500 bytes is guarded and zeroed");
    smt::free_base_entry(zeroed);

    // The crash, modelled on pages: a 32-bit store at +0x80 of a freed block.
    smt::free_base_entry(block);
    stale_write(block, 0x1e87a);
    std::string log = read_log();
    std::string trip = trip_line(log, "after_free", reinterpret_cast<const void*>(&stale_write));
    check(!trip.empty(), "the store into the freed block is logged as after_free, naming its instruction");
    check(has(trip, "\"access\":\"write\"") && has(trip, "\"offset\":\"0x80\"") && has(trip, "\"block_size\":4000") &&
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
        many.push_back(smt::malloc_base_entry(3600 + i % 500));
        reused = reused || many.back() == block;
    }
    for (void* p : many) smt::free_base_entry(p);
    check(!reused, "2,000 allocations after the free never reuse its address");

    // Past the end: the page after a block is never committed.
    void* edge = smt::malloc_base_entry(4000);
    write_at(edge, 3999);
    write_at(edge, 4000);
    log = read_log();
    trip = trip_line(log, "overflow", reinterpret_cast<const void*>(&write_at));
    check(!trip.empty() && has(trip, "\"offset\":\"0xfa0\""), "a store past the block's end is logged as an overflow");

    // A freed 12 KiB block written at +0xa80, and a store past a medium block's end.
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

    // realloc: inside the pages, out of them, and to zero.
    auto* r = static_cast<unsigned char*>(smt::malloc_base_entry(3700));
    for (int i = 0; i < 200; ++i) r[i] = static_cast<unsigned char>(i);
    auto* r2 = static_cast<unsigned char*>(smt::realloc_base_entry(r, 5000));
    bool kept = smt::guard_owns(r2) && r2 != r && smt::msize_base_entry(r2) == 5000;
    for (int i = 0; i < 200; ++i) kept = kept && r2[i] == static_cast<unsigned char>(i);
    check(kept, "realloc inside the page-guarded sizes moves to a new guarded block with the contents");
    write_at(r, 5);
    check(!trip_line(read_log(), "after_free", reinterpret_cast<const void*>(&write_at)).empty(), "the block realloc left is freed");
    auto* r3 = static_cast<unsigned char*>(smt::realloc_base_entry(r2, 300));
    kept = smt::heap_swap_owns(r3);
    for (int i = 0; i < 200; ++i) kept = kept && r3[i] == static_cast<unsigned char>(i);
    check(kept, "realloc out of the page-guarded sizes moves to mimalloc with the contents");
    void* r4 = smt::realloc_base_entry(smt::malloc_base_entry(4000), 0);
    check(r4 == nullptr, "realloc to 0 frees a guarded block and returns NULL");
    smt::free_base_entry(r3);
    void* grown = smt::realloc_base_entry(nullptr, 4100);
    check(smt::guard_owns(grown), "realloc of NULL to a guarded size is guarded");
    smt::free_base_entry(grown);
    smt::drain_quarantine();

    // ---- Quarantine ----
    // The crash, modelled: a 32-bit store of the count at +0x80 of a freed 512-byte object.
    const auto stale_before = smt::block_guard_counts().stale_writes;
    auto* object = static_cast<unsigned char*>(smt::malloc_base_entry(512));
    const auto vtable = reinterpret_cast<std::uintptr_t>(&fake_vtable);
    std::memcpy(object, &vtable, 8);
    std::memset(object + 8, 0x77, 504);
    smt::free_base_entry(object);
    bool cleared = true;
    for (int i = 0; i < 512; ++i) cleared = cleared && object[i] == 0;
    check(cleared && smt::block_guard_counts().quarantined > 0, "a freed 512-byte block is held, and zeroed");
    stale_write(object, 0x1e873);
    std::vector<void*> neighbours;
    reused = false;
    for (int i = 0; i < 1000; ++i) {
        neighbours.push_back(smt::malloc_base_entry(512));
        reused = reused || neighbours.back() == object;
    }
    check(!reused, "1,000 allocations of its size never get its address while it is held");
    for (void* p : neighbours) smt::free_base_entry(p);
    smt::drain_quarantine();
    log = read_log();
    std::string stale = stale_line(log, object);
    check(!stale.empty(), "the store into the held block is reported when the block is released");
    check(has(stale, "\"size\":512") && has(stale, "\"offset\":\"0x80\"") && has(stale, "\"value32\":\"0x1e873\"") &&
          has(stale, "\"changed_bytes\":3"), "the report gives the size, the offset, the value and how much was written");
    check(has(stale, "\"first_word\":\"game+0x") && has(stale, "\"free_sites\":[\"game+0x") && has(stale, "\"age_frees\":"),
          "the report names the block's class (its first word at the free) and where it was freed");
    check(smt::block_guard_counts().stale_writes == stale_before + 1,
          "the 1,000 blocks nobody wrote after their free are released without a report");

    // The slot bound releases the oldest block by itself.
    void* oldest = smt::malloc_base_entry(48);
    smt::free_base_entry(oldest);
    write_at(oldest, 9);
    for (std::size_t i = 0; i < smt::quarantine_slots + 16; ++i) smt::free_base_entry(smt::malloc_base_entry(16));
    check(!stale_line(read_log(), oldest).empty(), "a full quarantine releases its oldest block, which is checked");
    const auto full = smt::block_guard_counts();
    check(full.quarantined - full.released <= smt::quarantine_slots, "the quarantine holds no more than its slots");
    smt::drain_quarantine();

    // A block realloc moves is quarantined.
    auto* small = static_cast<unsigned char*>(smt::malloc_base_entry(300));
    for (int i = 0; i < 300; ++i) small[i] = static_cast<unsigned char>(i);
    auto* bigger = static_cast<unsigned char*>(smt::realloc_base_entry(small, 1500));
    kept = bigger != small && smt::heap_swap_owns(bigger);
    for (int i = 0; i < 300; ++i) kept = kept && bigger[i] == static_cast<unsigned char>(i);
    check(kept, "realloc that moves a mimalloc block keeps the contents");
    write_at(small, 17);
    auto* moved_page = static_cast<unsigned char*>(smt::realloc_base_entry(bigger, 3600));
    check(smt::guard_owns(moved_page) && moved_page[299] == static_cast<unsigned char>(299 & 0xff),
          "realloc into the page-guarded sizes moves a mimalloc block onto pages");
    smt::free_base_entry(moved_page);
    smt::drain_quarantine();
    check(!stale_line(read_log(), small).empty(), "the block realloc left is quarantined, and a store into it is found");

    // Threads: each allocates and frees, and stores into some of its freed blocks, all at once.
    const auto counts_before = smt::block_guard_counts();
    std::atomic<std::uint64_t> page_stale{0}, held_stale{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([t, &page_stale, &held_stale] {
            std::uint32_t seed = 12345u + static_cast<std::uint32_t>(t);
            std::vector<void*> live;
            for (int i = 0; i < 6000; ++i) {
                seed = seed * 1664525u + 1013904223u;
                live.push_back(smt::malloc_base_entry(i % 3 ? 136 + (seed >> 22) % 3000 : 3600 + (seed >> 24) % 2000));
                if (live.size() > 32) {
                    void* p = live[seed % live.size()];
                    live[seed % live.size()] = live.back();
                    live.pop_back();
                    const bool paged = smt::guard_owns(p);
                    smt::free_base_entry(p);
                    if (i % 16 == 0) {
                        stale_write(p, 0x1e920);
                        ++(paged ? page_stale : held_stale);
                    }
                }
            }
            for (void* p : live) smt::free_base_entry(p);
        });
    for (auto& thread : threads) thread.join();
    smt::drain_quarantine();
    const auto counts = smt::block_guard_counts();
    check(page_stale > 0 && counts.trips - counts_before.trips == page_stale, "every stale store of eight threads into pages is caught");
    check(held_stale > 0 && counts.stale_writes - counts_before.stale_writes == held_stale,
          "every stale store of eight threads into held blocks is found");
    check(counts.live == 0 && counts.live_pages == 0 && counts.quarantined == counts.released && counts.held_bytes == 0,
          "the counts add up: nothing is left live or held");
    // The log went blind in the Star's boots when only page allocations counted toward the totals: every 2^16 guarded
    // events must write one, so the quarantine's frees alone write more than this test's flushes do.
    log = read_log();
    std::size_t totals_lines = 0;
    for (std::size_t at = 0; (at = log.find("{\"totals\":", at)) != std::string::npos; ++at) ++totals_lines;
    check(totals_lines >= counts.quarantined / 65536 && has(log.substr(log.rfind("{\"totals\":")), "\"quarantined\":"),
          "the totals go on as the quarantine serves");

    std::printf("pages %llu, trips %llu, quarantined %llu, stale writes %llu, distinct %llu\n",
                static_cast<unsigned long long>(counts.allocations), static_cast<unsigned long long>(counts.trips),
                static_cast<unsigned long long>(counts.quarantined), static_cast<unsigned long long>(counts.stale_writes),
                static_cast<unsigned long long>(counts.distinct));
    if (!failures) DeleteFileW(log_path.c_str());
    std::printf(failures ? "block_guard_test: %d failed\n" : "block_guard_test: all passed\n", failures);
    return failures ? 1 : 0;
}
