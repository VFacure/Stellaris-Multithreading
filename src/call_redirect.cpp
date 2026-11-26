#include "call_redirect.hpp"
#include "code_patch.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>

namespace smt {
namespace {
constexpr std::size_t relay_size = 16;          // FF 25 00000000, the 8-byte target, two bytes of padding
constexpr std::size_t page_size = 0x1000;
constexpr std::uintptr_t reach = 0x7ff00000;    // a little under 2 GB, so every relay in the page stays in rel32 reach

bool within(std::uintptr_t from, std::uintptr_t to) noexcept {
    const auto distance = static_cast<std::int64_t>(to - from);
    return distance >= INT32_MIN && distance <= INT32_MAX;
}

// A fresh page within `reach` of `target`: the free region nearest below it, else the nearest above it.
unsigned char* allocate_near(std::uintptr_t target) noexcept {
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const std::uintptr_t granularity = system.dwAllocationGranularity;
    const std::uintptr_t low = target > reach + granularity ? target - reach : granularity;
    const std::uintptr_t high = target + reach;
    MEMORY_BASIC_INFORMATION region;
    for (std::uintptr_t at = target & ~(granularity - 1); at >= low;) {
        if (!VirtualQuery(reinterpret_cast<void*>(at), &region, sizeof region)) break;
        if (region.State == MEM_FREE) {
            const auto begin = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
            const std::uintptr_t end = begin + region.RegionSize;
            const std::uintptr_t start = (begin + granularity - 1) & ~(granularity - 1);
            // The highest aligned page of the free region at or below `at`.
            const std::uintptr_t candidate = (end - page_size < at ? end - page_size : at) & ~(granularity - 1);
            if (end >= page_size && candidate >= start && candidate >= low)
                if (void* page = VirtualAlloc(reinterpret_cast<void*>(candidate), page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                    return static_cast<unsigned char*>(page);
        }
        const auto base = reinterpret_cast<std::uintptr_t>(region.AllocationBase ? region.AllocationBase : region.BaseAddress);
        if (base < granularity * 2) break;
        at = (base - 1) & ~(granularity - 1);
    }
    for (std::uintptr_t at = (target + granularity - 1) & ~(granularity - 1); at + page_size <= high;) {
        if (!VirtualQuery(reinterpret_cast<void*>(at), &region, sizeof region)) break;
        if (region.State == MEM_FREE && at + page_size <= reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize)
            if (void* page = VirtualAlloc(reinterpret_cast<void*>(at), page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                return static_cast<unsigned char*>(page);
        at = (reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize + granularity - 1) & ~(granularity - 1);
    }
    return nullptr;
}
}

bool is_indirect_call(const unsigned char* site, std::uint32_t slot_offset) noexcept {
    std::uint32_t displacement;
    std::memcpy(&displacement, site + 2, 4);
    return site[0] == 0xff && site[1] == 0x90 && displacement == slot_offset;
}

bool prepare_call_redirects(const CallSiteTarget* targets, std::size_t count, CallRedirect* out) noexcept {
    if (!count || count * relay_size > page_size) return false;
    for (std::size_t i = 0; i < count; ++i)
        if (!targets[i].site || !targets[i].function || !is_indirect_call(targets[i].site, targets[i].slot_offset)) return false;
    unsigned char* page = allocate_near(reinterpret_cast<std::uintptr_t>(targets[0].site));
    if (!page) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto from = reinterpret_cast<std::uintptr_t>(targets[i].site) + 5;
        if (!within(from, reinterpret_cast<std::uintptr_t>(page)) || !within(from, reinterpret_cast<std::uintptr_t>(page) + page_size)) {
            VirtualFree(page, 0, MEM_RELEASE);
            return false;
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        unsigned char* relay = page + i * relay_size;
        static constexpr std::uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};    // jmp qword ptr [rip + 0]
        std::memcpy(relay, jump, sizeof jump);
        std::memcpy(relay + sizeof jump, &targets[i].function, sizeof(void*));
        auto& redirect = out[i];
        redirect.site = targets[i].site;
        std::memcpy(redirect.original, targets[i].site, call_redirect_length);
        const auto rel = static_cast<std::int32_t>(reinterpret_cast<std::uintptr_t>(relay) - (reinterpret_cast<std::uintptr_t>(targets[i].site) + 5));
        redirect.patched[0] = 0xe8;                                           // call rel32
        std::memcpy(redirect.patched + 1, &rel, 4);
        redirect.patched[5] = 0x90;                                           // nop: the next instruction starts where it did
    }
    DWORD old;
    if (!VirtualProtect(page, page_size, PAGE_EXECUTE_READ, &old) || !FlushInstructionCache(GetCurrentProcess(), page, page_size)) {
        VirtualFree(page, 0, MEM_RELEASE);
        return false;
    }
    return true;
}

bool apply_call_redirects(const CallRedirect* redirects, std::size_t count, bool restore) noexcept {
    LivePatch patches[page_size / relay_size];
    if (count > sizeof patches / sizeof patches[0]) return false;
    for (std::size_t i = 0; i < count; ++i)
        patches[i] = {redirects[i].site, call_redirect_length, redirects[i].original, redirects[i].patched};
    return apply_live_patches(patches, count, restore);
}
}
