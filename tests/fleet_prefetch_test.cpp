// Feature fleet_prefetch (second word, bit 57): the micro update's third fleet loop and the movement routine's apply
// loop, extracted from the installed executable and run for real at their own RVAs in a fake image, over a model world:
// fleets with their combat parts and orders, the fleet table with stale, missing and empty slots, the loop's fleet id
// list, and the movement records. A trampoline enters each loop with its registers and frame set and the loop's end
// jumps back. The micro step and the movement apply are recording stubs at their RVAs: each logs the four argument
// registers, xmm0, its return address and its stack pointer, then leaves new values in rdx, r8, r9 and xmm0, so the next
// call shows whether anything between two calls changed them. The loops' other callees are stubs too.
//
// The same world runs the same passes with the engine's own calls and through the feature's relays (the call sites
// redirected by the real preparation and writer). It fails unless:
//   - both runs log the same calls in the same order, with the same argument registers, xmm0, return address and stack
//     pointer, and the loops' other callees see the same fleets;
//   - in the apply loop, every call sees the values the call before it left (the loop itself keeps them);
//   - the relays ask for exactly the lines the feature names: the record twice the distance ahead and the fleet of the
//     record the distance ahead, and in the step loop the fleet the distance ahead when its table slot holds one;
//   - the counters say the same;
//   - no relay reads past the end of a loop's array or list (each ends at a page followed by one that faults), for loop
//     counts from 0 to past twice the distance;
//   - the sites hold their reviewed bytes again once restored.
// Usage: fleet_prefetch_test.exe <build-id> <fleet_prefetch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "fleet_prefetch.hpp"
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
using namespace smt::fleet_prefetch_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { micro_code, step_code, movement_code, apply_code, code_count };

static const smt::FleetPrefetchLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

// ---- the log the recording stubs write, and the trampoline's state (read by the naked code below) ----------------------
constexpr std::uint64_t log_capacity = 1u << 17;
extern "C" {
alignas(64) std::uint64_t fp_log[8 * log_capacity];
std::uint64_t fp_log_count = 0;
std::uint64_t fp_log_capacity = log_capacity;
std::uint64_t fp_saved_rsp = 0;     // the test's own stack while a loop runs
std::uint64_t fp_loop_rsp = 0;      // the loop's frame
std::uint64_t fp_loop_rbp = 0;
std::uint64_t fp_loop_entry = 0;    // where the trampoline goes
std::uint64_t fp_count = 0;         // the apply loop's count (r15); the step loop reads its own from the frame
std::uint64_t fp_seed[4] = {0x1111, 0x2222, 0x3333, 0x4444};   // rdx, r8, r9, xmm0 at the loop's entry
}
// Per call: rcx, rdx, r8, r9, xmm0's low half, the return address, rsp at entry, and the kind (1 apply, 2 step).
#define FP_RECORD(kind)                                                                                                    \
    "movq fp_log_count(%rip), %rax\n\t"                                                                                    \
    "cmpq fp_log_capacity(%rip), %rax\n\t"                                                                                 \
    "jae 1f\n\t"                                                                                                           \
    "shlq $6, %rax\n\t"                                                                                                    \
    "leaq fp_log(%rip), %r10\n\t"                                                                                          \
    "addq %r10, %rax\n\t"                                                                                                  \
    "movq %rcx, 0(%rax)\n\t"                                                                                               \
    "movq %rdx, 8(%rax)\n\t"                                                                                               \
    "movq %r8, 16(%rax)\n\t"                                                                                               \
    "movq %r9, 24(%rax)\n\t"                                                                                               \
    "movq %xmm0, 32(%rax)\n\t"                                                                                             \
    "movq (%rsp), %r10\n\t"                                                                                                \
    "movq %r10, 40(%rax)\n\t"                                                                                              \
    "movq %rsp, 48(%rax)\n\t"                                                                                              \
    "movq $" kind ", 56(%rax)\n\t"                                                                                         \
    "1:\n\t"                                                                                                               \
    "incq fp_log_count(%rip)\n\t"                                                                                          \
    "movabsq $0x9e3779b97f4a7c15, %r10\n\t"                                                                                \
    "movq fp_log_count(%rip), %rdx\n\t"                                                                                    \
    "imulq %r10, %rdx\n\t"                                                                                                 \
    "leaq 1(%rdx), %r8\n\t"                                                                                                \
    "leaq 2(%rdx), %r9\n\t"                                                                                                \
    "leaq 3(%rdx), %rax\n\t"                                                                                               \
    "movq %rax, %xmm0\n\t"                                                                                                 \
    "ret\n\t"
extern "C" __attribute__((naked)) void fp_stub_apply() { asm volatile(FP_RECORD("1")); }
extern "C" __attribute__((naked)) void fp_stub_step() { asm volatile(FP_RECORD("2")); }
// The way in: save the callee-saved registers and xmm6-xmm15, move to the loop's frame, give the loop its registers and
// jump. The way out (the loop's end jumps there) restores them and returns to the caller of fp_enter.
extern "C" __attribute__((naked)) void fp_enter() {
    asm volatile(
        "pushq %rbx\n\tpushq %rbp\n\tpushq %rsi\n\tpushq %rdi\n\tpushq %r12\n\tpushq %r13\n\tpushq %r14\n\tpushq %r15\n\t"
        "subq $0xa8, %rsp\n\t"
        "movups %xmm6, 0(%rsp)\n\tmovups %xmm7, 16(%rsp)\n\tmovups %xmm8, 32(%rsp)\n\tmovups %xmm9, 48(%rsp)\n\t"
        "movups %xmm10, 64(%rsp)\n\tmovups %xmm11, 80(%rsp)\n\tmovups %xmm12, 96(%rsp)\n\tmovups %xmm13, 112(%rsp)\n\t"
        "movups %xmm14, 128(%rsp)\n\tmovups %xmm15, 144(%rsp)\n\t"
        "movq %rsp, fp_saved_rsp(%rip)\n\t"
        "movq fp_loop_rsp(%rip), %rsp\n\t"
        "movq fp_loop_rbp(%rip), %rbp\n\t"
        "xorl %esi, %esi\n\txorl %r13d, %r13d\n\txorl %ebx, %ebx\n\txorl %edi, %edi\n\t"
        "movq fp_count(%rip), %r15\n\t"
        "movq fp_seed(%rip), %rdx\n\tmovq fp_seed+8(%rip), %r8\n\tmovq fp_seed+16(%rip), %r9\n\tmovq fp_seed+24(%rip), %xmm0\n\t"
        "jmpq *fp_loop_entry(%rip)\n\t");
}
extern "C" __attribute__((naked)) void fp_leave() {
    asm volatile(
        "movq fp_saved_rsp(%rip), %rsp\n\t"
        "movups 0(%rsp), %xmm6\n\tmovups 16(%rsp), %xmm7\n\tmovups 32(%rsp), %xmm8\n\tmovups 48(%rsp), %xmm9\n\t"
        "movups 64(%rsp), %xmm10\n\tmovups 80(%rsp), %xmm11\n\tmovups 96(%rsp), %xmm12\n\tmovups 112(%rsp), %xmm13\n\t"
        "movups 128(%rsp), %xmm14\n\tmovups 144(%rsp), %xmm15\n\t"
        "addq $0xa8, %rsp\n\t"
        "popq %r15\n\tpopq %r14\n\tpopq %r13\n\tpopq %r12\n\tpopq %rdi\n\tpopq %rsi\n\tpopq %rbp\n\tpopq %rbx\n\t"
        "retq\n\t");
}
extern "C" void fp_enter();

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000;
static int stubs_placed = 0;
static void jump(std::uint64_t from, std::uint64_t to) {
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from + 5));
    image[from] = 0xe9;
    std::memcpy(image + from + 1, &rel, 4);
}
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    jump(rva, slot);
}
static std::uint64_t external_in(int routine, std::uint32_t begin, std::uint32_t end, std::uint32_t kind) {
    for (const auto& e : code[routine].externals)
        if (e.offset >= begin && e.offset < end && e.kind == kind) return e.target;
    check(false, "the routine has the external the test names");
    return 0;
}

// ---- the world -----------------------------------------------------------------------------------------------------------
constexpr std::size_t fleet_size = 0x1400, record_size = 0x400, model_alive = 0x1300;
constexpr std::size_t frame_size = 0x1000;
static std::mt19937_64 rng;
static unsigned char *table = nullptr, *slots = nullptr, *null_fleet = nullptr;
static std::vector<unsigned char*> fleets;
static void* alive_vtable[16];
static std::vector<std::uint32_t> inserted;     // the fleet ids the map insert saw, in order
static std::uint64_t contexts_built = 0;        // the combat context's calls
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static bool stub_alive(const unsigned char* subobject) { return subobject[model_alive - 0x18] != 0; }
static void stub_combat_context(unsigned char* context) { std::memset(context, 0, 0xa8); ++contexts_built; }
static void stub_map_insert(void*, unsigned char* out, std::uint32_t, const std::uint32_t* key, void*) {
    out[8] = 1;   // found: the loop goes straight to freeing its context, which holds nothing
    inserted.push_back(*key);
}
static void stub_trap() { check(false, "a loop called an engine function the test did not provide"); }

// A block of `bytes` whose end is the end of a committed page followed by a page that faults on any access.
static unsigned char* at_page_end(std::size_t bytes) {
    const std::size_t pages = (bytes + 0xfff) / 0x1000 + 1;
    auto* block = static_cast<unsigned char*>(VirtualAlloc(nullptr, pages * 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(block != nullptr, "allocate a guarded block");
    DWORD old = 0;
    check(VirtualProtect(block + (pages - 1) * 0x1000, 0x1000, PAGE_NOACCESS, &old) != 0, "guard the page after the block");
    return block + (pages - 1) * 0x1000 - bytes;
}

static unsigned char* new_fleet(std::uint32_t id) {
    auto* f = static_cast<unsigned char*>(std::calloc(1, fleet_size));
    check(f != nullptr, "allocate a fleet");
    put<void*>(f + 0x18, alive_vtable);
    put<std::uint32_t>(f + fleet_id, id);
    f[model_alive] = pick(0, 9) != 0;                                   // one in ten is not alive: no step call
    const bool combat = pick(0, 4) == 0;                                // one in five fights: the context is built
    put<unsigned char*>(f + 0x810, pick(0, 19) ? f : nullptr);          // the combat part's fleet: itself, or none
    put<std::uint32_t>(f + 0x1268, pick(0, 15) ? 0u : 0x20u);           // bit 5: the combat test is skipped
    put<std::int32_t>(f + 0x32c, combat ? static_cast<std::int32_t>(pick(1, 40)) : 0);
    put<std::int32_t>(f + 0x7b4, combat ? 1 : 0);
    return f;
}

// The fleet table (capacity `capacity`, some slots empty), the loop's id list (`count` ids, some stale or past the table),
// and the movement records (`records`), each record naming a fleet.
struct World { std::uint32_t* ids = nullptr; std::size_t count = 0; unsigned char** records = nullptr; std::size_t record_count = 0; };
static World build_world(std::uint64_t seed, std::size_t count, std::size_t record_count) {
    rng.seed(seed);
    for (unsigned char* f : fleets) std::free(f);
    fleets.clear();
    const std::uint32_t capacity = static_cast<std::uint32_t>(count + 8);
    table = static_cast<unsigned char*>(std::calloc(1, 0x40));
    slots = static_cast<unsigned char*>(std::calloc(capacity, slot_size));
    put<unsigned char*>(table + table_slots, slots);
    put<std::uint32_t>(table + table_capacity, capacity);
    World w;
    w.count = count;
    w.ids = reinterpret_cast<std::uint32_t*>(at_page_end(count * 4));
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(i + 1), id = (1u << 24) | index;
        const int kind = static_cast<int>(pick(0, 19));
        if (kind == 0) { w.ids[i] = (5u << 24) | index; }                      // stale: the slot holds another generation
        else if (kind == 1) { w.ids[i] = (1u << 24) | (capacity + 3); continue; }   // past the table
        else if (kind == 2) { w.ids[i] = id; continue; }                           // an empty slot
        else w.ids[i] = id;
        unsigned char* f = new_fleet(id);
        fleets.push_back(f);
        put<unsigned char*>(slots + index * slot_size + slot_object, f);
    }
    w.record_count = record_count;
    w.records = reinterpret_cast<unsigned char**>(at_page_end(record_count * 8));
    for (std::size_t r = 0; r < record_count; ++r) {
        auto* record = static_cast<unsigned char*>(std::calloc(1, record_size));
        unsigned char* f = fleets.empty() ? null_fleet : fleets[static_cast<std::size_t>(pick(0, static_cast<std::int64_t>(fleets.size()) - 1))];
        put<unsigned char*>(record + record_fleet, f);
        w.records[r] = record;
    }
    put<std::uint32_t*>(image + L->fleet_list_global_rva, w.ids);
    put<unsigned char*>(image + L->fleet_table_global_rva, table);
    return w;
}

// ---- running the loops -----------------------------------------------------------------------------------------------------
static unsigned char* loop_stack = nullptr;
static unsigned char* loop_frame = nullptr;     // the step loop's frame and the movement routine's
static std::vector<const unsigned char*> asked;
static void observe(const unsigned char* address) noexcept { try { asked.push_back(address); } catch (...) {} }

struct Run { std::vector<std::uint64_t> log; std::vector<std::uint32_t> inserted; std::uint64_t contexts = 0;
             std::vector<std::uint64_t> apply_starts; };   // the log's length when each apply loop began
static Run run_loops(const World& w, int passes) {
    Run run;
    fp_log_count = 0;
    inserted.clear();
    contexts_built = 0;
    for (int pass = 0; pass < passes; ++pass) {
        // The apply loop: rbx from 0, r15 the count, rbp the routine's frame with the records' array at +8.
        std::memset(loop_frame, 0, frame_size);
        put<unsigned char**>(loop_frame + frame_records, w.records);
        fp_loop_rsp = reinterpret_cast<std::uint64_t>(loop_stack) + (1u << 20) - 0x4000;
        fp_loop_rbp = reinterpret_cast<std::uint64_t>(loop_frame);
        fp_count = w.record_count;
        fp_loop_entry = reinterpret_cast<std::uint64_t>(image + L->movement.rva + 0x1e8);
        run.apply_starts.push_back(fp_log_count);
        fp_enter();
        // The step loop: rdi from rsi = 0, its count at [rsp + 0x40], rbp = rsp + 0x100 as the micro update's prologue sets.
        const std::uint64_t rsp = reinterpret_cast<std::uint64_t>(loop_stack) + (1u << 20) - 0x8000;
        std::memset(reinterpret_cast<void*>(rsp), 0, 0x800);
        put<std::uint64_t>(reinterpret_cast<unsigned char*>(rsp + 0x40), w.count);
        fp_loop_rsp = rsp;
        fp_loop_rbp = rsp + 0x100;
        fp_count = 0;
        fp_loop_entry = reinterpret_cast<std::uint64_t>(image + L->micro.rva + 0x483);
        fp_enter();
    }
    check(fp_log_count <= log_capacity, "the log holds every call");
    run.log.assign(fp_log, fp_log + 8 * fp_log_count);
    run.inserted = inserted;
    run.contexts = contexts_built;
    return run;
}

// A fault inside the fake image names its RVA; code in the fake image has no unwind data, so a vectored handler sees it.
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

// What the relays must have asked for, from the world and the engine's own call log (the step calls' fleets).
static std::vector<const unsigned char*> expected_asks(const World& w, const Run& engine, int passes) {
    std::vector<const unsigned char*> out;
    std::size_t at = 0;
    const auto fields = [&](const unsigned char* base, const auto& list) { for (const std::size_t f : list) out.push_back(base + f); };
    for (int pass = 0; pass < passes; ++pass) {
        for (std::size_t i = 0; i < w.record_count; ++i, ++at) {
            check(at < engine.log.size() / 8 && engine.log[8 * at + 7] == 1, "the engine's log has the apply calls first");
            if (i == 0)
                for (std::size_t k = 1; k < 2 * distance && k < w.record_count; ++k) fields(w.records[k], record_fields);
            if (i + 2 * distance < w.record_count) fields(w.records[i + 2 * distance], record_fields);
            if (i + distance < w.record_count) fields(get<const unsigned char*>(w.records[i + distance] + record_fleet), apply_fleet_fields);
        }
        // The step loop calls the step for each alive fleet in list order; the index of each call is found again here.
        std::size_t index = 0;
        while (at < engine.log.size() / 8 && engine.log[8 * at + 7] == 2) {
            const auto* fleet = reinterpret_cast<const unsigned char*>(engine.log[8 * at]);
            while (index < w.count) {
                const std::uint32_t slot = w.ids[index] & slot_mask;
                const unsigned char* f = slot < get<std::uint32_t>(table + table_capacity)
                                             ? get<const unsigned char*>(slots + slot * slot_size + slot_object) : nullptr;
                const unsigned char* looked = f && get<std::uint32_t>(f + fleet_id) == w.ids[index] ? f : null_fleet;
                if (looked == fleet && looked[model_alive]) break;
                ++index;
            }
            check(index < w.count, "each step call's fleet is a fleet of the list, in order");
            if (index + distance < w.count) {
                const std::uint32_t slot = w.ids[index + distance] & slot_mask;
                if (slot < get<std::uint32_t>(table + table_capacity))
                    if (const unsigned char* f = get<const unsigned char*>(slots + slot * slot_size + slot_object))
                        fields(f, step_fleet_fields);
            }
            ++index;
            ++at;
        }
    }
    check(at == engine.log.size() / 8, "every logged call is an apply or a step of its pass");
    return out;
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: fleet_prefetch_test <build-id> <fleet_prefetch.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::fleet_prefetch)) != 0, "the build offers fleet_prefetch");
    L = &build->fleet_prefetch;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private fleet prefetch fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTFPF01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == code_count, "fixture header");
    for (auto& c : code) {
        std::uint32_t size = 0, externals = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
        c.externals.resize(externals);
        for (auto& e : c.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
                  "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[code_count] = {&L->micro, &L->step, &L->movement, &L->apply};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    loop_stack = static_cast<unsigned char*>(VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    loop_frame = static_cast<unsigned char*>(VirtualAlloc(nullptr, frame_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && loop_stack != nullptr && loop_frame != nullptr, "allocate the fake image and the loop's stack");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    check(smt::fleet_prefetch_routines_match(image, *L), "the fake image holds the reviewed routines and calls");
    for (const std::uint64_t at : {L->movement.rva + 0x100, L->micro.rva + 0x700, L->step_call + 1, L->apply_call + 1}) {
        image[at] ^= 0x5a;
        check(!smt::fleet_prefetch_routines_match(image, *L), "a changed routine or call site is refused");
        image[at] ^= 0x5a;
    }
    std::uint8_t apply_site[5], step_site[5];
    std::memcpy(apply_site, image + L->apply_call, 5);
    std::memcpy(step_site, image + L->step_call, 5);

    // The two per-fleet routines record; the step loop's other callees answer from the model or trap; the loops' ends
    // and the step loop's early exit go back to the test.
    place_stub(L->apply.rva, reinterpret_cast<const void*>(&fp_stub_apply));
    place_stub(L->step.rva, reinterpret_cast<const void*>(&fp_stub_step));
    const std::uint32_t body = 0x4a2, body_end = 0x753;
    const std::uint64_t context = external_in(micro_code, 0x528, 0x52d, 0), insert = external_in(micro_code, 0x64f, 0x654, 0);
    std::vector<std::uint64_t> stubbed{L->apply.rva, L->step.rva};
    for (const auto& e : code[micro_code].externals) {
        if (e.kind != 0 || e.offset < body || e.offset >= body_end) continue;
        bool seen = false;
        for (const auto s : stubbed) seen |= s == e.target;
        if (seen) continue;
        stubbed.push_back(e.target);
        place_stub(e.target, e.target == context ? reinterpret_cast<const void*>(&stub_combat_context)
                             : e.target == insert ? reinterpret_cast<const void*>(&stub_map_insert)
                                                  : reinterpret_cast<const void*>(&stub_trap));
    }
    for (auto& slot : alive_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    alive_vtable[0x20 / 8] = reinterpret_cast<void*>(&stub_alive);
    null_fleet = static_cast<unsigned char*>(std::calloc(1, fleet_size));
    put<void*>(null_fleet + 0x18, alive_vtable);
    put<unsigned char*>(image + external_in(micro_code, 0x4df, 0x4e6, 2), null_fleet);
    place_stub(L->movement.rva + 0x205, reinterpret_cast<const void*>(&fp_leave));
    place_stub(L->micro.rva + 0x753, reinterpret_cast<const void*>(&fp_leave));
    place_stub(L->micro.rva + 0x75a, reinterpret_cast<const void*>(&fp_leave));
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    // The relays, prepared and written as SMT_Initialize does; first the engine's own calls run.
    smt::configure_fleet_prefetch(image, *L);
    smt::CallRedirect redirects[smt::fleet_prefetch_sites];
    check(smt::prepare_fleet_prefetch(image, *L, redirects) == smt::fleet_prefetch_sites, "the two redirects are prepared");
    smt::set_fleet_prefetch_observer(&observe);
    // The micro step loop's volatile registers at its call hold what the stubs before it left; the stubs' own memory must
    // not move between runs (a vector growing at another point), or those leftovers differ and hide what the relay keeps.
    inserted.reserve(1u << 16);
    asked.reserve(1u << 20);

    const std::size_t sizes[] = {0, 1, distance - 1, distance, distance + 1, 2 * distance - 1, 2 * distance, 2 * distance + 1, 97, 600};
    std::uint64_t seed = 11;
    for (const std::size_t n : sizes) {
        for (const std::size_t records : {n, n / 2 + 3}) {
            const int passes = 3;
            const World w = build_world(++seed, n, records);
            asked.clear();
            smt::reset_fleet_prefetch_for_tests();
            const Run engine = run_loops(w, passes);
            check(asked.empty() && smt::fleet_prefetch_totals().apply_calls == 0, "the engine's own calls ask for nothing");
            check(smt::apply_call_redirects(redirects, smt::fleet_prefetch_sites), "the calls are redirected");
            const Run relayed = run_loops(w, passes);
            check(smt::apply_call_redirects(redirects, smt::fleet_prefetch_sites, true), "the calls are put back");
            check(!std::memcmp(image + L->apply_call, apply_site, 5) && !std::memcmp(image + L->step_call, step_site, 5),
                  "the sites hold their reviewed bytes again");

            check(engine.log.size() == relayed.log.size(), "the same number of calls through the relays");
            for (std::size_t k = 0; k < engine.log.size(); ++k)
                if (engine.log[k] != relayed.log[k]) {
                    static const char* what[8] = {"rcx", "rdx", "r8", "r9", "xmm0", "return address", "rsp", "routine"};
                    std::fprintf(stderr, "call %zu: %s differs through the relay (%#llx, engine %#llx)\n", k / 8, what[k % 8],
                                 static_cast<unsigned long long>(relayed.log[k]), static_cast<unsigned long long>(engine.log[k]));
                    check(false, "a relayed call differs from the engine's");
                }
            check(engine.inserted == relayed.inserted && engine.contexts == relayed.contexts,
                  "the step loop's other callees see the same fleets through the relays");
            // In the apply loop nothing between two calls touches rdx, r8, r9 or xmm0: each call sees what the one before
            // left, and a pass's first apply call sees what the trampoline set.
            for (std::size_t c = 0; c < relayed.log.size() / 8; ++c) {
                if (relayed.log[8 * c + 7] != 1) continue;
                bool first = false;
                for (const std::uint64_t start : relayed.apply_starts) first |= start == c;
                const std::uint64_t left = 0x9e3779b97f4a7c15ull * c;
                const std::uint64_t want[4] = {first ? fp_seed[0] : left, first ? fp_seed[1] : left + 1,
                                               first ? fp_seed[2] : left + 2, first ? fp_seed[3] : left + 3};
                for (int r = 0; r < 4; ++r) check(relayed.log[8 * c + 1 + r] == want[r], "an apply call sees the registers the loop kept");
            }
            const std::vector<const unsigned char*> want = expected_asks(w, engine, passes);
            check(asked == want, "the relays ask for exactly the lines the feature names, in order");
            const smt::FleetPrefetchTotals t = smt::fleet_prefetch_totals();
            std::uint64_t applies = 0, steps = 0;
            for (std::size_t c = 0; c < engine.log.size() / 8; ++c) (engine.log[8 * c + 7] == 1 ? applies : steps) += 1;
            check(t.apply_calls == applies && t.step_calls == steps, "every call went through its relay");
            check(t.apply_ahead == passes * (w.record_count > distance ? w.record_count - distance : 0),
                  "the apply relay reads ahead for every record the distance before the end");
            check(t.step_ahead + t.step_missing <= t.step_calls, "the step relay's counts add up");
        }
    }
    smt::set_fleet_prefetch_observer(nullptr);
    std::puts("fleet_prefetch_test: both loops through the relays equal the engine's own calls, registers, stack and "
              "callees; the lines asked for are the named ones; nothing read past the arrays");
    return 0;
}
