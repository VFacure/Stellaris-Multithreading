// The modded boot crash (C-108): the engine's shared scripted trigger instances, built on several threads at load.
//
// The engine's builder (0x1af29e0, checked by tools/heap_swap.py) publishes a new instance in its global cache before
// it reads the template into it, and a second call site of the same template and parameters takes that instance at
// once. That call site's thread-safety walk (0x3dcc80) loads the instance's child list and walks it while the first
// thread is still reading children in, growing the list and freeing the old one. mimalloc hands the freed block out at
// once, so the walk reads a pointer some other allocation wrote there (the crash read 0x100000001).
//
// This test runs a model of that builder (the same order: look up, publish, fill; a plain use count) on mimalloc, with
// both threads stopped at the two points of the race so the outcome does not depend on timing:
//   1. called as the engine calls it, the walk reads the reused block: the race is real on mimalloc;
//   2. through the production hook entry (instance_lock.hpp), the second call site waits until the instance is built,
//      and the walk sees every child;
//   3. a builder that resolves a nested call site, through the hook, on the same thread, does not deadlock;
//   4. a wait past its bound goes on without the lock, is counted, and is reported once.
// Usage: instance_lock_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "instance_lock.hpp"
#include "mimalloc.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

// ---- The model of the engine's shared instances ----
struct Child { std::uint64_t tag; };
constexpr std::uint64_t child_tag = 0x43484c44;  // "CHLD"
constexpr std::uint64_t reused_word = 0x100000001;  // what the crash read

struct Instance { Child** children; int capacity; int count; };
struct Entry { std::uintptr_t key; Instance* instance; std::uint64_t uses; };
struct CallSite { std::uintptr_t key; Instance* instance; };

Entry cache[8];
int cache_count = 0;

// The points where the test holds the builder: after its first two children, until `fill_go` is set.
HANDLE fill_paused = nullptr, fill_go = nullptr;
std::atomic<bool> pause_fill{false};
void* freed_list = nullptr;      // the list the growth freed
bool freed_list_came_back = false;

void push_child(Instance* instance) {
    if (instance->count == instance->capacity) {
        const int capacity = instance->capacity ? instance->capacity * 2 : 2;
        auto** grown = static_cast<Child**>(mi_malloc(sizeof(Child*) * capacity));
        if (instance->count) std::memcpy(grown, instance->children, sizeof(Child*) * instance->count);
        Child** old = instance->children;
        instance->children = grown;  // the engine's vector: the new list first, then the old one freed
        instance->capacity = capacity;
        if (old) {
            freed_list = old;
            mi_free(old);
            // Another allocation of the list's size on this thread, as the engine's next reads make: mimalloc gives
            // the freed block back once the page's free list is used up. Writes what the crash read.
            for (int i = 0; i < 8192 && !freed_list_came_back; ++i) {
                auto* other = static_cast<std::uint64_t*>(mi_malloc(sizeof(Child*) * 2));
                other[0] = other[1] = reused_word;
                freed_list_came_back = other == freed_list;
            }
        }
    }
    auto* child = static_cast<Child*>(mi_malloc(sizeof(Child)));
    child->tag = child_tag;
    instance->children[instance->count++] = child;
}

// The builder, in the engine's order. `nested` (a key, or 0) is a call site met while reading the template.
std::uintptr_t nested_key = 0;
std::uintptr_t build_call_site(std::uintptr_t site_address, std::uintptr_t, std::uintptr_t, std::uintptr_t);

std::uintptr_t model_build(std::uintptr_t site_address, std::uintptr_t, std::uintptr_t, std::uintptr_t) {
    auto* site = reinterpret_cast<CallSite*>(site_address);
    for (int i = 0; i < cache_count; ++i)
        if (cache[i].key == site->key) {  // a shared use: the published instance, a plain count
            site->instance = cache[i].instance;
            ++cache[i].uses;
            return 1;
        }
    auto* instance = static_cast<Instance*>(mi_zalloc(sizeof(Instance)));
    cache[cache_count++] = {site->key, instance, 1};  // published before it is read in
    site->instance = instance;
    push_child(instance);
    push_child(instance);
    if (pause_fill.load()) {
        SetEvent(fill_paused);
        WaitForSingleObject(fill_go, 10000);
    }
    if (nested_key) {
        CallSite inner{nested_key, nullptr};
        nested_key = 0;
        build_call_site(reinterpret_cast<std::uintptr_t>(&inner), 0, 0, 0);
        if (!inner.instance) return 0;
    }
    for (int i = 0; i < 6; ++i) push_child(instance);  // grows to 4, then 8: the list of two is freed
    return 1;
}

// How the walk at 0x3dcc80 reads: the list and its count first, then each child.
struct Walk { const Instance* instance; Child** list; int count; bool saw_reused; bool saw_all; };
HANDLE walk_loaded = nullptr, walk_go = nullptr;

void walk(Walk& w) {
    w.list = w.instance->children;
    w.count = w.instance->count;
    SetEvent(walk_loaded);
    WaitForSingleObject(walk_go, 10000);
    w.saw_reused = false;
    w.saw_all = w.count == 8;
    for (int i = 0; i < w.count; ++i) {
        std::uint64_t word;
        std::memcpy(&word, &w.list[i], sizeof(word));
        if (word == reused_word) { w.saw_reused = true; w.saw_all = false; break; }  // never dereferenced
        if (w.list[i]->tag != child_tag) w.saw_all = false;
    }
}

void reset() {
    cache_count = 0;
    freed_list = nullptr;
    freed_list_came_back = false;
    ResetEvent(fill_paused); ResetEvent(fill_go); ResetEvent(walk_loaded); ResetEvent(walk_go);
}

using Builder = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);
Builder builder = nullptr;  // how a call site is built in this run: the engine's way, or through the hook
std::uintptr_t build_call_site(std::uintptr_t site, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    return builder(site, b, c, d);
}

// Two call sites of one template and parameters, the first stopped inside its fill. Returns the second one's walk.
Walk race(Builder how) {
    reset();
    builder = how;
    pause_fill = true;
    CallSite first{0x7101, nullptr}, second{0x7101, nullptr};
    std::thread a([&] { build_call_site(reinterpret_cast<std::uintptr_t>(&first), 0, 0, 0); });
    WaitForSingleObject(fill_paused, 10000);
    pause_fill = false;
    Walk w{};
    std::thread b([&] {
        build_call_site(reinterpret_cast<std::uintptr_t>(&second), 0, 0, 0);
        w.instance = second.instance;
        walk(w);
    });
    // The engine's way, the second call site returns at once and loads the half-read list; through the hook it
    // waits for the first, and loads nothing until the first is built.
    const bool loaded_early = WaitForSingleObject(walk_loaded, 300) == WAIT_OBJECT_0;
    SetEvent(fill_go);  // the first call site grows its list, freeing the old one
    if (!loaded_early) WaitForSingleObject(walk_loaded, 10000);
    a.join();
    SetEvent(walk_go);
    b.join();
    return w;
}

std::atomic<int> reports{0};
void count_report(const char*) { reports.fetch_add(1); }

HANDLE holder_inside = nullptr, holder_go = nullptr;
std::uintptr_t hold_lock(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t) {
    SetEvent(holder_inside);
    WaitForSingleObject(holder_go, 10000);
    return 7;
}
std::uintptr_t answer(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) { return a + b + c + d; }
}

int main() {
    fill_paused = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    fill_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    walk_loaded = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    walk_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    holder_inside = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    holder_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(smt::instance_lock_start(&count_report), "the instance lock starts");
    smt::original_instance_build = &model_build;

    // 1. The engine's way: the race reads the reused block.
    const Walk unlocked = race(&model_build);
    check(freed_list_came_back, "mimalloc gave the freed child list back to the next allocation of its size");
    check(unlocked.saw_reused,
          "the engine's order (publish, then fill) on mimalloc must let a second call site walk a freed, reused child "
          "list; the model no longer shows the crash (C-108)");

    // 2. Through the hook: the second call site waits and sees the built instance.
    const auto before = smt::instance_lock_counts();
    const Walk locked = race(&smt::instance_build_entry);
    const auto after = smt::instance_lock_counts();
    check(!locked.saw_reused && locked.saw_all,
          "through the instance lock a call site sharing an instance being built must walk it whole (C-108)");
    check(after.contended > before.contended, "the second call site waited for the first");
    check(after.timeouts == before.timeouts, "no wait passed its bound");

    // 3. A nested call site met while reading, on the same thread, through the hook: no deadlock.
    reset();
    builder = &smt::instance_build_entry;
    nested_key = 0x7202;
    CallSite outer{0x7201, nullptr};
    std::uintptr_t built = 0;
    std::thread nest([&] { built = build_call_site(reinterpret_cast<std::uintptr_t>(&outer), 0, 0, 0); });
    nest.join();
    check(built == 1 && outer.instance && outer.instance->count == 8, "a nested build on the same thread completes");

    // 4. The bound: a call waiting on a holder that never lets go goes on without the lock, once reported.
    std::thread holder([] { smt::instance_lock_call(&hold_lock, 0, 0, 0, 0); });
    WaitForSingleObject(holder_inside, 10000);
    const auto wait_before = smt::instance_lock_counts();
    const std::uintptr_t result = smt::instance_lock_call(&answer, 1, 2, 3, 4, 100);
    const std::uintptr_t again = smt::instance_lock_call(&answer, 5, 0, 0, 0, 100);
    const auto wait_after = smt::instance_lock_counts();
    SetEvent(holder_go);
    holder.join();
    check(result == 10 && again == 5, "a call past the bound still runs, with its four arguments and its result");
    check(wait_after.timeouts == wait_before.timeouts + 2, "both calls past the bound are counted");
    check(reports.load() == 1, "the first wait past the bound is reported, once");
    check(smt::instance_lock_call(&answer, 1, 1, 1, 1) == 4, "the lock is free again after the holder leaves");

    if (failures) return 1;
    std::printf("instance lock: the race reproduced unlocked (reused word read), closed through the hook; nested build "
                "and bounded wait passed\n");
    return 0;
}
