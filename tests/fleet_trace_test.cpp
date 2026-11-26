// Feature fleet_trace (bit 2048): the engine's fleet and ship parallel-for kernels, extracted from the installed
// executable, run here on empty worksets, unhooked, hooked through the production observer (src/fleet_trace.cpp),
// through their trampolines and after restoration. Game callbacks are never reached: an empty workset makes each
// kernel return after its first claim. Usage: fleet_trace_test.exe <build-id> <fleet_kernels.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "fleet_trace.hpp"
#include "task_trace.hpp"
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// One executable slot per kernel, like task_trace_test. tools/fleet_kernels.py measures each kernel; all fit.
constexpr std::size_t slot = 0x4000;

// The work state the kernels claim from: next claim at +0, total at +0x18, chunk at +0x20. It sits at the end of a
// readable page with a no-access page after it, so a kernel reading anything past +0x28 (the item array) faults.
struct alignas(8) WorkState { volatile LONG next; std::uint8_t unused[0x14]; std::int32_t total; std::uint32_t pad;
                              std::int32_t chunk; std::uint32_t sentinel; };
static_assert(sizeof(WorkState) == 0x28 && offsetof(WorkState, total) == 0x18 && offsetof(WorkState, chunk) == 0x20);
struct Callable { std::uint64_t sentinel; WorkState* state; };
static_assert(sizeof(Callable) == 16);

struct Guarded {
    std::byte* region = nullptr;
    WorkState* state = nullptr;
    Callable* callable = nullptr;
    Guarded() {
        region = static_cast<std::byte*>(VirtualAlloc(nullptr, 3 * 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        DWORD old;
        check(region && VirtualProtect(region + 4096, 4096, PAGE_NOACCESS, &old), "guard pages");
        state = reinterpret_cast<WorkState*>(region + 4096 - sizeof(WorkState));
        callable = reinterpret_cast<Callable*>(region + 3 * 4096 - sizeof(Callable));
    }
    ~Guarded() { VirtualFree(region, 0, MEM_RELEASE); }
    void* argument(std::uint32_t abi) {
        callable->sentinel = 0x5a5a5a5a5a5a5a5aull;
        callable->state = state;
        return abi == 0 ? static_cast<void*>(state) : static_cast<void*>(callable);
    }
};

// Empty worksets: the first claim is at or past the total. The kernel must add exactly one chunk to `next` and leave
// every other byte as it was.
struct Empty { LONG next; std::int32_t total; std::int32_t chunk; };
constexpr Empty empties[] = {{0, 0, 7}, {9, 9, 1}, {100, 3, 20}, {0, INT32_MIN, 1}, {INT32_MAX - 64, 5, 64}};

static void run_empty(smt::ObservedTask kernel, std::uint32_t abi, Guarded& guarded, const char* what) {
    for (const auto& e : empties) {
        auto* state = guarded.state;
        std::memset(const_cast<LONG*>(&state->next), 0xa5, sizeof(WorkState));
        state->next = e.next; state->total = e.total; state->chunk = e.chunk; state->sentinel = 0xfeedf00d;
        WorkState expected;
        std::memcpy(&expected, state, sizeof expected);
        expected.next = static_cast<LONG>(static_cast<std::uint32_t>(e.next) + static_cast<std::uint32_t>(e.chunk));
        auto* argument = guarded.argument(abi);
        kernel(argument);
        check(std::memcmp(state, &expected, sizeof expected) == 0, what);
        check(guarded.callable->sentinel == 0x5a5a5a5a5a5a5a5aull && guarded.callable->state == state, what);
    }
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build, "named build is reviewed");
    check((build->features & 2048) && build->fleet_trace_count > 0 && build->fleet_trace_count <= smt::fleet_trace_capacity,
          "named build qualifies fleet tracing");
    const std::size_t count = build->fleet_trace_count;

    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private fleet kernel fixture");
    char magic[8]; std::uint32_t listed = 0;
    check(std::fread(magic, 1, 8, input) == 8 && std::memcmp(magic, "SMTFLT01", 8) == 0 &&
          std::fread(&listed, 4, 1, input) == 1 && listed == count, "fleet fixture header and kernel count");
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, count * slot, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(code, "allocate kernel slots");
    // The same table, with each rva moved to its slot, so the production code checks and hooks the copies.
    std::vector<smt::FleetTraceTarget> moved(build->fleet_traces, build->fleet_traces + count);
    for (std::size_t i = 0; i < count; ++i) {
        std::uint32_t header[3];
        check(std::fread(header, 4, 3, input) == 3, "kernel record header");
        const auto& target = build->fleet_traces[i];
        check(header[0] == target.id && header[0] == smt::fleet_trace_first_id + i, "kernel ids run from 101 in order");
        check(header[1] == target.abi && header[1] <= 1, "kernel abi matches the build");
        check(header[2] == target.size && target.size <= slot, "kernel size matches the build and fits a slot");
        check(std::fread(code + i * slot, 1, target.size, input) == target.size, "read kernel");
        char hash[65];
        check(smt::sha256_memory(code + i * slot, target.size, hash) && std::strcmp(hash, target.sha256) == 0,
              "kernel fingerprint");
        moved[i].rva = i * slot;
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    smt::BuildAdapter local = *build;
    local.fleet_traces = moved.data();
    // The guard checks code only in executable memory: a data copy of the right bytes is refused.
    check(!smt::fleet_kernels_match(code, local), "kernels in non-executable memory are refused");
    DWORD old;
    check(VirtualProtect(code, count * slot, PAGE_EXECUTE_READWRITE, &old), "kernel slots executable and writable for mutations");
    check(smt::fleet_kernels_match(code, local), "every copied kernel matches its reviewed bytes");

    // Mutation: one changed byte in any kernel makes the whole feature refuse to hook.
    for (std::size_t i = 0; i < count; ++i) {
        code[i * slot + moved[i].size / 2] ^= 0x40;
        check(!smt::fleet_kernels_match(code, local), "a modified kernel is refused");
        code[i * slot + moved[i].size / 2] ^= 0x40;
    }
    smt::BuildAdapter oversized = local;
    oversized.fleet_trace_count = smt::fleet_trace_capacity + 1;
    check(!smt::fleet_kernels_match(code, oversized), "a table above capacity is refused");
    smt::BuildAdapter empty = local;
    empty.fleet_trace_count = 0;
    check(!smt::fleet_kernels_match(code, empty), "an empty table is refused");

    check(VirtualProtect(code, count * slot, PAGE_EXECUTE_READ, &old) && FlushInstructionCache(GetCurrentProcess(), code, count * slot),
          "kernel slots executable");
    Guarded guarded;
    auto kernel = [&](std::size_t i) { return reinterpret_cast<smt::ObservedTask>(code + i * slot); };
    for (std::size_t i = 0; i < count; ++i) run_empty(kernel(i), moved[i].abi, guarded, "unhooked kernel claims one chunk and returns");

    auto buffer = std::make_unique<smt::TraceBuffer>();
    check(smt::initialize_trace(*buffer, 2048), "initialize trace buffer");
    check(MH_Initialize() == MH_OK, "initialize MinHook");
    check(smt::queue_fleet_trace_hooks(code, local, *buffer), "queue every fleet kernel hook");
    check(MH_ApplyQueued() == MH_OK, "enable fleet kernel hooks");
    const std::size_t runs = sizeof(empties) / sizeof(empties[0]);
    for (std::size_t i = 0; i < count; ++i) {
        run_empty(kernel(i), moved[i].abi, guarded, "observed kernel claims one chunk and returns");
        for (std::size_t r = 0; r < runs; ++r) {
            smt::TraceRecord record;
            check(smt::completed_trace(buffer->records[i * runs + r], record) && record.task == moved[i].id &&
                  record.thread_id == GetCurrentThreadId() && record.end >= record.start, "span published with the kernel's task id");
        }
        auto trampoline = smt::fleet_trace_trampoline(i);
        check(trampoline != nullptr, "trampoline recorded");
        run_empty(trampoline, moved[i].abi, guarded, "trampoline runs the original kernel");
    }
    check(buffer->header.claimed == static_cast<LONG64>(count * runs) && buffer->header.dropped == 0,
          "one span per observed call, none for trampolines");
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK, "disable hooks");
    for (std::size_t i = 0; i < count; ++i) check(MH_RemoveHook(code + i * slot) == MH_OK, "remove hook");
    check(MH_Uninitialize() == MH_OK, "uninitialize MinHook");
    for (std::size_t i = 0; i < count; ++i) run_empty(kernel(i), moved[i].abi, guarded, "restored kernel");
    check(buffer->header.claimed == static_cast<LONG64>(count * runs), "restored kernels emit no spans");
    check(smt::fleet_kernels_match(code, local), "restored kernels hold their reviewed bytes");
    VirtualFree(code, 0, MEM_RELEASE);
    std::printf("PASS: %zu extracted fleet and ship kernels of %s; %zu empty worksets each with guarded state, unhooked, "
                "observed (task ids %u-%u), trampolines and restored; modified-byte, oversized and empty tables refused. "
                "Game callbacks not executed.\n",
                count, build->id, runs, moved.front().id, moved.back().id);
    return 0;
}
