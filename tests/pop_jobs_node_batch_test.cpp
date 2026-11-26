// Feature pop_jobs_node_batch: the part of the engine's job promotion routine that moves pops into a pop group, and the
// engine's node rebuild routine, extracted from the installed executable. The promotion code is entered where its two
// paths part (the destination pop group exists, or has to be created) and left at its next call. Plain, a move into a
// created pop group rebuilds the source group's node and the new group's at once. With the production hook installed
// on the rebuild routine through MinHook, neither is rebuilt there: both stay dirty, and the next reader rebuilds
// them. A move into an existing pop group, and every other caller of the rebuild routine, are untouched. The pop
// groups and nodes are test objects; tools/pop_jobs_node_batch.py checks the sites against the instructions.
// Usage: pop_jobs_node_batch_test.exe <build-id> <pop_jobs_node_batch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "colony_batch.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// ---- The fixture ----
struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
struct Fixture { std::uint64_t entry, leave; Extracted rebuild, promotions; };

static Fixture read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    Fixture fixture;
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTPJN01", 8) && std::fread(&fixture.entry, 8, 1, input) == 1 &&
          std::fread(&fixture.leave, 8, 1, input) == 1 && std::fread(&routines, 4, 1, input) == 1 && routines == 2, "fixture header");
    for (Extracted* routine : {&fixture.rebuild, &fixture.promotions}) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&routine->rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              std::fread(&count, 4, 1, input) == 1 && size && size < 0x10000 && count < 0x1000, "routine header");
        routine->code.resize(size);
        check(std::fread(routine->code.data(), 1, size, input) == size, "routine bytes");
        routine->externals.resize(count);
        for (auto& e : routine->externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return fixture;
}

// ---- Test objects. These fields are the engine's own, in the fixture's instructions; the hook reads none of them. ----
constexpr std::size_t node_id = 0x8, node_calc = 0x48, node_modifier = 0x50, node_dirty = 0x108, node_owner = 0x1c0;
constexpr std::size_t object_validity = 0x8, group_id = 0x10, group_node = 0x18, group_size = 0x200;
template <class Value> static void put(unsigned char* at, Value value) { std::memcpy(at, &value, sizeof value); }
template <class Value> static Value get(const unsigned char* at) { Value value; std::memcpy(&value, at, sizeof value); return value; }

struct Group { unsigned char block[group_size] = {}; int rebuilds = 0; unsigned char* node() { return block + group_node; } };
static bool object_valid(void*) { return true; }
static bool object_invalid(void*) { return false; }
static const void* valid_table[2] = {nullptr, reinterpret_cast<const void*>(&object_valid)};
static const void* invalid_table[2] = {nullptr, reinterpret_cast<const void*>(&object_invalid)};
static std::uint64_t calc(void*, void* node) { ++get<Group*>(static_cast<unsigned char*>(node) + node_owner)->rebuilds; return 0; }
static void modifier_reset(void*, void*) {}
static const void* delegate_table[3] = {nullptr, nullptr, reinterpret_cast<const void*>(&calc)};
static const void* delegate_object[1] = {delegate_table};
static const void* modifier_table[14] = {};
static void make_group(Group& group, std::uint32_t id) {
    group = Group{};
    put(group.block + object_validity, static_cast<const void*>(valid_table));
    put(group.block + group_id, id);
    put(group.node() + node_id, id);
    put(group.node() + node_calc, static_cast<const void*>(delegate_object));
    put(group.node() + node_modifier, static_cast<const void*>(modifier_table));
    put(group.node() + node_owner, &group);
}

// ---- What the promotion code calls ----
struct Move { void* destination; void* source; std::uint32_t amount; };
static std::vector<Move> first_moves, second_moves;
static void* created_group = nullptr;
static int creations = 0;
static unsigned char colony_token;
static void first_move(void* destination, void* source, std::uint32_t amount, std::uint32_t) { first_moves.push_back({destination, source, amount}); }
static void second_move(void* destination, void* source, std::uint32_t amount, void*) { second_moves.push_back({destination, source, amount}); }
static void* create_group(void* colony, void*) {
    check(colony == &colony_token, "the new pop group is created in the routine's colony");
    ++creations;
    return created_group;
}
static void* jump[5];
[[noreturn]] static void leave_promotions() { __builtin_longjmp(jump, 1); }

// ---- Entering the promotion code: the registers and the frame its instructions read between entry and exit ----
constexpr std::uint32_t amount = 1;
static unsigned char* enter_code = nullptr;
static unsigned char* stack_top = nullptr;
static unsigned char frame[0x400];
static unsigned char job_list[0x200];
static void (*engine_rebuild)(void* node) = nullptr;

// Runs the engine's code from the entry to its next call, with `candidate` as the destination the lookup found.
__attribute__((noinline)) static void promote(const unsigned char* entry, void* candidate, void* source) {
    std::memset(frame, 0, sizeof frame);
    std::memset(job_list, 0, sizeof job_list);
    unsigned char* const base = frame + 0x200;  // rbp
    put(base + 0x77, std::uint32_t{1});         // one job left in the list the routine trims after the move
    put(job_list + 0x154, std::uint32_t{1});
    put(stack_top + 0x30, static_cast<void*>(&colony_token));
    // mov rsp ; mov rbp ; mov rdi ; mov r14 ; mov r15 ; mov r12 ; mov rsi ; mov rax ; jmp rax
    unsigned char* p = enter_code;
    const auto load = [&](std::initializer_list<unsigned char> opcode, std::uint64_t value) {
        for (const unsigned char byte : opcode) *p++ = byte;
        std::memcpy(p, &value, 8); p += 8;
    };
    load({0x48, 0xbc}, reinterpret_cast<std::uint64_t>(stack_top));
    load({0x48, 0xbd}, reinterpret_cast<std::uint64_t>(base));
    load({0x48, 0xbf}, reinterpret_cast<std::uint64_t>(candidate));
    load({0x49, 0xbe}, reinterpret_cast<std::uint64_t>(source));
    load({0x49, 0xbf}, reinterpret_cast<std::uint64_t>(job_list));
    load({0x49, 0xbc}, std::uint64_t{amount} + 4);
    load({0x48, 0xbe}, std::uint64_t{amount});
    load({0x48, 0xb8}, reinterpret_cast<std::uint64_t>(entry));
    *p++ = 0xff; *p++ = 0xe0;
    FlushInstructionCache(GetCurrentProcess(), enter_code, 0x100);
    if (__builtin_setjmp(jump) == 0) reinterpret_cast<void (*)()>(enter_code)();
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::pop_jobs_node_batch), "named build offers the pop-job node batch");
    const smt::PopJobsNodeLayout& reviewed = build->pop_jobs_node_batch;
    const Fixture fixture = read_fixture(argv[2]);
    const Extracted& promotions = fixture.promotions;
    check(fixture.rebuild.rva == reviewed.rebuild.rva && smt::routine_matches(reviewed.rebuild, fixture.rebuild.code.data(), fixture.rebuild.code.size()) &&
          promotions.rva == reviewed.promotions.rva && smt::routine_matches(reviewed.promotions, promotions.code.data(), promotions.code.size()),
          "each fixture routine is the build's");
    check(fixture.entry > promotions.rva && fixture.entry < reviewed.source_site && reviewed.source_site < reviewed.created_site &&
          reviewed.created_site < fixture.leave && fixture.leave < promotions.rva + promotions.code.size(),
          "entry, the two sites and the exit lie in that order inside the promotion routine");

    // ---- Fingerprints through the production check ----
    int refused = 0;
    {
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(image, "image");
        smt::BuildAdapter local = *build;
        smt::PopJobsNodeLayout& placed = local.pop_jobs_node_batch;
        const std::size_t rebuild_at = 0x100, promotions_at = 0x1000;
        std::memcpy(image + rebuild_at, fixture.rebuild.code.data(), fixture.rebuild.code.size());
        std::memcpy(image + promotions_at, promotions.code.data(), promotions.code.size());
        placed.rebuild.rva = rebuild_at;
        placed.promotions.rva = promotions_at;
        placed.source_site = promotions_at + (reviewed.source_site - promotions.rva);
        placed.created_site = promotions_at + (reviewed.created_site - promotions.rva);
        check(smt::pop_jobs_node_routines_match(image, local), "the reviewed routines are accepted");
        for (const std::size_t at : {rebuild_at + fixture.rebuild.code.size() / 2, promotions_at + promotions.code.size() / 2}) {
            image[at] ^= 0x01;
            check(!smt::pop_jobs_node_routines_match(image, local), "a changed routine is refused"); ++refused;
            image[at] ^= 0x01;
        }
        smt::BuildAdapter broken = local;
        broken.pop_jobs_node_batch.call_length = 0;
        check(!smt::pop_jobs_node_routines_match(image, broken), "a build without a call length is refused"); ++refused;
        broken = local; broken.pop_jobs_node_batch.created_site = placed.source_site;
        check(!smt::pop_jobs_node_routines_match(image, broken), "one site given twice is refused"); ++refused;
        broken = local; broken.pop_jobs_node_batch.source_site = promotions_at - 1;
        check(!smt::pop_jobs_node_routines_match(image, broken), "a site before its routine is refused"); ++refused;
        broken = local; broken.pop_jobs_node_batch.created_site = promotions_at + promotions.code.size() - 4;
        check(!smt::pop_jobs_node_routines_match(image, broken), "a site that runs past its routine is refused"); ++refused;
        broken = local; broken.pop_jobs_node_batch.source_site = promotions_at + promotions.code.size() - 5;
        check(smt::pop_jobs_node_routines_match(image, broken), "a site that ends with its routine is accepted");
        check(smt::pop_jobs_node_routines_match(image, local), "the reviewed routines are accepted again");
        VirtualFree(image, 0, MEM_RELEASE);
    }

    // ---- The engine routines ----
    modifier_table[0x68 / 8] = reinterpret_cast<const void*>(&modifier_reset);
    relocated::Routine rebuild_space, promotions_space;
    {
        std::vector<std::uint64_t> imports;
        for (const auto& e : fixture.rebuild.externals) if (e.kind == 2) imports.push_back(e.target);
        check(imports.size() == 2, "the rebuild routine reads two imports");
        put(rebuild_space.data(imports[0]), reinterpret_cast<const void*>(&AcquireSRWLockExclusive));
        put(rebuild_space.data(imports[1]), reinterpret_cast<const void*>(&ReleaseSRWLockExclusive));
    }
    unsigned char* rebuild_entry = rebuild_space.load(fixture.rebuild.code.data(), fixture.rebuild.code.size(), fixture.rebuild.rva, fixture.rebuild.externals);
    engine_rebuild = reinterpret_cast<void (*)(void*)>(rebuild_entry);
    // The calls between the entry and the exit, in order: the two moves into an existing group, the creation, the two
    // moves into the created group, the two rebuilds, a release the test never reaches, and the exit call.
    std::vector<relocated::External> calls;
    for (const auto& e : promotions.externals)
        if (e.kind == 0 && promotions.rva + e.offset >= fixture.entry && promotions.rva + e.offset <= fixture.leave) calls.push_back(e);
    check(calls.size() == 9 && calls[0].target == calls[3].target && calls[1].target == calls[4].target &&
          calls[5].target == reviewed.rebuild.rva && calls[6].target == reviewed.rebuild.rva &&
          promotions.rva + calls[5].offset == reviewed.source_site && promotions.rva + calls[6].offset == reviewed.created_site &&
          promotions.rva + calls[8].offset == fixture.leave, "the calls between entry and exit are the ones the test provides");
    promotions_space.bind(calls[0].target, reinterpret_cast<const void*>(&first_move));
    promotions_space.bind(calls[1].target, reinterpret_cast<const void*>(&second_move));
    promotions_space.bind(calls[2].target, reinterpret_cast<const void*>(&create_group));
    promotions_space.bind(reviewed.rebuild.rva, rebuild_entry);
    promotions_space.bind(calls[8].target, reinterpret_cast<const void*>(&leave_promotions));
    unsigned char* promotions_entry = promotions_space.load(promotions.code.data(), promotions.code.size(), promotions.rva, promotions.externals);
    const unsigned char* entry = promotions_entry + (fixture.entry - promotions.rva);
    enter_code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    auto* stack = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x40000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(enter_code && stack, "entry code and stack");
    stack_top = stack + 0x30000;

    smt::PopJobsNodeLayout bound = reviewed;
    const auto base = reinterpret_cast<std::uintptr_t>(rebuild_entry);
    bound.source_site = reinterpret_cast<std::uintptr_t>(promotions_entry) + (reviewed.source_site - promotions.rva) - base;
    bound.created_site = reinterpret_cast<std::uintptr_t>(promotions_entry) + (reviewed.created_site - promotions.rva) - base;

    Group source, destination, missing;
    put(missing.block + object_validity, static_cast<const void*>(invalid_table));
    // One promotion: into an existing pop group, or into one the routine has to create. Returns the rebuilds it made.
    struct Outcome { int source_rebuilds, destination_rebuilds; bool source_dirty, destination_dirty; };
    const auto run = [&](bool existing, bool source_dirty, bool destination_dirty) {
        make_group(source, 11);
        make_group(destination, 22);
        source.node()[node_dirty] = source_dirty;
        destination.node()[node_dirty] = destination_dirty;
        first_moves.clear(); second_moves.clear(); creations = 0;
        created_group = destination.block;
        promote(entry, existing ? static_cast<void*>(destination.block) : static_cast<void*>(missing.block), source.block);
        check(first_moves.size() == 1 && second_moves.size() == 1 && first_moves[0].destination == destination.block &&
              first_moves[0].source == source.block && first_moves[0].amount == amount && second_moves[0].destination == destination.block &&
              second_moves[0].source == source.block && creations == (existing ? 0 : 1),
              "the engine's code moves the pops from the source into the destination, creating it only when it is missing");
        return Outcome{source.rebuilds, destination.rebuilds, source.node()[node_dirty] != 0, destination.node()[node_dirty] != 0};
    };

    // ---- Plain ----
    Outcome o = run(false, true, true);
    check(o.source_rebuilds == 1 && o.destination_rebuilds == 1 && !o.source_dirty && !o.destination_dirty,
          "plain: a move into a created pop group rebuilds the source's node and the new group's at once");
    o = run(true, true, true);
    check(o.source_rebuilds == 0 && o.destination_rebuilds == 0 && o.source_dirty && o.destination_dirty,
          "plain: a move into an existing pop group rebuilds nothing");
    o = run(false, false, false);
    check(o.source_rebuilds == 0 && o.destination_rebuilds == 0, "plain: clean nodes are not rebuilt");

    // ---- Hooked ----
    smt::configure_pop_jobs_node_batch(rebuild_entry, bound);
    check(MH_Initialize() == MH_OK && MH_CreateHook(rebuild_entry, reinterpret_cast<void*>(&smt::node_rebuild_entry),
                                                    reinterpret_cast<void**>(&smt::original_node_rebuild)) == MH_OK &&
          MH_EnableHook(rebuild_entry) == MH_OK, "production detour on the rebuild routine");
    check(smt::pop_jobs_node_skipped() == 0, "nothing skipped before the first hooked promotion");
    o = run(false, true, true);
    check(o.source_rebuilds == 0 && o.destination_rebuilds == 0 && o.source_dirty && o.destination_dirty,
          "hooked: a move into a created pop group rebuilds neither node and leaves both dirty");
    check(smt::pop_jobs_node_skipped() == 2, "hooked: both skipped rebuilds are counted");
    engine_rebuild(destination.node());
    check(destination.rebuilds == 1 && destination.node()[node_dirty] == 0 && source.rebuilds == 0 && source.node()[node_dirty] == 1,
          "hooked: the next reader of a skipped node rebuilds it, and only it");
    engine_rebuild(source.node());
    check(source.rebuilds == 1 && source.node()[node_dirty] == 0, "hooked: the source's reader rebuilds the source's node");
    o = run(true, true, true);
    check(o.source_rebuilds == 0 && o.destination_rebuilds == 0 && smt::pop_jobs_node_skipped() == 2,
          "hooked: a move into an existing pop group makes no rebuild call to skip");

    // The differential run: every promotion against the engine's rule and the hook's. The hook is switched once per
    // half: MinHook stops every thread of the process to switch a hook, which is slow.
    std::mt19937 random(20261126);
    const int rounds = 20000;
    std::uint64_t skipped = smt::pop_jobs_node_skipped(), engine_rebuilds = 0, later_rebuilds = 0;
    for (const bool hooked : {true, false}) {
        if (!hooked) check(MH_DisableHook(rebuild_entry) == MH_OK, "switch the hook off");
        for (int round = 0; round < rounds / 2; ++round) {
            const bool existing = random() % 3 == 0, source_dirty = random() % 2, destination_dirty = random() % 2;
            o = run(existing, source_dirty, destination_dirty);
            const bool forced = !existing && !hooked;
            if (!existing && hooked) skipped += 2;
            const bool ok = o.source_rebuilds == (forced && source_dirty) && o.destination_rebuilds == (forced && destination_dirty) &&
                            o.source_dirty == (source_dirty && !forced) && o.destination_dirty == (destination_dirty && !forced) &&
                            smt::pop_jobs_node_skipped() == skipped;
            if (!ok) { std::fprintf(stderr, "FAIL: differential round %d: existing %d, hooked %d\n", round, existing, hooked); return 1; }
            engine_rebuilds += static_cast<std::uint64_t>(o.source_rebuilds + o.destination_rebuilds);
            // The readers that come later: each rebuilds its node exactly when it is still dirty.
            engine_rebuild(source.node()); engine_rebuild(destination.node());
            if (source.rebuilds != (source_dirty ? 1 : 0) || destination.rebuilds != (destination_dirty ? 1 : 0) ||
                source.node()[node_dirty] || destination.node()[node_dirty]) {
                std::fprintf(stderr, "FAIL: differential round %d: a later reader does not rebuild a dirty node once\n", round);
                return 1;
            }
            later_rebuilds += static_cast<std::uint64_t>(source.rebuilds + destination.rebuilds) - static_cast<std::uint64_t>(o.source_rebuilds + o.destination_rebuilds);
        }
    }

    // ---- Restored ----
    check(MH_Uninitialize() == MH_OK, "unhooked");
    o = run(false, true, true);
    check(o.source_rebuilds == 1 && o.destination_rebuilds == 1, "restored: the two rebuilds are forced again");
    std::printf("pop_jobs_node_batch_test: the engine's promotion code and rebuild routine on %s; %d promotions, plain and hooked, "
                "follow the rule; %llu forced rebuilds plain, %llu rebuild calls skipped hooked, %llu rebuilds left to a later "
                "reader; existing pop groups, clean nodes, other callers and restore pass; %d fingerprint refusals\n",
                argv[1], rounds, static_cast<unsigned long long>(engine_rebuilds),
                static_cast<unsigned long long>(smt::pop_jobs_node_skipped()), static_cast<unsigned long long>(later_rebuilds), refused);
    return 0;
}
