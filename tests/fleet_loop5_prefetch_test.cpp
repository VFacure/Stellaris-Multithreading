// Feature fleet_loop5_prefetch (second word, bit 13): the micro update's fifth loop's lookup call, extracted from the
// installed executable with the whole micro update and placed at its RVA in a fake image, run as the loop runs it: the
// loop's place in r15 and count in r12, every argument register seeded, the call executed at its own address, the
// lookup a recording stub that logs its four argument registers, xmm0, its return address and stack pointer, and the
// instruction after the call leaving to the test. A model fleet list (ending right before a page that faults) and fleet
// table (stale, empty and past-the-table entries now and then) give the relay its reads.
//
// The four settings of combat_map_lean and fleet_loop5_prefetch are checked on the one shared site:
//   neither: the engine's call;
//   only fleet_loop5_prefetch: the relay, jumping to the engine's lookup: the same call, registers, return address and
//     stack as the engine's (the observer zeroes every argument register on the relay's C++ side), exactly the named
//     lines asked for, the counters naming them;
//   only combat_map_lean: the site's redirect ends at combat_map_lean's lookup, as before this feature;
//   both: the site's redirect ends at the relay, whose target is combat_map_lean's lookup, and run (with a recording
//     stand-in for combat_map_lean's lookup) it gives the same call and asks as above;
// and preparing the two in either order gives the same site bytes and the same final jump. A changed routine, call
// site or target is refused, and the site holds its reviewed bytes again once restored.
// Usage: fleet_loop5_prefetch_test.exe <build-id> <fleet_loop5_prefetch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "combat_map_lean.hpp"
#include "fleet_loop5_prefetch.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::fleet_loop5_prefetch_shape;

static const smt::FleetLoop5PrefetchLayout* L = nullptr;
static const smt::CombatMapLeanLayout* M = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;

// ---- the harness and the recording lookup ------------------------------------------------------------------------------
extern "C" {
std::uint64_t fl_in[8], fl_log[8], fl_saved_rsp = 0, fl_calls = 0;
const void* fl_site = nullptr;
}
// fl_in: r15, r12, rcx, rdx, r8, r9, xmm0. The site is entered with rsp on a 16-byte boundary, as at a call.
extern "C" __attribute__((naked)) void fl_enter() {
    asm volatile(
        "pushq %rbx\n\tpushq %rbp\n\tpushq %rsi\n\tpushq %rdi\n\tpushq %r12\n\tpushq %r13\n\tpushq %r14\n\tpushq %r15\n\t"
        "subq $0x48, %rsp\n\t"
        "movq %rsp, fl_saved_rsp(%rip)\n\t"
        "movq fl_in(%rip), %r15\n\tmovq fl_in+8(%rip), %r12\n\tmovq fl_in+16(%rip), %rcx\n\tmovq fl_in+24(%rip), %rdx\n\t"
        "movq fl_in+32(%rip), %r8\n\tmovq fl_in+40(%rip), %r9\n\tmovq fl_in+48(%rip), %xmm0\n\t"
        "jmpq *fl_site(%rip)\n\t");
}
extern "C" __attribute__((naked)) void fl_leave() {
    asm volatile(
        "movq fl_saved_rsp(%rip), %rsp\n\t"
        "addq $0x48, %rsp\n\t"
        "popq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rdi\n\tpopq %rsi\n\tpopq %rbp\n\tpopq %rbx\n\t"
        "retq\n\t");
}
// The lookup: logs rcx, rdx, r8, r9, xmm0, its return address, its rsp and r15, then returns.
extern "C" __attribute__((naked)) void fl_stub_lookup() {
    asm volatile(
        "movq %rcx, fl_log(%rip)\n\tmovq %rdx, fl_log+8(%rip)\n\tmovq %r8, fl_log+16(%rip)\n\tmovq %r9, fl_log+24(%rip)\n\t"
        "movq %xmm0, fl_log+32(%rip)\n\tmovq (%rsp), %rax\n\tmovq %rax, fl_log+40(%rip)\n\tmovq %rsp, fl_log+48(%rip)\n\t"
        "movq %r15, fl_log+56(%rip)\n\tincq fl_calls(%rip)\n\t"
        "retq\n\t");
}
extern "C" void fl_enter();

static void jump(std::uint64_t from, const void* to) {
    // A 14-byte `jmp qword ptr [rip]` at `from`.
    unsigned char* p = image + from;
    p[0] = 0xff; p[1] = 0x25; std::memset(p + 2, 0, 4);
    std::memcpy(p + 6, &to, 8);
}

// ---- the world ----------------------------------------------------------------------------------------------------------
static std::vector<unsigned char*> objects;
static unsigned char* zeroed(std::size_t bytes) {
    auto* p = static_cast<unsigned char*>(std::calloc(1, bytes));
    check(p != nullptr, "allocate");
    objects.push_back(p);
    return p;
}
static std::uint32_t* at_page_end(std::size_t count) {
    const std::size_t bytes = count * 4, pages = (bytes + 0xfff) / 0x1000 + 1;
    auto* block = static_cast<unsigned char*>(VirtualAlloc(nullptr, pages * 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(block != nullptr, "allocate a guarded block");
    DWORD old = 0;
    check(VirtualProtect(block + (pages - 1) * 0x1000, 0x1000, PAGE_NOACCESS, &old) != 0, "guard the page after the list");
    return reinterpret_cast<std::uint32_t*>(block + (pages - 1) * 0x1000 - bytes);
}
struct World { std::uint32_t* ids = nullptr; std::uint64_t count = 0; unsigned char* table = nullptr; };
static World build_world(std::uint64_t seed, std::uint64_t count) {
    std::mt19937_64 rng(seed);
    const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    for (unsigned char* p : objects) std::free(p);
    objects.clear();
    World w;
    w.count = count;
    const std::uint32_t capacity = static_cast<std::uint32_t>(count + 8);
    w.table = zeroed(0x40);
    unsigned char* slots = zeroed(static_cast<std::size_t>(capacity) * slot_size + 0x10);
    put<unsigned char*>(w.table + table_slots, slots);
    put<std::uint32_t>(w.table + table_capacity, capacity);
    w.ids = at_page_end(count ? count : 1) + (count ? 0 : 1);
    for (std::uint64_t i = 0; i < count; ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(i + 1), id = (1u << 24) | index;
        const int kind = pick(0, 19);
        if (kind == 1) { w.ids[i] = (1u << 24) | (capacity + 3); continue; }   // past the table
        if (kind == 2) { w.ids[i] = id; continue; }                           // an empty slot
        w.ids[i] = kind == 0 ? (9u << 24) | index : id;                       // stale: the slot holds another generation
        unsigned char* fleet = zeroed(fleet_id + 0x40);
        put<std::uint32_t>(fleet + fleet_id, id);
        put<unsigned char*>(slots + index * slot_size + slot_object, fleet);
    }
    put<std::uint32_t*>(image + L->fleet_list_global_rva, w.ids);
    put<unsigned char*>(image + L->fleet_table_global_rva, w.table);
    return w;
}
static const unsigned char* slot_in(const World& w, std::uint32_t id) {
    const std::uint32_t i = id & slot_mask;
    return i < get<std::uint32_t>(w.table + table_capacity) ? get<const unsigned char*>(w.table + table_slots) + i * slot_size + slot_object : nullptr;
}
struct Expected { std::vector<const unsigned char*> asks; std::uint64_t fleets = 0, missing = 0; };
static Expected expected(const World& w, std::uint64_t index) {
    Expected out;
    const std::uint64_t left = w.count - index;
    if (left > 2) { if (const unsigned char* s = slot_in(w, w.ids[index + 2])) out.asks.push_back(s); else ++out.missing; }
    if (left > 1) {
        const std::uint32_t id = w.ids[index + 1];
        const unsigned char* s = slot_in(w, id);
        const unsigned char* fleet = s ? get<const unsigned char*>(s) : nullptr;
        if (fleet && get<std::uint32_t>(fleet + fleet_id) == id) { out.asks.push_back(fleet + fleet_id); ++out.fleets; }
        else ++out.missing;
    }
    return out;
}

static std::vector<const unsigned char*> asked;
static void observe(const unsigned char* address) noexcept {
    try { asked.push_back(address); } catch (...) {}
    asm volatile("xorps %%xmm0, %%xmm0\n\txorps %%xmm1, %%xmm1\n\txorps %%xmm2, %%xmm2\n\txorps %%xmm3, %%xmm3\n\t"
                 "xorl %%ecx, %%ecx\n\txorl %%edx, %%edx\n\txorl %%r8d, %%r8d\n\txorl %%r9d, %%r9d\n\t"
                 ::: "xmm0", "xmm1", "xmm2", "xmm3", "rcx", "rdx", "r8", "r9", "memory");
}
// One run of the site at place `index` of `count`; returns the lookup's log.
static std::vector<std::uint64_t> run_site(std::uint64_t index, std::uint64_t count) {
    fl_in[0] = index; fl_in[1] = count;
    fl_in[2] = 0x1111111111111111ull ^ index; fl_in[3] = 0x2222222222222222ull; fl_in[4] = 0x3333333333333333ull ^ count;
    fl_in[5] = 0x4444444444444444ull; fl_in[6] = 0x5555555555555555ull ^ (index << 8);
    const std::uint64_t before = fl_calls;
    std::memset(fl_log, 0, sizeof fl_log);
    fl_enter();
    check(fl_calls == before + 1, "the lookup ran once");
    return std::vector<std::uint64_t>(fl_log, fl_log + 8);
}

// The function a prepared redirect's thunk jumps to.
static const void* final_target(const smt::CallRedirect& r) {
    std::int32_t rel = 0;
    std::memcpy(&rel, r.patched + 1, 4);
    const unsigned char* thunk = r.site + 5 + rel;
    check(thunk[0] == 0xff && thunk[1] == 0x25 && get<std::int32_t>(thunk + 2) == 0, "the thunk is jmp qword ptr [rip]");
    return get<const void*>(thunk + 6);
}

static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx (data %#llx)\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at),
                 static_cast<unsigned long long>(info->ExceptionRecord->NumberParameters > 1 ? info->ExceptionRecord->ExceptionInformation[1] : 0));
    std::fflush(stderr);
    std::_Exit(1);
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: fleet_loop5_prefetch_test <build-id> <fleet_loop5_prefetch.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::fleet_loop5_prefetch)) != 0, "the build offers fleet_loop5_prefetch");
    check((build->features2 & smt::bit(smt::Feature2::combat_map_lean)) != 0, "the build offers combat_map_lean");
    L = &build->fleet_loop5_prefetch;
    M = &build->combat_map_lean;
    check(L->lookup_call == M->lookup_call && L->lookup_target == M->lookup_target, "the two features name one site");
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private fleet loop 5 fixture");
    char magic[8];
    std::uint32_t routine_count = 0, size = 0, externals = 0;
    std::uint64_t rva = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTFL501", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == 1, "fixture header");
    check(std::fread(&rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
    std::vector<unsigned char> bytes(size);
    check(std::fread(bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
    for (std::uint32_t i = 0; i < externals; ++i) {
        std::uint32_t kind = 0, offset = 0;
        std::uint64_t target = 0;
        check(std::fread(&kind, 4, 1, input) == 1 && std::fread(&offset, 4, 1, input) == 1 && std::fread(&target, 8, 1, input) == 1,
              "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(rva == L->micro.rva && smt::routine_matches(L->micro, bytes.data(), bytes.size()), "the fixture's routine is the build's micro update");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "allocate the fake image");
    std::memcpy(image + rva, bytes.data(), size);
    check(smt::fleet_loop5_prefetch_routines_match(image, *L), "the fake image holds the reviewed routine and call");
    for (const std::uint64_t at : {L->micro.rva + 0x40, L->lookup_call + 1, L->micro.rva + L->micro.size - 1}) {
        image[at] ^= 0x5a;
        check(!smt::fleet_loop5_prefetch_routines_match(image, *L), "a changed routine or call site is refused");
        image[at] ^= 0x5a;
    }
    {
        smt::FleetLoop5PrefetchLayout wrong = *L;
        wrong.lookup_target += 0x10;
        check(!smt::fleet_loop5_prefetch_routines_match(image, wrong), "a call to another target is refused");
        wrong = *L;
        wrong.lookup_call = L->micro.rva + L->micro.size - 2;
        check(!smt::fleet_loop5_prefetch_routines_match(image, wrong), "a call site past the routine is refused");
    }
    std::uint8_t site[5];
    std::memcpy(site, image + L->lookup_call, 5);

    // The lookup at its RVA records; the instruction after the call leaves to the test.
    jump(L->lookup_target, reinterpret_cast<const void*>(&fl_stub_lookup));
    jump(L->lookup_call + 5, reinterpret_cast<const void*>(&fl_leave));
    FlushInstructionCache(GetCurrentProcess(), image, image_size);
    fl_site = image + L->lookup_call;
    smt::set_fleet_loop5_prefetch_observer(&observe);
    const void* relay = smt::fleet_loop5_prefetch_relay_address();
    const void* lean_lookup = reinterpret_cast<const void*>(&smt_combat_map_lookup);

    // Only combat_map_lean: its lookup, as before this feature; the same with the chain argument left out.
    {
        smt::CallRedirect made[smt::combat_map_lean_sites];
        check(smt::prepare_combat_map_lean(image, *M, made) == smt::combat_map_lean_sites, "combat_map_lean prepares");
        check(made[0].site == image + L->lookup_call && final_target(made[0]) == lean_lookup,
              "only combat_map_lean: the site ends at combat_map_lean's lookup");
    }
    // Both, prepared in either order: the site ends at the relay, the relay at combat_map_lean's lookup.
    smt::CallRedirect both_a[smt::combat_map_lean_sites], both_b[smt::combat_map_lean_sites];
    smt::configure_fleet_loop5_prefetch(image, *L, lean_lookup);
    check(smt::prepare_combat_map_lean(image, *M, both_a, relay) == smt::combat_map_lean_sites, "both: combat_map_lean prepares through the relay");
    const void* target_a = smt_fleet_loop5_prefetch_target;
    check(smt::prepare_combat_map_lean(image, *M, both_b, relay) == smt::combat_map_lean_sites, "both, the other order: prepares");
    smt::configure_fleet_loop5_prefetch(image, *L, lean_lookup);
    check(final_target(both_a[0]) == relay && final_target(both_b[0]) == relay && target_a == lean_lookup &&
              smt_fleet_loop5_prefetch_target == lean_lookup && !std::memcmp(both_a[0].original, both_b[0].original, 5),
          "both, either order: the site ends at the relay and the relay at combat_map_lean's lookup");
    // Only fleet_loop5_prefetch: the relay, jumping to the engine's lookup.
    smt::configure_fleet_loop5_prefetch(image, *L, nullptr);
    smt::CallRedirect alone[smt::fleet_loop5_prefetch_sites];
    check(smt::prepare_fleet_loop5_prefetch(image, *L, alone) == 1 && final_target(alone[0]) == relay &&
              smt_fleet_loop5_prefetch_target == image + L->lookup_target,
          "only fleet_loop5_prefetch: the site ends at the relay and the relay at the engine's lookup");

    const std::uint64_t counts[] = {0, 1, 2, 3, 4, 9, 97, 600};
    std::uint64_t seed = 5, runs = 0, total_asked = 0;
    for (const std::uint64_t n : counts) {
        const World w = build_world(++seed, n);
        for (std::uint64_t i = 0; i < std::max<std::uint64_t>(n, 1); ++i) {
            if (n == 0) break;
            // Neither: the engine's call.
            asked.clear();
            smt::reset_fleet_loop5_prefetch_for_tests();
            const std::vector<std::uint64_t> engine = run_site(i, n);
            check(asked.empty() && smt::fleet_loop5_prefetch_totals().calls == 0, "the engine's own call asks for nothing");
            // Only fleet_loop5_prefetch.
            check(smt::apply_call_redirects(alone, 1), "the call is redirected to the relay");
            const std::vector<std::uint64_t> through_engine = run_site(i, n);
            check(smt::apply_call_redirects(alone, 1, true), "the call is put back");
            check(!std::memcmp(image + L->lookup_call, site, 5), "the site holds its reviewed bytes again");
            check(through_engine == engine, "only fleet_loop5_prefetch: the engine's call, registers, return address and stack");
            const Expected want = expected(w, i);
            check(asked == want.asks, "the relay asks for exactly the named lines of the fleets ahead, in order");
            // Both: the relay jumping to a recording stand-in for combat_map_lean's lookup.
            asked.clear();
            check(smt::apply_call_redirects(both_a, 1), "both: the call is redirected through the relay");
            smt_fleet_loop5_prefetch_target = reinterpret_cast<const void*>(&fl_stub_lookup);
            const std::vector<std::uint64_t> through_lean = run_site(i, n);
            smt_fleet_loop5_prefetch_target = image + L->lookup_target;
            check(smt::apply_call_redirects(both_a, 1, true), "both: the call is put back");
            check(through_lean == engine, "both: the engine's arguments, return address, stack and place reach the lookup");
            check(asked == want.asks, "both: the same lines asked for");
            const smt::FleetLoop5PrefetchTotals t = smt::fleet_loop5_prefetch_totals();
            check(t.calls == 2 && t.fleets == 2 * want.fleets && t.missing == 2 * want.missing, "the counters name what was asked for");
            total_asked += asked.size();
            runs += 3;
        }
    }
    smt::set_fleet_loop5_prefetch_observer(nullptr);
    std::printf("fleet_loop5_prefetch_test on %s: the shared lookup site in all four settings; through the relay the engine's "
                "call, registers, return address and stack over %llu runs; %llu lines asked for, exactly the named ones; "
                "either install order gives the same final jump\n", argv[1], static_cast<unsigned long long>(runs),
                static_cast<unsigned long long>(total_asked));
    return 0;
}
