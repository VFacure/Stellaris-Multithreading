#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "modifier_links.hpp"
#include "build_adapter.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>

namespace smt {
ValueRelease original_value_release = nullptr;

namespace {
// Written by modifier_links_start before the hooks are enabled; read-only afterwards.
const volatile std::uintptr_t* registry_slot = nullptr;  // the engine's global; null until the first link is made
std::uint32_t run_register = 0;                           // the register the replaced run loads the registry into
std::size_t data_offset = 0, count_offset = 0, target_offset = 0;

// Each destroyed value's address, with the registry's count at its latest death. Linear probing, at most half full, in
// zeroed pages of its own (VirtualAlloc), so a destructor never reaches back into the engine's heap. Under `lock`.
struct Death { std::uintptr_t value; std::int32_t count; };
SRWLOCK lock = SRWLOCK_INIT;
Death* table = nullptr;
std::size_t capacity = 0, used = 0;
// After a pass, the registry stays at its old count until the engine clears it, so a death in that window is kept with
// that count. A later death with a smaller count belongs to a registry filled again: the window's deaths are dropped.
std::int32_t reset_below = 0;
bool lost = false;                // since the last pass
std::atomic<bool> ever_lost{false};
std::atomic<std::uint64_t> deaths{0}, passes{0}, links{0}, skipped{0};
bool line_started = false;  // the evidence file is replaced by the process's first pass, appended to by later ones

constexpr std::size_t first_capacity = 1u << 14;

std::size_t home(std::uintptr_t value, std::size_t size) noexcept {
    return static_cast<std::size_t>((value * 0x9e3779b97f4a7c15ull) >> 32) & (size - 1);
}

Death* find_locked(std::uintptr_t value) noexcept {
    if (!capacity) return nullptr;
    for (std::size_t at = home(value, capacity);; at = (at + 1) & (capacity - 1)) {
        if (table[at].value == value) return &table[at];
        if (!table[at].value) return nullptr;
    }
}

bool grow_locked() noexcept {
    const std::size_t next = capacity ? capacity * 2 : first_capacity;
    auto* bigger = static_cast<Death*>(VirtualAlloc(nullptr, next * sizeof(Death), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!bigger) return false;
    for (std::size_t i = 0; i < capacity; ++i) {
        if (!table[i].value) continue;
        std::size_t at = home(table[i].value, next);
        while (bigger[at].value) at = (at + 1) & (next - 1);
        bigger[at] = table[i];
    }
    if (table) VirtualFree(table, 0, MEM_RELEASE);
    table = bigger;
    capacity = next;
    return true;
}

void forget_locked() noexcept {
    if (used) std::memset(table, 0, capacity * sizeof(Death));
    used = 0;
}

void note_death(std::uintptr_t value, std::int32_t count) noexcept {
    deaths.fetch_add(1, std::memory_order_relaxed);
    AcquireSRWLockExclusive(&lock);
    if (reset_below && count < reset_below) {
        forget_locked();
        reset_below = 0;
    }
    if (Death* death = find_locked(value)) {
        if (count > death->count) death->count = count;
    } else if ((used + 1) * 2 > capacity && !grow_locked()) {
        lost = true;
        ever_lost.store(true, std::memory_order_relaxed);
    } else {
        std::size_t at = home(value, capacity);
        while (table[at].value) at = (at + 1) & (capacity - 1);
        table[at] = {value, count};
        ++used;
    }
    ReleaseSRWLockExclusive(&lock);
}

// One line per pass, beside the module (the DLL in the game, the test in a test).
void write_pass_line(std::uint64_t found, std::uint64_t cleared, std::uint64_t destroyed, bool missed) noexcept {
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&write_pass_line), &module))
        return;
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    wchar_t* name = path;
    for (DWORD i = 0; i < length; ++i)
        if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
    static constexpr wchar_t file_name[] = L"stellaris_mt_modifier_links.jsonl";
    if (static_cast<std::size_t>(name - path) + sizeof file_name / sizeof file_name[0] > MAX_PATH) return;
    std::memcpy(name, file_name, sizeof file_name);
    char line[256];
    const int n = std::snprintf(line, sizeof line, "{\"type\":\"modifier_links\",\"links\":%llu,\"skipped\":%llu,\"destroyed\":%llu,"
                                "\"lost\":%s}\n", static_cast<unsigned long long>(found), static_cast<unsigned long long>(cleared),
                                static_cast<unsigned long long>(destroyed), missed ? "true" : "false");
    if (n <= 0 || n >= static_cast<int>(sizeof line)) return;
    HANDLE file = CreateFileW(path, line_started ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              line_started ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    line_started = true;
    DWORD written = 0;
    WriteFile(file, line, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(file);
}

void pass_run(MidContext& context) noexcept {
    const std::uintptr_t registry = *registry_slot;
    context.gpr[run_register] = registry;  // the replaced instruction
    if (registry) skip_destroyed_links(registry);
}
}

void modifier_links_start(unsigned char* base, const HeapSwapLayout& layout) noexcept {
    registry_slot = reinterpret_cast<const volatile std::uintptr_t*>(base + layout.link_registry_rva);
    run_register = layout.link_register;
    data_offset = layout.link_data_offset;
    count_offset = layout.link_count_offset;
    target_offset = layout.link_target_offset;
}

void value_release_entry(void* value) {
    if (const std::uintptr_t registry = registry_slot ? *registry_slot : 0) {
        const std::int32_t count = *reinterpret_cast<const volatile std::int32_t*>(registry + count_offset);
        if (count > 0) note_death(reinterpret_cast<std::uintptr_t>(value), count);
    }
    original_value_release(value);
}

MidHookSpec modifier_links_pass_spec(unsigned char* base, const HeapSwapLayout& layout) noexcept {
    MidHookSpec spec;
    spec.site = base + layout.link_pass.site;
    spec.length = layout.link_pass.length;
    spec.original = layout.link_pass.original;
    spec.handler = &pass_run;
    return spec;
}

std::size_t skip_destroyed_links(std::uintptr_t registry) noexcept {
    AcquireSRWLockExclusive(&lock);
    const std::int32_t count = *reinterpret_cast<const std::int32_t*>(registry + count_offset);
    auto* const* data = *reinterpret_cast<unsigned char* const* const*>(registry + data_offset);
    std::size_t cleared = 0;
    if (used && data) {
        for (std::int32_t i = 0; i < count; ++i) {
            unsigned char* link = data[i];
            if (!link) continue;
            auto* target = reinterpret_cast<std::uintptr_t*>(link + target_offset);
            const Death* death = *target ? find_locked(*target) : nullptr;
            if (death && i < death->count) {
                *target = 0;
                ++cleared;
            }
        }
    }
    const std::uint64_t kept = used;
    const bool missed = lost;
    forget_locked();
    reset_below = count;
    lost = false;
    ReleaseSRWLockExclusive(&lock);
    passes.fetch_add(1, std::memory_order_relaxed);
    links.fetch_add(count > 0 ? static_cast<std::uint64_t>(count) : 0, std::memory_order_relaxed);
    skipped.fetch_add(cleared, std::memory_order_relaxed);
    write_pass_line(count > 0 ? static_cast<std::uint64_t>(count) : 0, cleared, kept, missed);
    return cleared;
}

ModifierLinkCounts modifier_link_counts() noexcept {
    return {deaths.load(std::memory_order_relaxed), passes.load(std::memory_order_relaxed),
            links.load(std::memory_order_relaxed), skipped.load(std::memory_order_relaxed),
            ever_lost.load(std::memory_order_relaxed)};
}
}
