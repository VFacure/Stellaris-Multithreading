#include "modifier_mark_once.hpp"
#include "build_guard.hpp"
#include "call_redirect.hpp"
#include "feature_activity.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>

namespace smt {
namespace {
// Each site's patch images; prepare_modifier_mark points the LivePatch entries at them.
struct Images { std::uint8_t original[modifier_mark_site_length]; std::uint8_t patched[modifier_mark_site_length]; };
Images images[modifier_mark_capacity];
LivePatch prepared[modifier_mark_capacity];
std::size_t prepared_count = 0;

// The activity summary (feature_activity.hpp): the sites that still hold their jump, read at each summary. The thunks
// count nothing: a counter there would be a line every engine thread writes, the very traffic the feature removes.
void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    for (std::size_t i = 0; i < prepared_count; ++i) {
        const LivePatch& p = prepared[i];
        ++out[std::memcmp(p.at, p.patched, p.length) == 0 ? 0 : 1];
    }
}
ActivityCounter activity{"modifier_mark_once", Feature2::modifier_mark_once,
                         {{activity_in_place, "mark sites patched"}, {activity_missing, "mark sites not patched"}},
                         &read_activity};

void put32(unsigned char* p, std::int32_t v) noexcept { std::memcpy(p, &v, 4); }
}

std::size_t build_modifier_mark_thunk(unsigned char* out, std::uintptr_t thunk, std::uint8_t sib, std::uintptr_t back) noexcept {
    unsigned char* p = out;
    // test dword ptr [base + index + 0xa8], 0x20000000   (F7 /0, the site's own SIB)
    const std::uint8_t test[11] = {0xf7, 0x84, sib, 0xa8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20};
    std::memcpy(p, test, 11); p += 11;
    // jnz over the store
    *p++ = 0x75; *p++ = 11;
    // the engine's own `or dword ptr [base + index + 0xa8], 0x20000000`
    std::memcpy(p, modifier_mark_bytes, 11); p[2] = sib; p += 11;
    // jmp back after the site
    *p++ = 0xe9;
    const std::uintptr_t next = thunk + static_cast<std::uintptr_t>(p - out) + 4;
    put32(p, static_cast<std::int32_t>(static_cast<std::int64_t>(back) - static_cast<std::int64_t>(next)));
    p += 4;
    return static_cast<std::size_t>(p - out);
}

bool modifier_mark_sites_match(const unsigned char* base, const ModifierMarkLayout& layout) noexcept {
    if (!layout.count || layout.count > modifier_mark_capacity) return false;
    for (std::size_t i = 0; i < layout.count; ++i) {
        const ModifierMarkSite& s = layout.sites[i];
        if (!s.routine.size || !reviewed_beneath_our_patches(base + s.routine.rva, s.routine.size, s.routine.sha256))
            return false;
        if (s.site < s.routine.rva || s.site + modifier_mark_site_length > s.routine.rva + s.routine.size) return false;
        if (our_ranges_in(base + s.site, modifier_mark_site_length) != 0) return false;
        // The SIB names a base and an index with no displacement scale tricks: scale 1, neither rsp as index, nor rbp/r13
        // as a base without REX (the bytes carry no REX prefix).
        if ((s.sib >> 6) != 0 || ((s.sib >> 3) & 7) == 4 || (s.sib & 7) == 5) return false;
        unsigned char want[modifier_mark_site_length];
        std::memcpy(want, modifier_mark_bytes, sizeof want);
        want[2] = s.sib;
        if (std::memcmp(base + s.site, want, sizeof want) != 0) return false;
    }
    return true;
}

std::size_t prepare_modifier_mark(const unsigned char* base, const ModifierMarkLayout& layout, LivePatch* out,
                                  std::size_t capacity) noexcept {
    if (layout.count > capacity || !modifier_mark_sites_match(base, layout)) return 0;
    unsigned char* code = allocate_code_page_near(reinterpret_cast<std::uintptr_t>(base) + layout.sites[0].site);
    if (!code) return 0;
    std::size_t used = 0;
    for (std::size_t i = 0; i < layout.count; ++i) {
        const ModifierMarkSite& s = layout.sites[i];
        unsigned char* thunk = code + used;
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(thunk);
        const std::uintptr_t site = reinterpret_cast<std::uintptr_t>(base) + s.site;
        const std::int64_t to_thunk = static_cast<std::int64_t>(at) - static_cast<std::int64_t>(site + 5);
        if (to_thunk > INT32_MAX || to_thunk < INT32_MIN) return 0;
        used += build_modifier_mark_thunk(thunk, at, s.sib, site + modifier_mark_site_length);
        used = (used + 15) & ~std::size_t{15};
        std::memcpy(images[i].original, base + s.site, modifier_mark_site_length);
        images[i].patched[0] = 0xe9;
        put32(images[i].patched + 1, static_cast<std::int32_t>(to_thunk));
        std::memset(images[i].patched + 5, 0x90, modifier_mark_site_length - 5);
        out[i] = LivePatch{const_cast<unsigned char*>(base) + s.site, modifier_mark_site_length, images[i].original,
                           images[i].patched};
        prepared[i] = out[i];
    }
    DWORD old;
    if (!VirtualProtect(code, 0x1000, PAGE_EXECUTE_READ, &old)) return 0;
    FlushInstructionCache(GetCurrentProcess(), code, 0x1000);
    prepared_count = layout.count;
    return layout.count;
}
}
