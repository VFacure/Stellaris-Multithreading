// B-40 (Balthazar): the modded load crash's stale stamp, and the 2 KiB class's shield that mimalloc_heap now always
// runs (src/block_guard.hpp), through the production heap hook entries (src/heap_swap.cpp) on mimalloc, with this
// executable standing in for the game's image. research/B-40 Stale Stamp.md has the evidence.
//
// The replay, on one thread (its own mimalloc heap, as the engine's load thread): 32 objects of 1,900 bytes (mimalloc's
// 2 KiB class) allocated in a row and all freed; the thread's emptied pages collected, as time does in a long load;
// 2,000 objects of 896 bytes allocated and filled; then the engine's stale stamp, 0x1e870 at +0x280 of each freed
// object (the Star's guarded boots and their dumps, 2026-11-29). Checked:
// - before the shield (mimalloc_heap as it was): every replay changes live 896-byte objects. This is the crash;
// - with the shield: no replay changes a live object, every stamp faults and is let through into a scratch page, and
//   the log names the storing instruction, the offset, the size, the value and where the object was allocated and
//   freed;
// - only 1,793 to 2,048 bytes are paged: other sizes stay mimalloc's, and nothing is quarantined;
// - realloc into the class leaves mimalloc for pages, out of it goes back to mimalloc, both with the contents, and a
//   move between two other sizes stays mimalloc's own;
// - eight threads allocating, freeing and stamping at once: every stamp into a freed shielded object is caught, and
//   nothing is left live;
// - the cost of a shielded allocation and free, printed beside mimalloc's.
// Usage: stale_stamp_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "block_guard.hpp"
#include "heap_swap.hpp"
#include "mimalloc.h"
#include <atomic>
#include <chrono>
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

constexpr std::uint32_t stamp_value = 0x1e870;
constexpr std::size_t stamp_offset = 0x280;
constexpr std::size_t object_size = 1900;   // mimalloc's 2 KiB class
constexpr std::size_t victim_size = 896;    // the class of boot 2's victims
constexpr int objects = 32, victims = 2000;

// The engine's stale store: its own instruction, so the log can be checked against its address.
__attribute__((noinline)) void stamp(void* object, std::uint32_t value) {
    *reinterpret_cast<volatile std::uint32_t*>(static_cast<unsigned char*>(object) + stamp_offset) = value;
}

// The replay. Returns how many live 896-byte objects the stamps changed.
int replay() {
    int changed = 0;
    std::thread([&changed] {
        std::vector<unsigned char*> freed;
        for (int i = 0; i < objects; ++i) freed.push_back(static_cast<unsigned char*>(smt::malloc_base_entry(object_size)));
        for (auto* p : freed) smt::free_base_entry(p);
        mi_collect(true);
        std::vector<unsigned char*> live;
        for (int i = 0; i < victims; ++i) {
            auto* p = static_cast<unsigned char*>(smt::malloc_base_entry(victim_size));
            std::memset(p, 0x5a, victim_size);
            live.push_back(p);
        }
        for (auto* p : freed) stamp(p, stamp_value);
        for (auto* p : live) {
            for (std::size_t j = 0; j < victim_size; ++j)
                if (p[j] != 0x5a) { ++changed; break; }
            smt::free_base_entry(p);
        }
    }).join();
    return changed;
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
// The trip line of an instruction inside `function` of `kind`, or "".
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

// Mean cost of an allocation and its free of `size` bytes through the hooks, in nanoseconds.
double pair_ns(std::size_t size, int count) {
    std::vector<void*> blocks(64);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < count; i += 64) {
        for (auto& p : blocks) { p = smt::malloc_base_entry(size); static_cast<volatile unsigned char*>(p)[0] = 1; }
        for (void* p : blocks) smt::free_base_entry(p);
    }
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    return ns / count;
}
}

int main() {
    smt::original_malloc_base = &crt_malloc;
    smt::original_calloc_base = &crt_calloc;
    smt::original_realloc_base = &crt_realloc;
    smt::original_free_base = &crt_free;
    smt::original_msize_base = &crt_msize;

    // ---- Before the shield: the crash ----
    int reproduced = 0, worst = 0;
    for (int i = 0; i < 5; ++i) {
        const int changed = replay();
        reproduced += changed > 0;
        if (changed > worst) worst = changed;
    }
    std::printf("plain mimalloc: the stamps changed up to %d live %zu-byte objects in a replay\n", worst, victim_size);
    check(reproduced == 5, "on plain mimalloc every replay's stale stamps land in live 896-byte objects (the crash)");
    const double plain_ns = pair_ns(object_size, 200000), small_ns = pair_ns(1700, 200000);

    // ---- The shield ----
    wchar_t folder[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    log_path = std::wstring(folder) + L"smt_stale_stamp_test_" + std::to_wstring(GetCurrentProcessId()) + L".log";
    DeleteFileW(log_path.c_str());
    check(smt::start_block_guard(GetModuleHandleW(nullptr), log_path.c_str(), smt::GuardMode::shield), "the shield starts");
    std::string log = read_log();
    check(has(log, "{\"start\":\"freed_block_guard\",\"mode\":\"shield\",\"pages\":[[1793,2048]],") && !has(log, "\"quarantine\""),
          "the log opens with the shield's start line: one paged class, no quarantine");
    check(smt::block_guard_active && !smt::block_guard_quarantines, "the shield is on and quarantines nothing");

    for (std::size_t size : {std::size_t{64}, std::size_t{896}, std::size_t{1792}, std::size_t{1793}, std::size_t{1900},
                             std::size_t{2048}, std::size_t{2049}, std::size_t{3584}, std::size_t{3585}, std::size_t{4096},
                             std::size_t{1} << 20}) {
        void* p = smt::malloc_base_entry(size);
        const bool shielded = size >= 1793 && size <= 2048;
        char what[96];
        std::snprintf(what, sizeof what, "%zu bytes are %s", size, shielded ? "paged" : "mimalloc's");
        check(p && smt::guard_owns(p) == shielded && smt::heap_swap_owns(p) == !shielded, what);
        smt::free_base_entry(p);
    }
    void* zeroed = smt::calloc_base_entry(4, 475);
    check(smt::guard_owns(zeroed) && smt::msize_base_entry(zeroed) == 1900 && static_cast<unsigned char*>(zeroed)[1899] == 0,
          "calloc of 4 x 475 bytes is paged, zeroed and sized as asked");
    smt::free_base_entry(zeroed);
    check(smt::block_guard_counts().quarantined == 0, "no free is quarantined");

    const auto trips_before = smt::block_guard_counts().trips;
    int changed = 0;
    for (int i = 0; i < 5; ++i) changed += replay();
    check(changed == 0, "with the shield no replay's stamp changes a live object");
    check(smt::block_guard_counts().trips - trips_before == 5 * objects, "every stamp into a freed object faults, and is let through");
    log = read_log();
    const std::string trip = trip_line(log, "after_free", reinterpret_cast<const void*>(&stamp));
    check(!trip.empty(), "the stamp is logged as after_free, naming its instruction");
    check(has(trip, "\"access\":\"write\"") && has(trip, "\"offset\":\"0x280\"") && has(trip, "\"block_size\":1900") &&
          has(trip, "\"value\":\"0x1e870\""), "the trip gives the access, the offset, the size and the value stamped");
    check(has(trip, "\"alloc_sites\":[\"game+0x") && has(trip, "\"free_sites\":[\"game+0x") && has(trip, "\"stack\":[\"game+0x"),
          "the trip names where the object was allocated and freed, and the stack");
    check(has(log, "{\"count\":{\"key\":"), "repeats of the stamp are counted");

    // realloc: into the class, out of it, and between two other sizes.
    auto* small = static_cast<unsigned char*>(smt::malloc_base_entry(300));
    for (int i = 0; i < 300; ++i) small[i] = static_cast<unsigned char>(i);
    auto* into = static_cast<unsigned char*>(smt::realloc_base_entry(small, 1900));
    bool kept = smt::guard_owns(into) && smt::msize_base_entry(into) == 1900;
    for (int i = 0; i < 300; ++i) kept = kept && into[i] == static_cast<unsigned char>(i);
    check(kept, "realloc into the class moves a mimalloc block onto pages, with the contents");
    auto* out = static_cast<unsigned char*>(smt::realloc_base_entry(into, 5000));
    kept = smt::heap_swap_owns(out);
    for (int i = 0; i < 300; ++i) kept = kept && out[i] == static_cast<unsigned char>(i);
    check(kept, "realloc out of the class moves to mimalloc, with the contents");
    const auto trips_realloc = smt::block_guard_counts().trips;
    stamp(into, stamp_value);
    check(smt::block_guard_counts().trips == trips_realloc + 1, "the paged block realloc left is freed: a stamp into it faults");
    auto* other = static_cast<unsigned char*>(smt::realloc_base_entry(out, 600));
    kept = smt::heap_swap_owns(other);
    for (int i = 0; i < 300; ++i) kept = kept && other[i] == static_cast<unsigned char>(i);
    check(kept, "realloc between two other sizes stays mimalloc's, with the contents");
    smt::free_base_entry(other);
    check(smt::realloc_base_entry(smt::malloc_base_entry(2000), 0) == nullptr, "realloc to 0 frees a paged block");

    // Threads: each allocates and frees across the sizes, and stamps some of its freed shielded objects.
    const auto counts_before = smt::block_guard_counts();
    std::atomic<std::uint64_t> stamped{0};
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([t, &stamped, &wrong] {
            std::uint32_t seed = 4040u + static_cast<std::uint32_t>(t);
            std::vector<std::pair<unsigned char*, std::size_t>> live;
            for (int i = 0; i < 6000; ++i) {
                seed = seed * 1664525u + 1013904223u;
                const std::size_t size = i % 3 ? 16 + (seed >> 22) % 1000 : 1793 + (seed >> 24) % 256;
                auto* p = static_cast<unsigned char*>(smt::malloc_base_entry(size));
                std::memset(p, static_cast<int>(size & 0xff), size);
                live.emplace_back(p, size);
                if (live.size() > 32) {
                    const std::size_t k = seed % live.size();
                    auto [q, n] = live[k];
                    live[k] = live.back();
                    live.pop_back();
                    for (std::size_t j = 0; j < n; ++j)
                        if (q[j] != static_cast<unsigned char>(n & 0xff)) { ++wrong; break; }
                    const bool paged = smt::guard_owns(q);
                    smt::free_base_entry(q);
                    if (paged && i % 4 == 0) { stamp(q, stamp_value); ++stamped; }
                }
            }
            for (auto [p, n] : live) smt::free_base_entry(p);
        });
    for (auto& thread : threads) thread.join();
    const auto counts = smt::block_guard_counts();
    check(stamped > 0 && counts.trips - counts_before.trips == stamped, "every stamp of eight threads into freed objects is caught");
    check(wrong == 0, "no live block of eight threads was changed");
    check(counts.live == 0 && counts.live_pages == 0 && counts.quarantined == 0, "the counts add up: nothing is left live or held");

    const double shield_ns = pair_ns(object_size, 200000);
    std::printf("cost of an allocation and its free: %.0f ns paged (1,900 bytes), %.0f ns before the shield, %.0f ns for "
                "1,700 bytes on mimalloc\n", shield_ns, plain_ns, small_ns);
    check(shield_ns < 50000.0, "a paged allocation and its free cost less than 50 microseconds");

    if (!failures) DeleteFileW(log_path.c_str());
    std::printf(failures ? "stale_stamp_test: %d failed\n" : "stale_stamp_test: all passed\n", failures);
    return failures ? 1 : 0;
}
