// an earlier change: the engine's deferred modifier links (src/modifier_links.hpp), kept exact, through the production
// heap hook entries (src/heap_swap.cpp) on mimalloc, the production destructor entry and the production run before the
// link pass's loop. research/an earlier change Modifier Links.md has the evidence.
//
// The engine, modelled from 4.6.0's instructions: a script value lives at +0xd8 of a 1,968-byte owner (the database
// object of the guarded boots); an unresolved value stores 0x7fffffff at +0x1a8 and appends a 0x68-byte link {target}
// to a registry {vtable, data, capacity, count} held by a global. Owners are destroyed (the value's destructor runs) and
// freed; 896-byte objects fill the freed pages; then the pass stores each link's modifier index (0x1e848 + i) at
// target+0x1a8, skipping a link without a target, and frees the links. Checked:
// - without the fix (the destructor not recorded): every replay's stores change live 896-byte objects. The crash;
// - with the fix: no replay changes a live object, every link of a destroyed value is skipped, and every live value
//   gets its own index; the run loads the registry into its register;
// - a new value at a destroyed value's address keeps the link it makes after the death, and resolves;
// - a value with two links has both skipped;
// - no death is kept while no registry exists or it holds no links;
// - a death after a pass (the registry not yet cleared) is dropped when the registry fills again;
// - eight threads destroying values at once: every death is kept (the table grows), none is lost;
// - each pass writes its line beside the module.
// Usage: modifier_links_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "heap_swap.hpp"
#include "mid_hook.hpp"
#include "mimalloc.h"
#include "modifier_links.hpp"
#include <atomic>
#include <cstddef>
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

// The engine's layout (manifest 4_6_0_6b23d65a, mimalloc_heap and its evidence).
constexpr std::size_t owner_size = 0x7b0, value_offset = 0xd8, field = 0x1a8, link_size = 0x68;
constexpr std::uint32_t unresolved = 0x7fffffff, first_index = 0x1e848;
constexpr std::size_t victim_size = 896;
constexpr std::uintptr_t registry_rva = 0x40;
constexpr std::uint32_t run_register = 13;

alignas(16) unsigned char image[0x100];  // stands in for the executable: the registry global lives in it
smt::HeapSwapLayout layout;

struct Registry { void* vtable; unsigned char** data; std::int32_t capacity; std::int32_t count; };
static_assert(offsetof(Registry, data) == 8 && offsetof(Registry, count) == 0x14, "the engine's registry layout");
Registry*& registry() { return *reinterpret_cast<Registry**>(image + registry_rva); }

std::atomic<std::uint64_t> destructed{0};
void engine_destructor(void*) { destructed.fetch_add(1, std::memory_order_relaxed); }

std::uint32_t& field_of(unsigned char* value) { return *reinterpret_cast<std::uint32_t*>(value + field); }

// The registration: the value stays unresolved and appends a link naming it (one thread at a time, as the engine).
void make_link(unsigned char* value) {
    if (!registry()) registry() = static_cast<Registry*>(smt::calloc_base_entry(1, sizeof(Registry)));
    Registry* r = registry();
    field_of(value) = unresolved;
    auto* link = static_cast<unsigned char*>(smt::calloc_base_entry(1, link_size));
    *reinterpret_cast<unsigned char**>(link) = value;
    if (r->count == r->capacity) {
        r->capacity = r->capacity ? r->capacity * 2 : 8;
        r->data = static_cast<unsigned char**>(smt::realloc_base_entry(r->data, r->capacity * sizeof(void*)));
    }
    r->data[r->count++] = link;
}

// An owner and its value. `fixed`: the destructor runs through the hook entry, as it does in the game with the fix.
unsigned char* new_owner() {
    auto* owner = static_cast<unsigned char*>(smt::malloc_base_entry(owner_size));
    std::memset(owner, 0, owner_size);
    field_of(owner + value_offset) = unresolved;
    return owner;
}
void destroy_owner(unsigned char* owner, bool fixed) {
    if (fixed) smt::value_release_entry(owner + value_offset);
    else engine_destructor(owner + value_offset);
    smt::free_base_entry(owner);
}

// Init Game's pass: the run before the loop (with the fix), the loop, then the clear. Returns the run's register.
std::uint64_t link_pass(bool fixed) {
    std::uint64_t loaded = 0;
    if (fixed) {
        const smt::MidHookSpec spec = smt::modifier_links_pass_spec(image, layout);
        smt::MidContext context{};
        spec.handler(context);
        loaded = context.gpr[run_register];
    }
    Registry* r = registry();
    if (!r) return loaded;
    for (std::int32_t i = 0; i < r->count; ++i) {
        unsigned char* target = *reinterpret_cast<unsigned char**>(r->data[i]);
        if (target) field_of(target) = first_index + static_cast<std::uint32_t>(i);
    }
    for (std::int32_t i = 0; i < r->count; ++i) smt::free_base_entry(r->data[i]);
    r->count = 0;
    return loaded;
}

// The crash's sequence, on one thread (its own mimalloc heap, as the engine's load thread): 32 owners whose values link,
// all destroyed and freed; the thread's emptied pages collected; 2,000 896-byte objects filled; four live owners linked
// after them; the pass. Returns the live 896-byte objects changed; `resolved` says whether every live value got its index.
int replay(bool fixed, bool& resolved) {
    int changed = 0;
    std::thread([&] {
        std::vector<unsigned char*> dead;
        for (int i = 0; i < 32; ++i) {
            dead.push_back(new_owner());
            make_link(dead.back() + value_offset);
        }
        for (auto* owner : dead) destroy_owner(owner, fixed);
        mi_collect(true);
        std::vector<unsigned char*> victims;
        for (int i = 0; i < 2000; ++i) {
            auto* p = static_cast<unsigned char*>(smt::malloc_base_entry(victim_size));
            std::memset(p, 0x5a, victim_size);
            victims.push_back(p);
        }
        std::vector<unsigned char*> live;
        for (int i = 0; i < 4; ++i) {
            live.push_back(new_owner());
            make_link(live.back() + value_offset);
        }
        link_pass(fixed);
        resolved = true;
        for (std::size_t i = 0; i < live.size(); ++i)
            resolved = resolved && field_of(live[i] + value_offset) == first_index + 32 + i;
        for (auto* p : victims) {
            for (std::size_t j = 0; j < victim_size; ++j)
                if (p[j] != 0x5a) { ++changed; break; }
            smt::free_base_entry(p);
        }
        for (auto* owner : live) destroy_owner(owner, fixed);
        mi_collect(true);
    }).join();
    return changed;
}

std::wstring line_file() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::wstring file(path, n);
    return file.substr(0, file.find_last_of(L"\\/") + 1) + L"stellaris_mt_modifier_links.jsonl";
}
std::string last_line() {
    const std::wstring file = line_file();
    std::string text;
    if (FILE* f = _wfopen(file.c_str(), L"rb")) {
        char buffer[4096];
        std::size_t got;
        while ((got = std::fread(buffer, 1, sizeof buffer, f)) > 0) text.append(buffer, got);
        std::fclose(f);
    }
    const std::size_t end = text.find_last_not_of('\n');
    if (end == std::string::npos) return "";
    const std::size_t begin = text.find_last_of('\n', end);
    return text.substr(begin == std::string::npos ? 0 : begin + 1, end - (begin == std::string::npos ? 0 : begin + 1) + 1);
}
bool has(const std::string& line, const char* text) { return line.find(text) != std::string::npos; }
}

int main() {
    smt::original_malloc_base = &crt_malloc;
    smt::original_calloc_base = &crt_calloc;
    smt::original_realloc_base = &crt_realloc;
    smt::original_free_base = &crt_free;
    smt::original_msize_base = &crt_msize;
    smt::original_value_release = &engine_destructor;
    layout.link_registry_rva = registry_rva;
    layout.link_register = run_register;
    layout.link_data_offset = 8;
    layout.link_count_offset = 0x14;
    layout.link_target_offset = 0;
    smt::modifier_links_start(image, layout);

    // ---- No registry yet: nothing to keep ----
    unsigned char* early = new_owner();
    destroy_owner(early, true);
    check(smt::modifier_link_counts().deaths == 0 && destructed == 1,
          "a value destroyed before any link exists is not kept, and its destructor runs");

    // ---- Without the fix: the crash ----
    int reproduced = 0, worst = 0;
    bool resolved = false;
    for (int i = 0; i < 5; ++i) {
        const int changed = replay(false, resolved);
        reproduced += changed > 0;
        if (changed > worst) worst = changed;
    }
    std::printf("without the fix: the pass changed up to %d live %zu-byte objects in a replay\n", worst, victim_size);
    check(reproduced == 5, "without the fix every replay's link stores land in live 896-byte objects (the crash)");
    check(smt::modifier_link_counts().deaths == 0, "a registry with no links keeps no death (every replay's pass emptied it)");

    // ---- With the fix ----
    const auto before = smt::modifier_link_counts();
    int changed = 0, all_resolved = 1;
    for (int i = 0; i < 5; ++i) {
        changed += replay(true, resolved);
        all_resolved &= resolved;
    }
    const auto after = smt::modifier_link_counts();
    check(changed == 0, "with the fix no replay's pass changes a live object");
    check(after.skipped - before.skipped == 5 * 32 && after.links - before.links == 5 * 36,
          "every link of a destroyed value is skipped, and only those");
    check(all_resolved, "every live value gets its own modifier index");
    check(has(last_line(), "{\"type\":\"modifier_links\",\"links\":36,\"skipped\":32,\"destroyed\":32,\"lost\":false}"),
          "the pass writes its line beside the module");
    {
        make_link(new_owner() + value_offset);
        unsigned char* value = registry()->data[0] ? *reinterpret_cast<unsigned char**>(registry()->data[0]) : nullptr;
        check(link_pass(true) == reinterpret_cast<std::uintptr_t>(registry()) && field_of(value) == first_index,
              "the run loads the registry into its register, and the pass goes on");
        smt::free_base_entry(value - value_offset);
    }

    // ---- A new value at a destroyed value's address ----
    {
        unsigned char* owner = new_owner();
        unsigned char* value = owner + value_offset;
        make_link(value);                                // index 0: the old value's
        smt::value_release_entry(value);                 // destroyed; its memory is reused for a new value in place
        field_of(value) = unresolved;
        make_link(value);                                // index 1: the new value's
        const auto skipped = smt::modifier_link_counts().skipped;
        link_pass(true);
        check(smt::modifier_link_counts().skipped == skipped + 1 && field_of(value) == first_index + 1,
              "a new value at a destroyed value's address keeps its own later link, and resolves");
        smt::free_base_entry(owner);
    }

    // ---- Two links of one value ----
    {
        unsigned char* owner = new_owner();
        make_link(owner + value_offset);
        make_link(owner + value_offset);
        destroy_owner(owner, true);
        const auto skipped = smt::modifier_link_counts().skipped;
        link_pass(true);
        check(smt::modifier_link_counts().skipped == skipped + 2, "a destroyed value with two links has both skipped");
    }

    // ---- A death after a pass, before the engine clears the registry ----
    {
        unsigned char* owner = new_owner();
        unsigned char* value = owner + value_offset;
        for (int i = 0; i < 4; ++i) make_link(new_owner() + value_offset);
        make_link(value);                                // index 4
        // The run, then a death while the registry still holds its links, then the loop and the clear.
        const smt::MidHookSpec spec = smt::modifier_links_pass_spec(image, layout);
        smt::MidContext context{};
        spec.handler(context);
        smt::value_release_entry(value);
        std::vector<unsigned char*> others;
        for (std::int32_t i = 0; i < 4; ++i) others.push_back(*reinterpret_cast<unsigned char**>(registry()->data[i]));
        for (std::int32_t i = 0; i < registry()->count; ++i) smt::free_base_entry(registry()->data[i]);
        registry()->count = 0;
        // The registry fills again: another value dies with fewer links, then a new value at the old address links.
        unsigned char* other = new_owner();
        make_link(other + value_offset);
        destroy_owner(other, true);
        field_of(value) = unresolved;
        for (int i = 0; i < 3; ++i) make_link(new_owner() + value_offset);
        make_link(value);                                // index 4 again, now the new value's
        link_pass(true);
        check(field_of(value) == first_index + 4, "a death in the window after a pass is dropped when the registry fills again");
        for (auto* p : others) smt::free_base_entry(p - value_offset);
        smt::free_base_entry(owner);
    }

    // ---- Eight threads destroying values at once ----
    {
        constexpr int per_thread = 3000, threads = 8;  // 24,000 deaths: the table grows past its first size
        std::vector<unsigned char*> owners;
        for (int i = 0; i < per_thread * threads; ++i) {
            owners.push_back(new_owner());
            make_link(owners.back() + value_offset);
        }
        std::vector<unsigned char*> keep;
        for (int i = 0; i < 64; ++i) {
            keep.push_back(new_owner());
            make_link(keep.back() + value_offset);
        }
        std::vector<std::thread> workers;
        for (int t = 0; t < threads; ++t)
            workers.emplace_back([t, &owners] {
                for (int i = t; i < per_thread * threads; i += threads) smt::value_release_entry(owners[i] + value_offset);
            });
        for (auto& worker : workers) worker.join();
        const auto skipped = smt::modifier_link_counts().skipped;
        link_pass(true);
        bool kept = true;
        for (std::size_t i = 0; i < keep.size(); ++i)
            kept = kept && field_of(keep[i] + value_offset) == first_index + per_thread * threads + i;
        check(smt::modifier_link_counts().skipped == skipped + per_thread * threads && !smt::modifier_link_counts().lost,
              "every death of eight threads at once is kept and its link skipped");
        check(kept, "the values that live through the threads' deaths resolve");
        for (auto* owner : owners) smt::free_base_entry(owner);
        for (auto* owner : keep) destroy_owner(owner, true);
    }

    if (!failures) DeleteFileW(line_file().c_str());
    std::printf(failures ? "modifier_links_test: %d failed\n" : "modifier_links_test: all passed\n", failures);
    return failures ? 1 : 0;
}
