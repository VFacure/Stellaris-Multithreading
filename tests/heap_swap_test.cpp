// Feature mimalloc_heap (bit 2^48): the engine's five static C runtime heap routines, extracted from the installed
// executable, run here on a private Win32 heap (their heap handle global and their heap imports pointed at counting
// wrappers), first plainly and then behind the production hooks (MinHook on the relocated entries), as when the DLL
// starts in a game that has already allocated.
//
// Checked: blocks allocated before the swap keep their contents and are freed, sized and reallocated by the engine's
// routines on their own heap; every new block comes from mimalloc and never reaches the Win32 heap; calloc zeroes and
// refuses an overflowing size; realloc of NULL allocates, realloc to 0 frees and returns NULL, contents survive growth
// and shrinking; free(NULL) does nothing; msize(NULL) takes the engine's invalid-parameter path; _realloc_base's own
// calls to _malloc_base and _free_base reach the hooks; four threads allocating and freeing each other's blocks.
//
// The player path: the loader starts the swap at WinMain, before the game makes its threads. 512 threads made
// after the swap, eight at a time, free, size and reallocate blocks of the old heap and each other's, and exit with a
// fiber-local callback that frees and allocates after mimalloc's own thread exit, as the C runtime's per-thread data
// does. mimalloc's free list checks must report nothing. Then a write into a freed block (the 2026-11-29 crash): the
// allocations that follow must go on, the corruption must be reported with the block's address, where that block was
// freed (the engine routine's return address, and the bytes written), and a heap dump must be written. A block
// realloc moves must be remembered as freed by the routine that grew it. A child process that faults must leave
// stellaris_mt_crash.dmp and a line naming the fault.
// Usage: heap_swap_test.exe <build-id> <heap_swap.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "heap_swap.hpp"
#include "crash_dump.hpp"
#include "mimalloc.h"
#include "relocated_routine.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const std::string& message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message.c_str()); std::exit(1); }
}

static std::atomic<long> heap_allocs{0}, heap_frees{0}, heap_reallocs{0}, heap_sizes{0}, invalid_parameters{0};
static LPVOID WINAPI counting_alloc(HANDLE heap, DWORD flags, SIZE_T bytes) { ++heap_allocs; return HeapAlloc(heap, flags, bytes); }
static BOOL WINAPI counting_free(HANDLE heap, DWORD flags, LPVOID block) { ++heap_frees; return HeapFree(heap, flags, block); }
static LPVOID WINAPI counting_realloc(HANDLE heap, DWORD flags, LPVOID block, SIZE_T bytes) { ++heap_reallocs; return HeapReAlloc(heap, flags, block, bytes); }
static SIZE_T WINAPI counting_size(HANDLE heap, DWORD flags, LPCVOID block) { ++heap_sizes; return HeapSize(heap, flags, block); }
static thread_local int crt_errno = 0;
static int* errno_location() { return &crt_errno; }
static int zero() { return 0; }
static void invalid_parameter() { ++invalid_parameters; }
static void map_os_error(unsigned long) {}

static std::atomic<long> reports{0}, faults{0};
static std::atomic<std::uintptr_t> faulted_block{0};
static char last_report[640];
static char site_report[640]; // the free site line, which follows mimalloc's own
static void count_report(const char* line) {
    ++reports;
    if (std::strncmp(line, "mimalloc: error:", 16) == 0 || !std::strstr(line, "the block at"))
        std::snprintf(last_report, sizeof(last_report), "%s", line);
    else std::snprintf(site_report, sizeof(site_report), "%s", line);
    smt::crash_note(line);
}

// The engine routine that frees and reallocates in the free site case: its return addresses are the sites the
// report must name. Not inlined, so they lie inside these functions.
using FreeRoutine = void (*)(void*);
using ReallocRoutine = void* (*)(void*, std::size_t);
__attribute__((noinline)) static void engine_routine_frees(FreeRoutine free_routine, void* block) {
    free_routine(block);
    asm volatile("" ::: "memory");
}
__attribute__((noinline)) static void* engine_routine_grows(ReallocRoutine realloc_routine, void* block, std::size_t size) {
    void* moved = realloc_routine(block, size);
    asm volatile("" ::: "memory");
    return moved;
}
static bool site_inside(std::uintptr_t site, const void* routine) {
    const auto begin = reinterpret_cast<std::uintptr_t>(routine);
    return site > begin && site < begin + 0x80;
}
static void count_fault(std::uintptr_t block) {
    ++faults;
    faulted_block = block;
    smt::crash_dump_now("heap", block);
}

// Without the free list checks, mi_malloc follows the overwritten link and faults; this names that failure.
static LONG CALLBACK fail_on_fault(EXCEPTION_POINTERS* pointers) {
    if (pointers->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    std::fprintf(stderr, "FAIL: an allocation after a write into a freed block faulted (exception at %p)\n",
                 pointers->ExceptionRecord->ExceptionAddress);
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 1);
    return EXCEPTION_CONTINUE_SEARCH;
}

static std::wstring own_folder() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring folder(path, n);
    return folder.substr(0, folder.find_last_of(L"\\/") + 1);
}

static std::string read_file(const std::wstring& path) {
    std::string text;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buffer[4096];
        std::size_t n;
        while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) text.append(buffer, n);
        std::fclose(f);
    }
    return text;
}

// The child: crash evidence on, then a write to an unmapped address.
static int crash_child(const std::wstring& folder) {
    if (!smt::install_crash_dump(folder.c_str())) return 3;
    volatile int* nowhere = reinterpret_cast<int*>(0x10);
    *nowhere = 1;
    return 4;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--crash-child") == 0) {
        const std::string narrow(argv[2]);
        return crash_child(std::wstring(narrow.begin(), narrow.end()) + L"\\");
    }
    if (argc != 3) { std::fprintf(stderr, "usage: heap_swap_test <build-id> <heap_swap.bin>\n"); return 2; }
    const auto* build = smt::find_build_id(argv[1]);
    check(build && build->mimalloc_heap.malloc_base.size, "the build offers mimalloc_heap");
    const auto& layout = build->mimalloc_heap;
    const smt::Routine* routines[] = {&layout.malloc_base, &layout.calloc_base, &layout.realloc_base, &layout.free_base, &layout.msize_base};
    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && std::memcmp(magic, "SMTHSW01", 8) == 0, "fixture magic");
    std::vector<unsigned char> code[5];
    std::vector<relocated::External> externals[5];
    for (int r = 0; r < 5; ++r) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size == routines[r]->size, "routine header");
        code[r].resize(size);
        check(std::fread(code[r].data(), 1, size, input) == size && smt::routine_matches(*routines[r], code[r].data(), size),
              "the fixture holds the reviewed routine");
        for (std::uint32_t i = 0; i < count; ++i) {
            relocated::External e{};
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1, "external");
            externals[r].push_back(e);
        }
    }
    std::fclose(input);

    // The engine's world: its heap handle and imports, its errno and new-handler helpers.
    HANDLE heap = HeapCreate(0, 0, 0);
    const std::map<std::uint64_t, const void*> imports = {
        {P(0x23e8690), reinterpret_cast<const void*>(&counting_alloc)}, {P(0x23e8688), reinterpret_cast<const void*>(&counting_free)},
        {P(0x23e8720), reinterpret_cast<const void*>(&counting_realloc)}, {P(0x23e8310), reinterpret_cast<const void*>(&counting_size)},
        {P(0x23e8420), reinterpret_cast<const void*>(&GetLastError)}};
    std::unique_ptr<relocated::Routine> loaded[5];
    unsigned char* entries[5] = {};
    const int order[5] = {0, 1, 3, 4, 2};  // _realloc_base last: it calls _malloc_base and _free_base
    for (int r : order) {
        loaded[r] = std::make_unique<relocated::Routine>();
        auto& routine = *loaded[r];
        routine.bind(P(0x220b618), reinterpret_cast<const void*>(&zero));
        routine.bind(P(0x220b65c), reinterpret_cast<const void*>(&zero));
        routine.bind(P(0x21fa17c), reinterpret_cast<const void*>(&errno_location));
        routine.bind(P(0x21e8e3c), reinterpret_cast<const void*>(&invalid_parameter));
        routine.bind(P(0x21fa0c4), reinterpret_cast<const void*>(&map_os_error));
        if (r == 2) {
            routine.bind(layout.malloc_base.rva, entries[0]);
            routine.bind(layout.free_base.rva, entries[3]);
        }
        std::memcpy(routine.data(layout.crt_heap_rva), &heap, sizeof(heap));
        for (const auto& [rva, function] : imports) std::memcpy(routine.data(rva), &function, sizeof(function));
        entries[r] = routine.load(code[r].data(), code[r].size(), routines[r]->rva, externals[r]);
    }
    using Malloc = void* (*)(std::size_t);
    using Calloc = void* (*)(std::size_t, std::size_t);
    using Realloc = void* (*)(void*, std::size_t);
    using Free = void (*)(void*);
    using Msize = std::size_t (*)(void*);
    const auto engine_malloc = reinterpret_cast<Malloc>(entries[0]);
    const auto engine_calloc = reinterpret_cast<Calloc>(entries[1]);
    const auto engine_realloc = reinterpret_cast<Realloc>(entries[2]);
    const auto engine_free = reinterpret_cast<Free>(entries[3]);
    const auto engine_msize = reinterpret_cast<Msize>(entries[4]);

    // Before the swap: the engine's own heap, with contents to keep.
    std::mt19937_64 random(20261126);
    struct Block { unsigned char* p; std::size_t size; unsigned char seed; bool old; };
    std::vector<Block> blocks;
    auto fill = [](unsigned char* p, std::size_t n, unsigned char seed) { for (std::size_t i = 0; i < n; ++i) p[i] = static_cast<unsigned char>(seed + i * 7); };
    auto intact = [](const unsigned char* p, std::size_t n, unsigned char seed) {
        for (std::size_t i = 0; i < n; ++i) if (p[i] != static_cast<unsigned char>(seed + i * 7)) return false;
        return true;
    };
    for (int i = 0; i < 300; ++i) {
        const std::size_t n = 1 + random() % 5000;
        auto* p = static_cast<unsigned char*>(engine_malloc(n));
        check(p && !smt::heap_swap_owns(p), "the plain engine allocates on its own heap");
        const auto seed = static_cast<unsigned char>(random());
        fill(p, n, seed);
        blocks.push_back({p, n, seed, true});
    }
    check(heap_allocs == 300, "the plain engine reached HeapAlloc");
    // Kept for the player path: old blocks that threads made after the swap free, size and reallocate.
    std::vector<Block> kept_old;
    for (int i = 0; i < 400; ++i) {
        const std::size_t n = 1 + random() % 3000;
        auto* p = static_cast<unsigned char*>(engine_malloc(n));
        check(p && !smt::heap_swap_owns(p), "an old block for the player path");
        const auto seed = static_cast<unsigned char>(random());
        fill(p, n, seed);
        kept_old.push_back({p, n, seed, true});
    }

    // Crash evidence and the heap report, as SMT_Initialize sets them before it enables the hooks.
    const std::wstring dumps = own_folder() + L"heap_swap_test_evidence\\";
    CreateDirectoryW(dumps.c_str(), nullptr);
    for (const wchar_t* name : {L"stellaris_mt_heap.dmp", L"stellaris_mt_crash.dmp", L"stellaris_mt_crash.log"}) DeleteFileW((dumps + name).c_str());
    check(smt::install_crash_dump(dumps.c_str()), "crash evidence installs");
    smt::heap_swap_watch(&count_report, &count_fault);
    // The game's code, where a free's caller is looked for: here, this test's own module.
    check(smt::heap_swap_trace_frees(GetModuleHandleW(nullptr)), "free sites are recorded");

    // The swap.
    check(MH_Initialize() == MH_OK, "MinHook");
    const void* hooks[5] = {reinterpret_cast<const void*>(&smt::malloc_base_entry), reinterpret_cast<const void*>(&smt::calloc_base_entry),
                            reinterpret_cast<const void*>(&smt::realloc_base_entry), reinterpret_cast<const void*>(&smt::free_base_entry),
                            reinterpret_cast<const void*>(&smt::msize_base_entry)};
    void** originals[5] = {reinterpret_cast<void**>(&smt::original_malloc_base), reinterpret_cast<void**>(&smt::original_calloc_base),
                           reinterpret_cast<void**>(&smt::original_realloc_base), reinterpret_cast<void**>(&smt::original_free_base),
                           reinterpret_cast<void**>(&smt::original_msize_base)};
    for (int r = 0; r < 5; ++r)
        check(MH_CreateHook(entries[r], const_cast<void*>(hooks[r]), originals[r]) == MH_OK, "hook routine " + std::to_string(r));
    check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "enable the hooks");
    const long allocs_at_swap = heap_allocs;

    // Edge cases through the engine's entries (now hooked).
    engine_free(nullptr);
    void* fresh = engine_realloc(nullptr, 64);
    check(fresh && smt::heap_swap_owns(fresh), "realloc(NULL) allocates from mimalloc");
    check(engine_realloc(fresh, 0) == nullptr, "realloc to 0 frees and returns NULL");
    const long invalid_before = invalid_parameters;
    check(engine_msize(nullptr) == static_cast<std::size_t>(-1) && invalid_parameters == invalid_before + 1, "msize(NULL) is the engine's own error");
    check(engine_calloc(SIZE_MAX / 4, 8) == nullptr, "calloc refuses an overflowing size");
    auto* zeroed = static_cast<unsigned char*>(engine_calloc(100, 33));
    bool all_zero = zeroed && smt::heap_swap_owns(zeroed);
    for (int i = 0; all_zero && i < 3300; ++i) all_zero = zeroed[i] == 0;
    check(all_zero, "calloc gives zeroed mimalloc memory");
    engine_free(zeroed);

    // Random work over old and new blocks.
    const long frees_before = heap_frees;
    long old_freed = 0, old_reallocated = 0;
    for (int step = 0; step < 40000; ++step) {
        const auto op = random() % 10;
        if (op < 4 || blocks.empty()) {
            const std::size_t n = random() % 3 ? 1 + random() % 300 : 1 + random() % 200000;
            auto* p = static_cast<unsigned char*>(op == 0 ? engine_calloc(1, n) : engine_malloc(n));
            check(p && smt::heap_swap_owns(p), "a new block comes from mimalloc");
            const auto seed = static_cast<unsigned char>(random());
            fill(p, n, seed);
            blocks.push_back({p, n, seed, false});
            continue;
        }
        const std::size_t k = random() % blocks.size();
        Block b = blocks[k];
        check(intact(b.p, b.size, b.seed), "a block keeps its contents");
        if (op < 7) {
            engine_free(b.p);
            old_freed += b.old;
            blocks[k] = blocks.back();
            blocks.pop_back();
        } else if (op < 9) {
            const std::size_t n = 1 + random() % 9000;
            auto* p = static_cast<unsigned char*>(engine_realloc(b.p, n));
            check(p != nullptr, "realloc succeeds");
            check(smt::heap_swap_owns(p) == !b.old, "a reallocated block stays on its heap");
            check(intact(p, n < b.size ? n : b.size, b.seed), "realloc keeps the contents");
            old_reallocated += b.old;
            const auto seed = static_cast<unsigned char>(random());
            fill(p, n, seed);
            blocks[k] = {p, n, seed, b.old};
        } else {
            const auto size = engine_msize(b.p);
            check(b.old ? size == b.size : size >= b.size, "msize: the size asked for (old heap) or at least it (mimalloc)");
        }
    }
    check(heap_allocs == allocs_at_swap, "no new block reached HeapAlloc after the swap");
    check(heap_frees - frees_before == old_freed, "every old block, and only old blocks, went back to HeapFree");
    check(old_reallocated == 0 || heap_reallocs >= old_reallocated, "old blocks are reallocated by HeapReAlloc");
    for (const auto& b : blocks) engine_free(b.p);
    blocks.clear();

    // Four threads, each freeing blocks the others allocated.
    std::mutex lock;
    std::vector<std::pair<unsigned char*, std::size_t>> shared;
    std::atomic<int> wrong{0};
    auto worker = [&](unsigned seed) {
        std::mt19937 r(seed);
        for (int i = 0; i < 20000; ++i) {
            const std::size_t n = 1 + r() % 2000;
            auto* p = static_cast<unsigned char*>(engine_malloc(n));
            if (!p || !smt::heap_swap_owns(p)) ++wrong;
            std::memset(p, static_cast<int>(n & 0xff), n);
            std::pair<unsigned char*, std::size_t> other{nullptr, 0};
            {
                std::lock_guard<std::mutex> guard(lock);
                shared.emplace_back(p, n);
                if (shared.size() > 64) { std::swap(shared[r() % shared.size()], shared.back()); other = shared.back(); shared.pop_back(); }
            }
            if (other.first) {
                for (std::size_t j = 0; j < other.second; ++j) if (other.first[j] != static_cast<unsigned char>(other.second & 0xff)) { ++wrong; break; }
                engine_free(other.first);
            }
        }
    };
    std::thread t[4] = {std::thread(worker, 1), std::thread(worker, 2), std::thread(worker, 3), std::thread(worker, 4)};
    for (auto& thread : t) thread.join();
    for (auto& [p, n] : shared) engine_free(p);
    check(wrong == 0, "four threads freeing each other's blocks");
    check(heap_allocs == allocs_at_swap, "the threads never reached HeapAlloc");

    // The player path: threads made after the swap, eight at a time, 64 rounds, over the old heap's blocks and their own.
    struct Shared { unsigned char* p; std::size_t size; unsigned char seed; bool old; };
    std::vector<Shared> pool;
    for (const auto& b : kept_old) pool.push_back({b.p, b.size, b.seed, true});
    kept_old.clear();
    // The C runtime's per-thread data: allocated as the thread starts, freed by a fiber-local callback as it exits,
    // after mimalloc's own callback (registered when mimalloc started) has given the thread's heap up.
    static Free fls_free = nullptr;
    static Malloc fls_malloc = nullptr;
    static std::atomic<long> fls_exits{0};
    fls_free = engine_free;
    fls_malloc = engine_malloc;
    const DWORD fls = FlsAlloc([](void* data) {
        if (!data) return;
        fls_free(data);
        void* late = fls_malloc(40);  // a thread that allocates after its heap was given up
        if (late) std::memset(late, 0x5a, 40);
        fls_free(late);
        ++fls_exits;
    });
    check(fls != FLS_OUT_OF_INDEXES, "a fiber-local slot for the per-thread data");
    long old_freed_by_threads = 0;
    for (int round = 0; round < 64; ++round) {
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) threads.emplace_back([&, seed = static_cast<unsigned>(round * 8 + t + 100)] {
            std::mt19937 r(seed);
            void* per_thread = engine_malloc(96);
            if (!per_thread || !smt::heap_swap_owns(per_thread)) ++wrong;
            FlsSetValue(fls, per_thread);
            for (int i = 0; i < 1500; ++i) {
                const auto op = r() % 10;
                Shared b{};
                {
                    std::lock_guard<std::mutex> guard(lock);
                    if (op >= 4 && !pool.empty()) {
                        const std::size_t k = r() % pool.size();
                        b = pool[k];
                        pool[k] = pool.back();
                        pool.pop_back();
                    }
                }
                if (!b.p) {
                    const std::size_t n = r() % 4 ? 1 + r() % 512 : 1 + r() % 140000;
                    auto* p = static_cast<unsigned char*>(op == 0 ? engine_calloc(1, n) : engine_malloc(n));
                    if (!p || !smt::heap_swap_owns(p)) { ++wrong; continue; }
                    const auto s8 = static_cast<unsigned char>(r());
                    fill(p, n, s8);
                    std::lock_guard<std::mutex> guard(lock);
                    pool.push_back({p, n, s8, false});
                    continue;
                }
                if (!intact(b.p, b.size, b.seed)) ++wrong;
                if (op < 7) {
                    engine_free(b.p);
                    if (b.old) { std::lock_guard<std::mutex> guard(lock); ++old_freed_by_threads; }
                    continue;
                }
                if (op < 9) {
                    const std::size_t n = 1 + r() % 6000;
                    auto* p = static_cast<unsigned char*>(engine_realloc(b.p, n));
                    if (!p || smt::heap_swap_owns(p) == b.old || !intact(p, n < b.size ? n : b.size, b.seed)) { ++wrong; continue; }
                    b = {p, n, static_cast<unsigned char>(r()), b.old};
                    fill(b.p, b.size, b.seed);
                } else {
                    const std::size_t size = engine_msize(b.p);
                    if (b.old ? size != b.size : size < b.size) ++wrong;
                }
                std::lock_guard<std::mutex> guard(lock);
                pool.push_back(b);
            }
        });
        for (auto& thread : threads) thread.join();
    }
    for (const auto& b : pool) {
        check(intact(b.p, b.size, b.seed), "a block outlives the threads with its contents");
        if (b.old) ++old_freed_by_threads;
        engine_free(b.p);
    }
    pool.clear();
    check(wrong == 0, "512 threads made after the swap, over old and new blocks");
    check(fls_exits == 512, "every thread's per-thread data was freed, and a block allocated, after mimalloc's thread exit");
    check(old_freed_by_threads == 400, "every old block was freed once");
    check(heap_allocs == allocs_at_swap, "the player path never reached HeapAlloc");
    check(reports == 0 && faults == 0 && smt::heap_swap_corruptions() == 0,
          std::string("mimalloc's free list checks found nothing on the player path: ") + last_report);

    // A write into a freed block. On a thread of its own, so the page is that thread's alone.
    AddVectoredExceptionHandler(1, &fail_on_fault);
    std::uintptr_t written_block = 0;
    std::atomic<int> after{0};
    std::thread([&] {
        constexpr std::size_t size = 48;
        unsigned char* page_blocks[64];
        for (auto& p : page_blocks) p = static_cast<unsigned char*>(engine_malloc(size));
        for (auto* p : page_blocks) engine_routine_frees(engine_free, p);
        // The engine still holds the last block it freed and writes into it: two modifier entries, as in I11.
        const std::uint32_t entries[4] = {3000, 47, 4000, 57};
        std::memcpy(page_blocks[63], entries, sizeof(entries));
        written_block = reinterpret_cast<std::uintptr_t>(page_blocks[63]);
        for (int i = 0; i < 400; ++i) {
            auto* p = static_cast<unsigned char*>(engine_malloc(size));
            if (!p || !smt::heap_swap_owns(p)) return;
            std::memset(p, 0x77, size);
            ++after;
        }
    }).join();
    check(after == 400, "allocations go on after a write into a freed block");
    check(faults == 1 && smt::heap_swap_corruptions() == 1, "the corrupted free list entry is reported once");
    check(faulted_block == written_block, "the report names the block that was written into");
    check(std::strstr(last_report, "corrupted free list entry") != nullptr, std::string("the report says what it found: ") + last_report);
    // an earlier change: the report names where the written block was freed, and what the writer left in it.
    std::uintptr_t site = 0;
    check(smt::heap_swap_free_site(written_block, site) && site_inside(site, reinterpret_cast<const void*>(&engine_routine_frees)),
          "a thread remembers the engine routine that freed the written block");
    char expected_site[64];
    std::snprintf(expected_site, sizeof(expected_site), "was freed from 0x%llx", static_cast<unsigned long long>(site));
    check(std::strstr(site_report, expected_site) != nullptr && std::strstr(site_report, "b8 0b 00 00 2f 00 00 00 a0 0f 00 00") != nullptr,
          std::string("the report names where the written block was freed and what was written: ") + site_report);
    const std::string heap_dump = read_file(dumps + L"stellaris_mt_heap.dmp");
    check(heap_dump.size() > 4096 && heap_dump.compare(0, 4, "MDMP") == 0, "a heap dump was written");
    check(read_file(dumps + L"stellaris_mt_crash.log").find("corrupted free list entry") != std::string::npos,
          "stellaris_mt_crash.log has the report");
    check(read_file(dumps + L"stellaris_mt_crash.log").find(expected_site) != std::string::npos,
          "stellaris_mt_crash.log names the free site");
    // A block realloc moves is freed inside mimalloc: its site is the routine that grew it.
    {
        auto* small = static_cast<unsigned char*>(engine_malloc(24));
        check(small && smt::heap_swap_owns(small), "a block to grow");
        void* grown = engine_routine_grows(engine_realloc, small, 4096);
        check(grown && grown != small, "realloc moved the block");
        std::uintptr_t grown_site = 0;
        check(smt::heap_swap_free_site(reinterpret_cast<std::uintptr_t>(small), grown_site) &&
                  site_inside(grown_site, reinterpret_cast<const void*>(&engine_routine_grows)),
              "a block realloc moved is remembered as freed by the routine that grew it");
        engine_free(grown);
    }
    check(smt::heap_swap_checks_free_lists(), "this mimalloc checks its free lists");

    // A fault: the child writes to an unmapped address with the evidence installed.
    {
        const std::wstring child_folder = dumps + L"child\\";
        CreateDirectoryW(child_folder.c_str(), nullptr);
        DeleteFileW((child_folder + L"stellaris_mt_crash.dmp").c_str());
        DeleteFileW((child_folder + L"stellaris_mt_crash.log").c_str());
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        // The folder goes without its last backslash, which would escape the closing quote; the child adds it back.
        std::wstring command = L"\"" + std::wstring(self) + L"\" --crash-child \"" + child_folder.substr(0, child_folder.size() - 1) + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        // No Windows Error Reporting window for the child's deliberate fault (the mode is inherited).
        const UINT modes = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        check(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process), "start the crash child");
        SetErrorMode(modes);
        check(WaitForSingleObject(process.hProcess, 120000) == WAIT_OBJECT_0, "the crash child ends");
        DWORD code = 0;
        GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        check(code == EXCEPTION_ACCESS_VIOLATION, "the child died of its fault (the handler lets it go on), exit " + std::to_string(code));
        const std::string dump = read_file(child_folder + L"stellaris_mt_crash.dmp");
        check(dump.size() > 4096 && dump.compare(0, 4, "MDMP") == 0, "the fault wrote stellaris_mt_crash.dmp");
        const std::string note = read_file(child_folder + L"stellaris_mt_crash.log");
        check(note.find("crash: exception 0xc0000005") != std::string::npos && note.find("write address 0x10,") != std::string::npos,
              "stellaris_mt_crash.log names the fault: " + note);
        for (const wchar_t* name : {L"stellaris_mt_crash.dmp", L"stellaris_mt_crash.log"}) DeleteFileW((child_folder + name).c_str());
        RemoveDirectoryW(child_folder.c_str());
    }
    // A passing run leaves nothing behind (the heap dump file stays open in no process: the dump thread closed it).
    for (const wchar_t* name : {L"stellaris_mt_heap.dmp", L"stellaris_mt_crash.log"}) DeleteFileW((dumps + name).c_str());
    RemoveDirectoryW(dumps.c_str());

    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    std::printf("mimalloc heap: 300 old blocks kept and returned to their heap (%ld freed, %ld reallocated there), every new block "
                "from mimalloc over 40,000 random steps and four threads; edge cases as the engine's; the player path (512 threads "
                "after the swap, 400 old blocks, exits after mimalloc's) clean; a write into a freed block reported and survived, "
                "with a heap dump; a fault leaves a crash dump\n", old_freed, old_reallocated);
    return 0;
}
