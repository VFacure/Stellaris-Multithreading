// Feature alloc_cache: the engine's operator new, free, base allocation, base release and size routine, extracted
// from the installed executable, run on a private heap whose system calls the test counts. Plain, every allocation
// and release reaches the heap. With the production hooks installed on the relocated operator new and free through
// MinHook, a thread gets its last big blocks back without a heap call; small and very large blocks, blocks resized
// behind the cache's back, a full thread cache and an ending thread all go to the heap as the engine would send them.
// Usage: alloc_cache_test.exe <build-id> <alloc_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "alloc_cache.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
constexpr std::size_t routine_count = 5;
enum { operator_new_index, free_index, malloc_base_index, free_base_index, size_base_index };

static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTALC01", 8), "fixture header");
    std::vector<Extracted> found(routine_count);
    for (auto& routine : found) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&routine.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              std::fread(&count, 4, 1, input) == 1 && size && size < 0x1000 && count < 0x100, "routine header");
        routine.code.resize(size);
        check(std::fread(routine.code.data(), 1, size, input) == size, "routine bytes");
        routine.externals.resize(count);
        for (auto& e : routine.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return found;
}

// ---- The heap under the engine's routines: a private heap, with every system call counted ----
static HANDLE heap = nullptr;
static std::atomic<std::uint64_t> heap_allocations{0}, heap_releases{0}, heap_sizes{0};
static std::atomic<std::size_t> last_allocation{0};
static LPVOID WINAPI counted_alloc(HANDLE handle, DWORD flags, SIZE_T bytes) {
    heap_allocations.fetch_add(1);
    last_allocation.store(bytes);
    return HeapAlloc(handle, flags, bytes);
}
static BOOL WINAPI counted_free(HANDLE handle, DWORD flags, LPVOID block) {
    heap_releases.fetch_add(1);
    return HeapFree(handle, flags, block);
}
static std::atomic<bool> size_fails{false};  // the size routine answers as it does for a block it does not know
static SIZE_T WINAPI counted_size(HANDLE handle, DWORD flags, LPCVOID block) {
    heap_sizes.fetch_add(1);
    if (size_fails) return static_cast<SIZE_T>(-1);
    return HeapSize(handle, flags, block);
}
static int error_number = 0;
static int* fake_errno() { return &error_number; }

template <class Value> static void put(unsigned char* at, Value value) { std::memcpy(at, &value, sizeof value); }

// Points a base routine's two globals at the test: its first RIP-relative operand is the heap handle, its second the
// system heap function it calls.
static void bind_heap(relocated::Routine& space, const Extracted& routine, const void* heap_function, const char* what) {
    int seen = 0;
    for (const auto& e : routine.externals) {
        if (e.kind != 2) continue;
        if (seen == 0) put(space.data(e.target), heap);
        if (seen == 1) put(space.data(e.target), heap_function);
        ++seen;
    }
    check(seen >= 2, what);
}

static smt::OperatorNew engine_new = nullptr;
static smt::Free engine_free = nullptr;

static void fill(void* block, std::size_t bytes, unsigned char seed) {
    auto* p = static_cast<unsigned char*>(block);
    for (std::size_t i = 0; i < bytes; i += 4096) p[i] = static_cast<unsigned char>(seed + i / 4096);
    p[bytes - 1] = static_cast<unsigned char>(~seed);
}
static bool filled(const void* block, std::size_t bytes, unsigned char seed) {
    const auto* p = static_cast<const unsigned char*>(block);
    for (std::size_t i = 0; i < bytes - 1; i += 4096)
        if (p[i] != static_cast<unsigned char>(seed + i / 4096)) return false;
    return p[bytes - 1] == static_cast<unsigned char>(~seed);
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::alloc_cache), "named build offers the allocation cache");
    const smt::AllocCacheLayout& reviewed = build->alloc_cache;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const smt::Routine* named[routine_count] = {&reviewed.operator_new, &reviewed.free, &reviewed.malloc_base, &reviewed.free_base, &reviewed.size_base};
    for (std::size_t i = 0; i < routine_count; ++i)
        check(fixture[i].rva == named[i]->rva && smt::routine_matches(*named[i], fixture[i].code.data(), fixture[i].code.size()),
              "each fixture routine is the build's");

    // Fingerprints through the production check: every routine at its own offset in a fake image.
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image, "image");
    smt::BuildAdapter local = *build;
    smt::Routine* local_named[routine_count] = {&local.alloc_cache.operator_new, &local.alloc_cache.free, &local.alloc_cache.malloc_base,
                                                &local.alloc_cache.free_base, &local.alloc_cache.size_base};
    for (std::size_t i = 0; i < routine_count; ++i) {
        std::memcpy(image + 0x100 * (i + 1), fixture[i].code.data(), fixture[i].code.size());
        local_named[i]->rva = 0x100 * (i + 1);
    }
    check(smt::alloc_cache_routines_match(image, local), "reviewed bytes are accepted");
    int refused = 0;
    for (std::size_t i = 0; i < routine_count; ++i) {
        image[0x100 * (i + 1) + fixture[i].code.size() / 2] ^= 1;
        check(!smt::alloc_cache_routines_match(image, local), "a modified routine is refused"); ++refused;
        image[0x100 * (i + 1) + fixture[i].code.size() / 2] ^= 1;
        const std::size_t size = local_named[i]->size;
        local_named[i]->size = 0;
        check(!smt::alloc_cache_routines_match(image, local), "a missing routine is refused"); ++refused;
        local_named[i]->size = size;
    }
    check(smt::alloc_cache_routines_match(image, local), "restored layout is accepted");
    VirtualFree(image, 0, MEM_RELEASE);

    // ---- The engine's five routines, relocated and joined as they are in the game ----
    heap = HeapCreate(0, 0, 0);
    check(heap, "private heap");
    // The relocated routines must outlive main: when the process ends, the main thread's exit callback still frees
    // the blocks it kept through them. They are never destroyed.
    auto& new_space = *new relocated::Routine;
    auto& free_space = *new relocated::Routine;
    auto& malloc_space = *new relocated::Routine;
    auto& release_space = *new relocated::Routine;
    auto& size_space = *new relocated::Routine;
    // The base routines: their heap handle and system call, and the runtime's error number for the failure paths.
    // The one routine all three call is the runtime's error number; their other calls are failure paths the test
    // never reaches, and stay traps.
    const auto calls = [&](std::size_t index, std::uint64_t target) {
        const auto& externals = fixture[index].externals;
        return std::any_of(externals.begin(), externals.end(), [&](const relocated::External& e) { return e.kind == 0 && e.target == target; });
    };
    int shared_calls = 0;
    for (const auto& e : fixture[malloc_base_index].externals) {
        if (e.kind != 0 || !calls(free_base_index, e.target) || !calls(size_base_index, e.target)) continue;
        for (relocated::Routine* space : {&malloc_space, &release_space, &size_space})
            space->bind(e.target, reinterpret_cast<const void*>(&fake_errno));
        ++shared_calls;
    }
    check(shared_calls == 1, "the three base routines share one call, the error number");
    unsigned char* malloc_entry = malloc_space.load(fixture[malloc_base_index].code.data(), fixture[malloc_base_index].code.size(),
                                                    fixture[malloc_base_index].rva, fixture[malloc_base_index].externals);
    unsigned char* release_entry = release_space.load(fixture[free_base_index].code.data(), fixture[free_base_index].code.size(),
                                                      fixture[free_base_index].rva, fixture[free_base_index].externals);
    unsigned char* size_entry = size_space.load(fixture[size_base_index].code.data(), fixture[size_base_index].code.size(),
                                                fixture[size_base_index].rva, fixture[size_base_index].externals);
    bind_heap(malloc_space, fixture[malloc_base_index], reinterpret_cast<const void*>(&counted_alloc), "the base allocation reads a heap handle and a heap function");
    bind_heap(release_space, fixture[free_base_index], reinterpret_cast<const void*>(&counted_free), "the base release reads a heap handle and a heap function");
    bind_heap(size_space, fixture[size_base_index], reinterpret_cast<const void*>(&counted_size), "the size routine reads a heap handle and a heap function");
    // Operator new: its allocation call goes through a jump to the base allocation; the test joins them directly. Its
    // other calls are the new handler and the two throws, reached only when the heap is exhausted.
    {
        const auto& calls = fixture[operator_new_index].externals;
        check(calls.size() == 4 && calls[1].kind == 0, "operator new makes four calls, the second its allocation");
        new_space.bind(calls[1].target, malloc_entry);
    }
    free_space.bind(reviewed.free_base.rva, release_entry);
    unsigned char* new_entry = new_space.load(fixture[operator_new_index].code.data(), fixture[operator_new_index].code.size(),
                                              fixture[operator_new_index].rva, fixture[operator_new_index].externals);
    unsigned char* free_entry = free_space.load(fixture[free_index].code.data(), fixture[free_index].code.size(),
                                                fixture[free_index].rva, fixture[free_index].externals);
    engine_new = reinterpret_cast<smt::OperatorNew>(new_entry);
    engine_free = reinterpret_cast<smt::Free>(free_entry);
    const auto engine_size = reinterpret_cast<std::size_t (*)(void*)>(size_entry);

    constexpr std::size_t step = 64 * 1024, big = 200000, big_capacity = 4 * step;  // 200000 rounds up to 262144
    // ---- Plain: the engine's own flow ----
    void* plain = engine_new(big);
    check(plain && heap_allocations == 1 && last_allocation == big && engine_size(plain) >= big && heap_sizes == 1,
          "plain: operator new asks the heap for exactly the bytes wanted");
    engine_free(plain);
    check(heap_releases == 1, "plain: free gives the block back to the heap");
    engine_free(nullptr);
    check(heap_releases == 1, "plain: freeing null calls nothing");

    // ---- The production configuration, bound to the relocated routines ----
    smt::AllocCacheLayout bound = reviewed;
    const auto base = reinterpret_cast<std::uintptr_t>(new_entry);
    bound.operator_new.rva = 0;
    bound.free.rva = reinterpret_cast<std::uintptr_t>(free_entry) - base;
    bound.size_base.rva = reinterpret_cast<std::uintptr_t>(size_entry) - base;
    {
        // A size routine that fails for the block, as one of another allocator would: the cache must stay off.
        smt::AllocCacheLayout broken = bound;
        static std::size_t (*no_answer)(void*) = [](void*) { return static_cast<std::size_t>(-1); };
        broken.size_base.rva = reinterpret_cast<std::uintptr_t>(no_answer) - base;
        const std::uint64_t allocations = heap_allocations, releases = heap_releases;
        check(!smt::configure_alloc_cache(new_entry, broken), "a size routine that does not answer keeps the cache off");
        check(heap_allocations == allocations + 1 && heap_releases == releases + 1, "the start-up probe frees what it allocates");
        static std::size_t (*too_small)(void*) = [](void*) { return smt::alloc_cache_min_bytes - 1; };
        broken.size_base.rva = reinterpret_cast<std::uintptr_t>(too_small) - base;
        check(!smt::configure_alloc_cache(new_entry, broken), "a size routine that answers less than was asked keeps the cache off");
    }
    check(smt::configure_alloc_cache(new_entry, bound), "the engine's size routine answers for a block of operator new");
    check(MH_Initialize() == MH_OK, "MinHook");
    check(MH_CreateHook(new_entry, reinterpret_cast<void*>(&smt::operator_new_entry), reinterpret_cast<void**>(&smt::original_operator_new)) == MH_OK &&
          MH_CreateHook(free_entry, reinterpret_cast<void*>(&smt::free_entry), reinterpret_cast<void**>(&smt::original_free)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on the engine's operator new and free");
    std::uint64_t allocations = heap_allocations, releases = heap_releases;
    const auto heap_calls = [&](std::uint64_t more_allocations, std::uint64_t more_releases) {
        const bool ok = heap_allocations == allocations + more_allocations && heap_releases == releases + more_releases;
        allocations = heap_allocations; releases = heap_releases;
        return ok;
    };

    // A big block: allocated once at its rounded capacity, then handed back to the same thread with its contents.
    void* first = engine_new(big);
    check(first && heap_calls(1, 0) && last_allocation == big_capacity, "hooked: a big block is allocated at its rounded capacity");
    fill(first, big, 0x11);
    engine_free(first);
    check(heap_calls(0, 0), "hooked: a freed big block is kept, not released");
    void* again = engine_new(big);
    check(again == first && heap_calls(0, 0) && filled(again, big, 0x11), "hooked: the same thread gets the block back, untouched, without a heap call");
    smt::AllocCacheCounts counts = smt::alloc_cache_counts();
    check(counts.hits == 1 && counts.misses == 1 && counts.tracked == 1, "one miss, then one hit, one block recorded");
    engine_free(again);

    // Size classes: a kept block serves its own capacity and the one below; nothing else.
    void* same_class = engine_new(big_capacity - 100);
    check(same_class == first && heap_calls(0, 0), "hooked: any size that rounds to the kept capacity is served");
    engine_free(same_class);
    void* class_below = engine_new(big_capacity - step);
    check(class_below == first && heap_calls(0, 0), "hooked: a size one step below the kept capacity is served");
    engine_free(class_below);
    void* two_below = engine_new(big_capacity - 2 * step);
    check(two_below != first && heap_calls(1, 0), "hooked: a size two steps below is not served by the kept block");
    void* class_above = engine_new(big_capacity + 1);
    check(class_above != first && class_above != two_below && heap_calls(1, 0) && engine_size(class_above) >= big_capacity + 1,
          "hooked: a size above the kept capacity gets its own block, big enough");
    engine_free(two_below);
    engine_free(class_above);
    check(heap_calls(0, 0), "hooked: both are kept");

    // Small and very large blocks never touch the cache.
    void* small = engine_new(smt::alloc_cache_min_bytes - 1);
    check(small && heap_calls(1, 0) && last_allocation == smt::alloc_cache_min_bytes - 1, "hooked: a block below the minimum is the engine's");
    engine_free(small);
    check(heap_calls(0, 1), "hooked: and is released at once");
    void* huge = engine_new(smt::alloc_cache_thread_bytes + 1);
    check(huge && heap_calls(1, 0) && last_allocation == smt::alloc_cache_thread_bytes + 1, "hooked: a block above the thread limit is the engine's");
    engine_free(huge);
    check(heap_calls(0, 1), "hooked: and is released at once");
    void* at_minimum = engine_new(smt::alloc_cache_min_bytes);
    check(at_minimum == two_below && heap_calls(0, 0), "hooked: a request of exactly the minimum is served from the cache");
    engine_free(at_minimum);
    check(heap_calls(0, 0), "hooked: the minimum block is kept");
    engine_free(nullptr);
    check(heap_calls(0, 0), "hooked: freeing null calls nothing");

    // A block freed twice by the same thread is kept once.
    void* twice = engine_new(big);
    engine_free(twice);
    engine_free(twice);
    {
        // The thread keeps other blocks of this class too, so take more than it can hold: all must differ.
        std::vector<void*> taken;
        for (int i = 0; i < smt::alloc_cache_thread_blocks + 2; ++i) taken.push_back(engine_new(big));
        std::vector<void*> sorted = taken;
        std::sort(sorted.begin(), sorted.end());
        check(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end() && std::count(taken.begin(), taken.end(), twice) == 1,
              "hooked: a block freed twice is handed out once");
        for (void* block : taken) engine_free(block);
    }
    heap_calls(heap_allocations - allocations, heap_releases - releases);

    // A block resized behind the cache's back: the allocator says it is smaller than recorded, so it is released.
    void* shrunk = engine_new(3 * step + 5);
    check(HeapReAlloc(heap, HEAP_REALLOC_IN_PLACE_ONLY, shrunk, 1000) == shrunk, "the heap shrinks the block in place");
    heap_calls(heap_allocations - allocations, heap_releases - releases);
    const std::uint64_t rejects = smt::alloc_cache_counts().rejects, recorded = smt::alloc_cache_counts().tracked;
    engine_free(shrunk);
    check(heap_calls(0, 1) && smt::alloc_cache_counts().rejects == rejects + 1 && smt::alloc_cache_counts().tracked == recorded - 1,
          "hooked: a block smaller than its record is released to the heap and forgotten");

    // A block the size routine cannot answer for is released, not kept.
    {
        void* unanswered = engine_new(7 * step + 1);
        heap_calls(heap_allocations - allocations, heap_releases - releases);
        const std::uint64_t rejected = smt::alloc_cache_counts().rejects;
        size_fails = true;
        engine_free(unanswered);
        size_fails = false;
        check(heap_calls(0, 1) && smt::alloc_cache_counts().rejects == rejected + 1,
              "hooked: a block the size routine cannot answer for is released to the heap");
    }
    // A full thread cache: the oldest blocks go back to the heap, by count and by bytes.
    const std::uint64_t recorded_before_thread = smt::alloc_cache_counts().tracked;
    const std::uint64_t allocations_before_thread = heap_allocations, releases_before_thread = heap_releases;
    {
        std::thread([&] {
            std::vector<void*> blocks;
            for (int i = 0; i < smt::alloc_cache_thread_blocks + 3; ++i) blocks.push_back(engine_new(smt::alloc_cache_min_bytes + i * step));
            const std::uint64_t before = heap_releases, evicted = smt::alloc_cache_counts().evictions;
            for (void* block : blocks) engine_free(block);
            check(heap_releases == before + 3 && smt::alloc_cache_counts().evictions == evicted + 3, "hooked: a thread keeps eight blocks; the oldest three are released");
            void* newest = engine_new(smt::alloc_cache_min_bytes + (smt::alloc_cache_thread_blocks + 2) * step);
            void* oldest = engine_new(smt::alloc_cache_min_bytes);
            check(newest == blocks.back() && oldest != blocks.front(), "hooked: the newest block is still kept, the oldest is gone");
            engine_free(newest);
            engine_free(oldest);
        }).join();
        // By bytes, on a thread that keeps nothing yet: two blocks of 3 MB fit in the limit, the third pushes the
        // oldest out. Then one block served and freed many times stays kept: its bytes are counted once.
        std::thread([&] {
            constexpr std::size_t three_megabytes = 3 * 1024 * 1024;
            void* a = engine_new(three_megabytes);
            void* b = engine_new(three_megabytes);
            void* c = engine_new(three_megabytes);
            const std::uint64_t before = heap_releases;
            engine_free(a);
            engine_free(b);
            check(heap_releases == before, "hooked: two blocks within the thread's byte limit are both kept");
            engine_free(c);
            check(heap_releases == before + 1, "hooked: a third block over the byte limit pushes the oldest out");
            const std::uint64_t allocated = heap_allocations;
            for (int i = 0; i < 100; ++i) engine_free(engine_new(three_megabytes));
            check(heap_allocations == allocated && heap_releases == before + 1, "hooked: a block served and freed a hundred times stays kept");
        }).join();
    }
    // The thread ended: everything it kept went back to the heap, and nothing of it is still recorded.
    check(smt::alloc_cache_counts().tracked == recorded_before_thread &&
          heap_allocations - allocations_before_thread == heap_releases - releases_before_thread,
          "hooked: an ended thread keeps no block and no record");

    // Many big blocks alive at once, then every other one released: the records of the rest must still be found,
    // also where a released block's slot lies on the way to them.
    std::thread([&] {
        std::vector<void*> crowd;
        for (int i = 0; i < 1200; ++i) crowd.push_back(engine_new(smt::alloc_cache_min_bytes));
        check(smt::alloc_cache_counts().untracked == 0, "hooked: every block of the crowd is recorded");
        for (std::size_t i = 0; i < crowd.size(); i += 2) engine_free(crowd[i]);
        // Take back the blocks of the released half this thread still keeps, so that every hit below is the block
        // just freed.
        std::vector<void*> drained;
        for (int i = 0; i < smt::alloc_cache_thread_blocks; ++i) drained.push_back(engine_new(smt::alloc_cache_min_bytes));
        std::uint64_t found = 0;
        for (std::size_t i = 1; i < crowd.size(); i += 2) {
            const std::uint64_t before = smt::alloc_cache_counts().hits;
            engine_free(crowd[i]);
            void* back = engine_new(smt::alloc_cache_min_bytes);
            found += back == crowd[i] && smt::alloc_cache_counts().hits == before + 1;
            crowd[i] = back;
        }
        check(found == crowd.size() / 2, "hooked: every block still alive is found again after half the crowd left");
        for (std::size_t i = 1; i < crowd.size(); i += 2) engine_free(crowd[i]);
        for (void* block : drained) engine_free(block);
    }).join();

    // ---- Threads: random big and small blocks, freed by any thread, each checked before it is freed ----
    struct Shared { std::atomic<void*> block{nullptr}; std::atomic<std::size_t> bytes{0}; };
    static Shared handed[64];
    std::atomic<std::uint64_t> operations{0}, damaged{0}, too_small{0};
    const std::uint64_t hits_before = smt::alloc_cache_counts().hits;
    std::vector<std::thread> workers;
    for (unsigned id = 0; id < 8; ++id) {
        workers.emplace_back([&, id] {
            std::mt19937 random(0xa110c + id);
            struct Own { void* block; std::size_t bytes; unsigned char seed; };
            std::vector<Own> own;
            for (int n = 0; n < 6000; ++n) {
                const unsigned choice = random() % 10;
                if (choice < 5 || own.empty()) {
                    const std::size_t bytes = random() % 4 == 0 ? 64 + random() % 100000 : smt::alloc_cache_min_bytes + random() % (6 * step);
                    void* block = engine_new(bytes);
                    if (HeapSize(heap, 0, block) < bytes) too_small.fetch_add(1);
                    const auto seed = static_cast<unsigned char>(random());
                    fill(block, bytes, seed);
                    own.push_back({block, bytes, seed});
                } else if (choice < 9) {
                    const std::size_t at = random() % own.size();
                    if (!filled(own[at].block, own[at].bytes, own[at].seed)) damaged.fetch_add(1);
                    engine_free(own[at].block);
                    own[at] = own.back();
                    own.pop_back();
                } else {
                    // Hand a block to whichever thread takes it; that thread frees it.
                    Shared& slot = handed[random() % 64];
                    const std::size_t at = random() % own.size();
                    fill(own[at].block, own[at].bytes, 0x5a);
                    own[at].seed = 0x5a;  // whether or not the block is taken, this is what it holds now
                    void* expected = nullptr;
                    if (slot.block.compare_exchange_strong(expected, own[at].block)) {
                        slot.bytes.store(own[at].bytes);
                        own[at] = own.back();
                        own.pop_back();
                    }
                    Shared& take = handed[random() % 64];
                    const std::size_t bytes = take.bytes.exchange(0);
                    if (bytes) {
                        void* block = take.block.load();
                        if (!filled(block, bytes, 0x5a)) damaged.fetch_add(1);
                        engine_free(block);
                        take.block.store(nullptr);
                    }
                }
                operations.fetch_add(1);
            }
            for (const Own& o : own) {
                if (!filled(o.block, o.bytes, o.seed)) damaged.fetch_add(1);
                engine_free(o.block);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    for (Shared& slot : handed)
        if (slot.bytes.load()) engine_free(slot.block.load());
    check(damaged == 0 && too_small == 0, "threads: no block was damaged or smaller than asked");
    const std::uint64_t thread_hits = smt::alloc_cache_counts().hits - hits_before;
    check(thread_hits > 1000, "threads: big blocks were reused");

    // ---- Restored: the main thread's kept blocks are released one by one as the engine frees them plain ----
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK, "unhooked");
    allocations = heap_allocations; releases = heap_releases;
    void* restored = engine_new(big);
    check(heap_calls(1, 0) && last_allocation == big, "restored: operator new asks the heap again");
    engine_free(restored);
    check(heap_calls(0, 1), "restored: free releases again");
    std::printf("alloc_cache_test: the engine's operator new, free and three base routines on %s; one thread reuses its big "
                "blocks without a heap call; %llu operations on 8 threads with %llu reuses and no damaged block; size "
                "classes, limits, a resized block, a block freed twice, a full cache, an ended thread, the start-up probe "
                "and restore pass; %d fingerprint refusals\n",
                argv[1], static_cast<unsigned long long>(operations.load()), static_cast<unsigned long long>(thread_hits), refused);
    return 0;
}
