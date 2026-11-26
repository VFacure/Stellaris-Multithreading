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
// Usage: heap_swap_test.exe <build-id> <heap_swap.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "heap_swap.hpp"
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

int main(int argc, char** argv) {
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
        {0x23e8690, reinterpret_cast<const void*>(&counting_alloc)}, {0x23e8688, reinterpret_cast<const void*>(&counting_free)},
        {0x23e8720, reinterpret_cast<const void*>(&counting_realloc)}, {0x23e8310, reinterpret_cast<const void*>(&counting_size)},
        {0x23e8420, reinterpret_cast<const void*>(&GetLastError)}};
    std::unique_ptr<relocated::Routine> loaded[5];
    unsigned char* entries[5] = {};
    const int order[5] = {0, 1, 3, 4, 2};  // _realloc_base last: it calls _malloc_base and _free_base
    for (int r : order) {
        loaded[r] = std::make_unique<relocated::Routine>();
        auto& routine = *loaded[r];
        routine.bind(0x220b618, reinterpret_cast<const void*>(&zero));
        routine.bind(0x220b65c, reinterpret_cast<const void*>(&zero));
        routine.bind(0x21fa17c, reinterpret_cast<const void*>(&errno_location));
        routine.bind(0x21e8e3c, reinterpret_cast<const void*>(&invalid_parameter));
        routine.bind(0x21fa0c4, reinterpret_cast<const void*>(&map_os_error));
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

    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    std::printf("mimalloc heap: 300 old blocks kept and returned to their heap (%ld freed, %ld reallocated there), every new block "
                "from mimalloc over 40,000 random steps and four threads; edge cases as the engine's\n", old_freed, old_reallocated);
    return 0;
}
