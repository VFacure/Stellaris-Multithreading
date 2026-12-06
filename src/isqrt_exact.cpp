#include "isqrt_exact.hpp"
#include "build_guard.hpp"
#include "call_redirect.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <cstring>
#include <initializer_list>
#include "feature_activity.hpp"

namespace smt {
namespace {
// floor(sqrt(2^63 - 1)): the largest root an int64 has; (this + 1)^2 overflows.
constexpr std::uint64_t root_max = 3037000499ull;
// Each site's patch images; prepare_isqrt_patches points the LivePatch entries at them.
struct Images { std::uint8_t original[6]; std::uint8_t patched[6]; };
Images images[isqrt_site_capacity];
// The patched sites, for the 30-day activity summary (feature_activity.hpp): how many still hold their jump. The thunks
// count nothing (they touch no memory), so the evidence is the patch itself, read at each summary.
LivePatch prepared[isqrt_site_capacity];
std::size_t prepared_count = 0;
void read_isqrt_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    for (std::size_t i = 0; i < prepared_count; ++i) {
        const LivePatch& p = prepared[i];
        ++out[std::memcmp(p.at, p.patched, p.length) == 0 ? 0 : 1];
    }
}
ActivityCounter activity{"isqrt_exact", Feature2::isqrt_exact,
                         {{activity_in_place, "loop sites patched"}, {activity_missing, "loop sites not patched"}},
                         &read_isqrt_activity};

struct Emit {
    unsigned char* p;
    void b(std::uint8_t v) { *p++ = v; }
    void bytes(std::initializer_list<std::uint8_t> v) { for (auto x : v) *p++ = x; }
    void u32(std::uint32_t v) { std::memcpy(p, &v, 4); p += 4; }
    void u64(std::uint64_t v) { std::memcpy(p, &v, 8); p += 8; }
};
}

bool isqrt_cpu_supported() noexcept {
    int info[4]{};
    __cpuid(info, 1);
    return (info[2] & (1 << 19)) != 0;  // SSE4.1
}

// Why the correction ends on floor(sqrt(n)) for every n the loop sees (its guard keeps n >= 2, and n is an int64):
// cvtsi2sd rounds n to 53 bits and sqrtsd rounds once more, so the truncated root can be one off either way, and the two
// loops below correct any difference. The clamp to root_max keeps every square in range: with rax <= root_max the down
// loop's rax^2 is at most 2^63 - 1, and the up loop squares rax + 1 only after testing rax < root_max. Down, then up, ends
// on the largest s with s^2 <= n. Before the replay the thunk writes only rax and rdx, which the body writes anyway, and
// xmm0, whose low half it keeps in rdx and puts back with pinsrq.
std::size_t build_isqrt_thunk(unsigned char* out, std::uintptr_t thunk, const unsigned char* body, std::size_t body_length,
                              std::uint8_t n, std::uint8_t x, std::uintptr_t exit) noexcept {
    Emit e{out};
    const std::uint8_t nb = n & 7, nrex = n >= 8;
    e.bytes({0x66, 0x48, 0x0f, 0x7e, 0xc2});                                   // movq rdx, xmm0
    e.bytes({0xf2, static_cast<std::uint8_t>(0x48 | nrex), 0x0f, 0x2a, static_cast<std::uint8_t>(0xc0 | nb)});  // cvtsi2sd xmm0, N
    e.bytes({0xf2, 0x0f, 0x51, 0xc0});                                        // sqrtsd xmm0, xmm0
    e.bytes({0xf2, 0x48, 0x0f, 0x2c, 0xc0});                                   // cvttsd2si rax, xmm0
    e.bytes({0x66, 0x48, 0x0f, 0x3a, 0x22, 0xc2, 0x00});                       // pinsrq xmm0, rdx, 0
    e.bytes({0x48, 0xba}); e.u64(root_max);                                     // mov rdx, root_max
    e.bytes({0x48, 0x39, 0xd0});                                               // cmp rax, rdx
    e.bytes({0x7e, 0x03});                                                     // jle +3
    e.bytes({0x48, 0x89, 0xd0});                                               // mov rax, rdx
    const std::uint8_t cmp_rdx_n[3] = {static_cast<std::uint8_t>(0x48 | (nrex << 2)), 0x39, static_cast<std::uint8_t>(0xc2 | (nb << 3))};
    // down: while rax * rax > N: rax -= 1
    unsigned char* down = e.p;
    e.bytes({0x48, 0x89, 0xc2});                                               // mov rdx, rax
    e.bytes({0x48, 0x0f, 0xaf, 0xd2});                                         // imul rdx, rdx
    e.bytes({cmp_rdx_n[0], cmp_rdx_n[1], cmp_rdx_n[2]});                       // cmp rdx, N
    e.bytes({0x7e, 0x05});                                                     // jle up
    e.bytes({0x48, 0xff, 0xc8});                                               // dec rax
    e.b(0xeb); e.b(static_cast<std::uint8_t>(down - (e.p + 1)));               // jmp down
    // up: while rax < root_max && (rax + 1)^2 <= N: rax += 1
    unsigned char* up = e.p;
    e.bytes({0x48, 0xba}); e.u64(root_max);                                     // mov rdx, root_max
    e.bytes({0x48, 0x39, 0xd0});                                               // cmp rax, rdx
    unsigned char* jge = e.p; e.bytes({0x7d, 0x00});                           // jge done
    e.bytes({0x48, 0x8d, 0x50, 0x01});                                         // lea rdx, [rax + 1]
    e.bytes({0x48, 0x0f, 0xaf, 0xd2});                                         // imul rdx, rdx
    e.bytes({cmp_rdx_n[0], cmp_rdx_n[1], cmp_rdx_n[2]});                       // cmp rdx, N
    unsigned char* jg = e.p; e.bytes({0x7f, 0x00});                            // jg done
    e.bytes({0x48, 0xff, 0xc0});                                               // inc rax
    e.b(0xeb); e.b(static_cast<std::uint8_t>(up - (e.p + 1)));                 // jmp up
    unsigned char* done = e.p;
    jge[1] = static_cast<std::uint8_t>(done - (jge + 2));
    jg[1] = static_cast<std::uint8_t>(done - (jg + 2));
    e.bytes({static_cast<std::uint8_t>(0x48 | (x >= 8)), 0x89, static_cast<std::uint8_t>(0xc0 | (x & 7))});  // mov X, rax
    std::memcpy(e.p, body, body_length); e.p += body_length;                    // the loop's own last iteration
    e.b(0xe9);                                                                  // jmp exit
    const std::uintptr_t next = thunk + static_cast<std::uintptr_t>(e.p - out) + 4;
    e.u32(static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int64_t>(exit) - static_cast<std::int64_t>(next))));
    return static_cast<std::size_t>(e.p - out);
}

bool isqrt_sites_match(const unsigned char* base, const IsqrtLayout& layout) noexcept {
    if (!layout.count || layout.count > isqrt_site_capacity) return false;
    for (std::size_t i = 0; i < layout.count; ++i) {
        const IsqrtSite& s = layout.sites[i];
        // The routine is checked beneath this DLL's own patches (code_patch.hpp): the features that install first may
        // have written inside it. The bytes the thunk copies, from the loop to its exit, must hold none of them.
        if (!s.routine.size || !reviewed_beneath_our_patches(base + s.routine.rva, s.routine.size, s.routine.sha256))
            return false;
        // The jump and a nop cover the loop's first 6 bytes (whole instructions, no branch landing inside them: the
        // tool's proof). The body ends in the 2-byte `jl loop`, so its fall-through, loop + body + 2, is the exit the
        // thunk jumps back to. On a new build the sites come from tools/isqrt_sites.py, which refuses a loop of any
        // other shape; nothing here assumes a particular site, register or length beyond these bounds.
        if (s.cover != 6 || s.body_length < 20 || s.body_length > 64 || s.n > 15 || s.x > 15 || s.p > 15) return false;
        if (s.loop < s.routine.rva || s.exit != s.loop + s.body_length + 2 || s.exit > s.routine.rva + s.routine.size) return false;
        if (our_ranges_in(base + s.loop, s.exit - s.loop) != 0) return false;
        // The body ends in `jl loop` (rel8).
        const unsigned char* jl = base + s.loop + s.body_length;
        if (jl[0] != 0x7c || s.loop + s.body_length + 2 + static_cast<std::int8_t>(jl[1]) != s.loop) return false;
    }
    return true;
}

std::size_t prepare_isqrt_patches(const unsigned char* base, const IsqrtLayout& layout, LivePatch* out, std::size_t capacity) noexcept {
    if (!isqrt_cpu_supported() || layout.count > capacity || !isqrt_sites_match(base, layout)) return 0;
    const std::size_t need = layout.count * isqrt_thunk_max;
    std::size_t pages = (need + 0xfff) / 0x1000;
    // Pages near the first site; every site is in the same image, well within 2 GB of any of them.
    unsigned char* code[8]{};
    if (pages > 8) return 0;
    for (std::size_t i = 0; i < pages; ++i) {
        code[i] = allocate_code_page_near(reinterpret_cast<std::uintptr_t>(base) + layout.sites[0].loop);
        if (!code[i]) return 0;
    }
    std::size_t page = 0, used = 0;
    for (std::size_t i = 0; i < layout.count; ++i) {
        const IsqrtSite& s = layout.sites[i];
        if (used + isqrt_thunk_max > 0x1000) { ++page; used = 0; }
        unsigned char* thunk = code[page] + used;
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(thunk);
        const std::uintptr_t site = reinterpret_cast<std::uintptr_t>(base) + s.loop;
        const std::int64_t to_thunk = static_cast<std::int64_t>(at) - static_cast<std::int64_t>(site + 5);
        if (to_thunk > INT32_MAX || to_thunk < INT32_MIN) return 0;
        used += build_isqrt_thunk(thunk, at, base + s.loop, s.body_length, s.n, s.x, reinterpret_cast<std::uintptr_t>(base) + s.exit);
        used = (used + 15) & ~std::size_t{15};
        std::memcpy(images[i].original, base + s.loop, 6);
        images[i].patched[0] = 0xe9;
        const std::int32_t rel = static_cast<std::int32_t>(to_thunk);
        std::memcpy(images[i].patched + 1, &rel, 4);
        images[i].patched[5] = 0x90;
        out[i] = LivePatch{const_cast<unsigned char*>(base) + s.loop, 6, images[i].original, images[i].patched};
        prepared[i] = out[i];
    }
    for (std::size_t i = 0; i < pages; ++i) {
        DWORD old;
        if (!VirtualProtect(code[i], 0x1000, PAGE_EXECUTE_READ, &old)) return 0;
        FlushInstructionCache(GetCurrentProcess(), code[i], 0x1000);
    }
    prepared_count = layout.count;
    return layout.count;
}
}
