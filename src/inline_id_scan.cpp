#include "inline_id_scan.hpp"
#include "build_guard.hpp"
#include "call_redirect.hpp"
#include "feature_activity.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>
#include <initializer_list>

namespace smt {
namespace {
// Each site's patch images; prepare_id_scan_patches points the LivePatch entries at them.
struct Images { std::uint8_t original[8]; std::uint8_t patched[8]; };
Images images[id_scan_site_capacity];
// The patched sites, for the 30-day activity summary (feature_activity.hpp): the thunks count nothing, so the evidence
// is the patch itself, read at each summary.
LivePatch prepared[id_scan_site_capacity];
std::size_t prepared_count = 0;
// The counted sites' searches: per thread shard, one 64-byte line each (slot 0 used), as the activity summary keeps its
// own counters, so the workers running one site do not share a line.
alignas(64) std::uint64_t hits[2][activity_shards][8]{};
void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    for (std::size_t i = 0; i < prepared_count; ++i) {
        const LivePatch& p = prepared[i];
        ++out[std::memcmp(p.at, p.patched, p.length) == 0 ? 0 : 1];
    }
    out[2] = id_scan_hits(0);
    out[3] = id_scan_hits(1);
}
ActivityCounter activity{"inline_id_scan", Feature2::inline_id_scan,
                         {{activity_in_place, "id scan sites patched"}, {activity_missing, "id scan sites not patched"},
                          {activity_work, "searches in the strike craft modifier sum"},
                          {activity_work, "searches in the AI and script lookups"}},
                         &read_activity};

// x64 encodings for the registers a site names (0..15). A 32-bit operation writes its whole 64-bit register (the upper
// half zero), as the loop's own `inc I` does.
struct Emit {
    unsigned char* out;
    unsigned char* p;
    std::uintptr_t base;   // the absolute address of out[0]
    void b(std::uint8_t v) { *p++ = v; }
    void bytes(std::initializer_list<std::uint8_t> v) { for (auto x : v) *p++ = x; }
    void copy(const unsigned char* from, std::size_t n) { std::memcpy(p, from, n); p += n; }
    void rex(bool w, std::uint8_t reg, std::uint8_t x, std::uint8_t rm) {
        const std::uint8_t r = static_cast<std::uint8_t>(0x40 | (w << 3) | ((reg >> 3) << 2) | ((x >> 3) << 1) | (rm >> 3));
        if (r != 0x40) b(r);
    }
    // op r/m32, r32 (or r32, r/m32 by the opcode), both registers.
    void rr32(std::uint8_t opcode, std::uint8_t reg, std::uint8_t rm) {
        rex(false, reg, 0, rm);
        b(opcode);
        b(static_cast<std::uint8_t>(0xc0 | ((reg & 7) << 3) | (rm & 7)));
    }
    // op r/m32, imm8 with the /digit form.
    void imm32(std::uint8_t opcode, std::uint8_t digit, std::uint8_t rm, std::uint8_t imm) {
        rex(false, 0, 0, rm);
        b(opcode);
        b(static_cast<std::uint8_t>(0xc0 | (digit << 3) | (rm & 7)));
        b(imm);
    }
    // A jump with a 32-bit displacement to an absolute target.
    void rel32(std::initializer_list<std::uint8_t> opcode, std::uintptr_t target) {
        bytes(opcode);
        const std::uintptr_t next = base + static_cast<std::uintptr_t>(p - out) + 4;
        const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(target) - static_cast<std::int64_t>(next));
        std::memcpy(p, &rel, 4);
        p += 4;
    }
    // A short jump whose target is bound later (bind8).
    unsigned char* short8(std::uint8_t opcode) { b(opcode); b(0); return p - 1; }
    void bind8(unsigned char* displacement) { *displacement = static_cast<std::uint8_t>(p - (displacement + 1)); }
    void back8(std::uint8_t opcode, const unsigned char* target) { b(opcode); b(static_cast<std::uint8_t>(target - (p + 1))); }
    // A jump with a 32-bit displacement to a place inside this thunk, bound later (bind32).
    unsigned char* near32(std::initializer_list<std::uint8_t> opcode) { bytes(opcode); p += 4; return p - 4; }
    void bind32(unsigned char* displacement) {
        const auto rel = static_cast<std::int32_t>(p - (displacement + 4));
        std::memcpy(displacement, &rel, 4);
    }
};

std::int32_t rel32_at(const unsigned char* at) noexcept {
    std::int32_t v;
    std::memcpy(&v, at, 4);
    return v;
}

void save_xmm(Emit& e) {
    e.bytes({0x48, 0x8d, 0x64, 0x24, 0xd8});        // lea rsp, [rsp - 0x28]
    e.bytes({0xf3, 0x0f, 0x7f, 0x04, 0x24});        // movdqu [rsp], xmm0
    e.bytes({0xf3, 0x0f, 0x7f, 0x4c, 0x24, 0x10});  // movdqu [rsp + 0x10], xmm1
}
void restore_xmm(Emit& e) {
    e.bytes({0xf3, 0x0f, 0x6f, 0x04, 0x24});        // movdqu xmm0, [rsp]
    e.bytes({0xf3, 0x0f, 0x6f, 0x4c, 0x24, 0x10});  // movdqu xmm1, [rsp + 0x10]
    e.bytes({0x48, 0x8d, 0x64, 0x24, 0x28});        // lea rsp, [rsp + 0x28]
}
}

std::size_t build_id_scan_thunk(unsigned char* out, std::uintptr_t thunk, const unsigned char* loop, const IdScanSite& s,
                                std::uintptr_t found, std::uintptr_t exit, const void* counter) noexcept {
    Emit e{out, out, thunk};
    const unsigned char* movsxd = loop;
    const unsigned char* compare = loop + s.compare_off;
    const unsigned char* inc = loop + s.inc_off;
    const unsigned char* count = loop + s.count_off;
    const std::uint8_t a = s.a, d = s.d, i = s.i, k = s.k, n = s.n;
    unsigned char* base_load = nullptr;
    if (counter) {
        // One more search in this thread's shard: D = shard * 64 from the thread id (gs:[0x48] >> 2, 64 shards), plus
        // the shards' base (a quad word after the code); inc qword [D]. D and the flags are written again just below.
        e.b(0x65); e.rex(true, d, 0, 0); e.bytes({0x8b, static_cast<std::uint8_t>(0x04 | ((d & 7) << 3)), 0x25, 0x48, 0, 0, 0});
        e.rex(true, 0, 0, d); e.bytes({0xc1, static_cast<std::uint8_t>(0xe8 | (d & 7)), 0x02});   // shr D, 2
        e.imm32(0x83, 4, d, 0x3f);                                                              // and D32, 63
        e.imm32(0xc1, 4, d, 6);                                                                 // shl D32, 6
        e.rex(true, d, 0, 0); e.bytes({0x03, static_cast<std::uint8_t>(0x05 | ((d & 7) << 3))});  // add D, [rip + base]
        base_load = e.p;
        e.p += 4;
        e.rex(true, 0, 0, d); e.b(0xff);                                                        // inc qword [D]
        if ((d & 7) == 4) e.bytes({0x04, 0x24});
        else if ((d & 7) == 5) e.bytes({static_cast<std::uint8_t>(0x40 | (d & 7)), 0x00});
        else e.b(static_cast<std::uint8_t>(d & 7));
    }
    // Slot I, once, as the loop: compare, step, test the count.
    e.copy(movsxd, s.movsxd_len);
    e.copy(compare, s.compare_len);
    e.rel32({0x0f, 0x84}, found);                    // je FOUND
    e.copy(inc, s.inc_len);
    e.copy(count, s.count_len);
    e.rel32({0x0f, 0x8d}, exit);                     // jge EXIT: as the loop's jl falling through
    // I < N. Fewer than eight slots left: the loop's own steps.
    e.rr32(0x89, n, d);                              // mov D32, N32
    e.rr32(0x29, i, d);                              // sub D32, I32      (N - I, exact as unsigned)
    e.imm32(0x83, 7, d, 8);                          // cmp D32, 8
    unsigned char* to_tail = e.near32({0x0f, 0x82}); // jb tail
    save_xmm(e);
    e.b(0x66); e.rex(false, 1, 0, k); e.bytes({0x0f, 0x6e, static_cast<std::uint8_t>(0xc8 | (k & 7))});  // movd xmm1, K32
    e.bytes({0x66, 0x0f, 0x70, 0xc9, 0x00});         // pshufd xmm1, xmm1, 0
    // Four slots per step while four or more are left.
    unsigned char* group = e.p;
    e.rr32(0x89, n, d);                              // mov D32, N32
    e.rr32(0x29, i, d);                              // sub D32, I32
    e.imm32(0x83, 7, d, 4);                          // cmp D32, 4
    unsigned char* to_rest = e.short8(0x72);         // jb rest
    e.copy(movsxd, s.movsxd_len);                    // movsxd D, I
    e.b(0xf3); e.rex(false, 0, d, a); e.bytes({0x0f, 0x6f});  // movdqu xmm0, [A + D*4]
    if ((a & 7) == 5) e.bytes({0x44, static_cast<std::uint8_t>(0x80 | ((d & 7) << 3) | (a & 7)), 0x00});
    else e.bytes({0x04, static_cast<std::uint8_t>(0x80 | ((d & 7) << 3) | (a & 7))});
    e.bytes({0x66, 0x0f, 0x76, 0xc1});               // pcmpeqd xmm0, xmm1
    e.b(0x66); e.rex(false, d, 0, 0); e.bytes({0x0f, 0xd7, static_cast<std::uint8_t>(0xc0 | ((d & 7) << 3))});  // pmovmskb D32, xmm0
    e.rr32(0x85, d, d);                              // test D32, D32
    unsigned char* to_hit = e.short8(0x75);          // jnz hit
    e.imm32(0x83, 0, i, 4);                          // add I32, 4
    e.back8(0xeb, group);                            // jmp group
    // The first slot holding K in the group: I += lane; then the loop's own compare on it.
    e.bind8(to_hit);
    e.rex(false, d, 0, d); e.bytes({0x0f, 0xbc, static_cast<std::uint8_t>(0xc0 | ((d & 7) << 3) | (d & 7))});  // bsf D32, D32
    e.imm32(0xc1, 5, d, 2);                          // shr D32, 2
    e.rr32(0x01, d, i);                              // add I32, D32
    restore_xmm(e);
    e.copy(movsxd, s.movsxd_len);
    e.copy(compare, s.compare_len);
    e.rel32({0x0f, 0x84}, found);                    // je FOUND (always: the slot holds K)
    e.b(0xcc);
    // Fewer than four left after the groups.
    e.bind8(to_rest);
    restore_xmm(e);
    e.bind32(to_tail);
    // The loop's own steps from I, which may be N already.
    e.copy(count, s.count_len);                      // cmp I, N
    unsigned char* to_fix = e.short8(0x7d);          // jge fix
    unsigned char* step = e.p;
    e.copy(movsxd, s.movsxd_len);
    e.copy(compare, s.compare_len);
    e.rel32({0x0f, 0x84}, found);                    // je FOUND
    e.copy(inc, s.inc_len);
    e.copy(count, s.count_len);
    e.back8(0x7c, step);                             // jl step
    e.rel32({0xe9}, exit);                           // jmp EXIT
    // I = N, the groups covering the last slots: D = N - 1 sign-extended and the count compare, as the loop leaves them.
    e.bind8(to_fix);
    e.rr32(0x89, i, d);                              // mov D32, I32
    e.imm32(0x83, 5, d, 1);                          // sub D32, 1
    e.rex(true, d, 0, d); e.bytes({0x63, static_cast<std::uint8_t>(0xc0 | ((d & 7) << 3) | (d & 7))});  // movsxd D, D32
    e.copy(count, s.count_len);                      // cmp I, N
    e.rel32({0xe9}, exit);                           // jmp EXIT
    if (base_load) {
        // The shards' base, read by the counter's add above.
        while ((e.p - out) % 8) e.b(0xcc);
        const auto rel = static_cast<std::int32_t>(e.p - (base_load + 4));
        std::memcpy(base_load, &rel, 4);
        const auto address = reinterpret_cast<std::uint64_t>(counter);
        std::memcpy(e.p, &address, 8);
        e.p += 8;
    }
    return static_cast<std::size_t>(e.p - out);
}

std::uint64_t id_scan_hits(std::size_t which) noexcept {
    if (which > 1) return 0;
    std::uint64_t total = 0;
    for (std::size_t shard = 0; shard < activity_shards; ++shard) total += hits[which][shard][0];
    return total;
}

bool id_scan_sites_match(const unsigned char* base, const IdScanLayout& layout) noexcept {
    if (!layout.count || layout.count > id_scan_site_capacity) return false;
    for (std::size_t i = 0; i < layout.count; ++i) {
        const IdScanSite& s = layout.sites[i];
        if (!s.routine.size || !reviewed_beneath_our_patches(base + s.routine.rva, s.routine.size, s.routine.sha256))
            return false;
        if (s.loop < s.routine.rva || s.exit > s.routine.rva + s.routine.size || s.cover < 5 || s.cover > 8 ||
            s.cover != s.movsxd_len + s.compare_len || s.compare_off != s.movsxd_len)
            return false;
        if (s.exit != s.loop + s.jl_off + s.jl_len || our_ranges_in(base + s.loop, s.exit - s.loop) != 0) return false;
        // The loop's jl closes it; its je goes to FOUND.
        const unsigned char* jl = base + s.loop + s.jl_off;
        if (!((s.jl_len == 2 && jl[0] == 0x7c) || (s.jl_len == 6 && jl[0] == 0x0f && jl[1] == 0x8c))) return false;
        const std::int64_t back = s.jl_len == 2 ? static_cast<std::int8_t>(jl[1]) : rel32_at(jl + 2);
        if (static_cast<std::int64_t>(s.exit) + back != static_cast<std::int64_t>(s.loop)) return false;
        const unsigned char* je = base + s.loop + s.je_off;
        if (!((s.je_len == 2 && je[0] == 0x74) || (s.je_len == 6 && je[0] == 0x0f && je[1] == 0x84))) return false;
        const std::int64_t ahead = s.je_len == 2 ? static_cast<std::int8_t>(je[1]) : rel32_at(je + 2);
        if (static_cast<std::int64_t>(s.loop + s.je_off + s.je_len) + ahead != static_cast<std::int64_t>(s.found)) return false;
    }
    return true;
}

std::size_t prepare_id_scan_patches(const unsigned char* base, const IdScanLayout& layout, LivePatch* out,
                                    std::size_t capacity) noexcept {
    if (layout.count > capacity || !id_scan_sites_match(base, layout)) return 0;
    const std::size_t need = layout.count * id_scan_thunk_max;
    const std::size_t pages = (need + 0xfff) / 0x1000;
    unsigned char* code[16]{};
    if (pages > 16) return 0;
    for (std::size_t i = 0; i < pages; ++i) {
        code[i] = allocate_code_page_near(reinterpret_cast<std::uintptr_t>(base) + layout.sites[0].loop);
        if (!code[i]) return 0;
    }
    std::size_t page = 0, used = 0;
    for (std::size_t i = 0; i < layout.count; ++i) {
        const IdScanSite& s = layout.sites[i];
        if (used + id_scan_thunk_max > 0x1000) { ++page; used = 0; }
        unsigned char* thunk = code[page] + used;
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(thunk);
        const std::uintptr_t image = reinterpret_cast<std::uintptr_t>(base);
        const std::uintptr_t site = image + s.loop;
        // Every jump of the thunk and of the patch must reach in 32 bits.
        for (const std::uintptr_t target : {image + s.found, image + s.exit, site}) {
            const std::int64_t distance = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(at);
            if (distance > INT32_MAX / 2 || distance < INT32_MIN / 2) return 0;
        }
        const void* counter = i == layout.counted[0] ? static_cast<const void*>(hits[0])
                            : i == layout.counted[1] ? static_cast<const void*>(hits[1]) : nullptr;
        used += build_id_scan_thunk(thunk, at, base + s.loop, s, image + s.found, image + s.exit, counter);
        used = (used + 15) & ~std::size_t{15};
        std::memcpy(images[i].original, base + s.loop, s.cover);
        std::memset(images[i].patched, 0xcc, sizeof images[i].patched);
        images[i].patched[0] = 0xe9;
        const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(at) - static_cast<std::int64_t>(site + 5));
        std::memcpy(images[i].patched + 1, &rel, 4);
        out[i] = LivePatch{const_cast<unsigned char*>(base) + s.loop, s.cover, images[i].original, images[i].patched};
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
