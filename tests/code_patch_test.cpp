// Code patches (features fleet_parallel_grain 4096 and combat_no_copy 8192): the engine routines that hold each patch,
// extracted from the installed executable, checked and patched by the production code (src/code_patch.cpp), and run
// before and after the patch. Usage: code_patch_test.exe <build-id> <code_patches.bin>
//
// - fleet_parallel_grain: the engine's own chunk computation of UpdateShipParallel runs over a grid of item and
//   thread counts. Unpatched it must give max(1, items / tasks / 3), patched exactly 1, with the task count unchanged.
// - combat_no_copy: the whole ship range body runs on fake ships, fleets and a fake combat table. Every ship's
//   CShip::MicroUpdateParallel must see the same seven arrays and flags with and without the patch; patched, the
//   argument is the table's own object and nothing is copied or freed.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "code_patch.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Fixture {
    std::uint32_t feature = 0, size = 0, site = 0, length = 0;
    std::uint8_t original[16]{}, patched[16]{};
    std::vector<unsigned char> code;
    std::vector<relocated::External> externals;
};

static std::vector<Fixture> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private code patch fixture");
    char magic[8]; std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && std::memcmp(magic, "SMTPAT01", 8) == 0 && std::fread(&count, 4, 1, input) == 1,
          "code patch fixture header");
    std::vector<Fixture> out(count);
    for (auto& f : out) {
        std::uint32_t head[4], externals = 0;
        check(std::fread(head, 4, 4, input) == 4, "patch record header");
        f.feature = head[0]; f.size = head[1]; f.site = head[2]; f.length = head[3];
        check(f.length > 0 && f.length <= 16 && f.site + f.length <= f.size, "patch site inside its routine");
        check(std::fread(f.original, 1, 16, input) == 16 && std::fread(f.patched, 1, 16, input) == 16 &&
              std::fread(&externals, 4, 1, input) == 1, "patch images");
        f.code.resize(f.size);
        check(std::fread(f.code.data(), 1, f.size, input) == f.size, "patch routine bytes");
        for (std::uint32_t i = 0; i < externals; ++i) {
            relocated::External e{};
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= f.size,
                  "external record");
            f.externals.push_back(e);
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return out;
}

// ---- fleet_parallel_grain -------------------------------------------------------------------------------------------

// The chunk computation inside UpdateShipParallel, by routine hash: [begin, end) routine offsets. It reads the worker
// pool pointer in rax (+0x6c8: worker threads), the item count in esi, and writes tasks to [rbp+3Ch], chunk to [rbp+40h].
struct GrainProbe { const char* sha256; std::uint32_t begin, end; };
constexpr GrainProbe grain_probes[] = {{"8032a169ff13427fdc42f7bb421e2e7374c8240fcbfbf88dd36affa65681930e", 0x1fa, 0x232},   // 4.6.0
                                         {"e71aa74bc697711785047966b26cce320e90b163d7b39912178f0a44aca2ed44", 0x1fa, 0x232},   // 4.6.1: the same code, moved
                                         {"30d2c5a6663e2529abca5131699557aeba250665437dfd950d43f3c47fb941e8", 0x1fa, 0x232}};  // 4.6.2: the same code, moved

struct GrainFrame { std::uint8_t pad[0x3c]; std::int32_t tasks; std::int32_t chunk; std::uint8_t tail[0x40]; };
using GrainRun = std::int32_t (*)(GrainFrame* frame, const void* pool, std::int32_t items);

// push rbp; push rsi; mov rbp, rcx; mov rax, rdx; mov esi, r8d; <engine bytes>; mov eax, [rbp+40h]; pop rsi; pop rbp; ret
static GrainRun grain_runner(unsigned char* memory, const unsigned char* routine, const GrainProbe& probe) {
    static const unsigned char head[] = {0x55, 0x56, 0x48, 0x89, 0xcd, 0x48, 0x89, 0xd0, 0x44, 0x89, 0xc6};
    static const unsigned char tail[] = {0x8b, 0x45, 0x40, 0x5e, 0x5d, 0xc3};
    unsigned char* p = memory;
    std::memcpy(p, head, sizeof head); p += sizeof head;
    std::memcpy(p, routine + probe.begin, probe.end - probe.begin); p += probe.end - probe.begin;
    std::memcpy(p, tail, sizeof tail);
    FlushInstructionCache(GetCurrentProcess(), memory, 256);
    return reinterpret_cast<GrainRun>(memory);
}

static int grain_check(const unsigned char* routine, const GrainProbe& probe, unsigned char* scratch, bool patched) {
    GrainRun run = grain_runner(scratch, routine, probe);
    int cases = 0;
    alignas(16) std::uint8_t pool[0x700]{};
    for (std::int32_t threads : {-1, 0, 1, 3, 7, 15, 31, 63}) {
        for (std::int32_t items : {0, 1, 2, 5, 17, 100, 101, 1000, 5000, 100000}) {
            const void* argument = nullptr;
            if (threads >= 0) { std::memcpy(pool + 0x6c8, &threads, 4); argument = pool; }
            GrainFrame frame{};
            const std::int32_t chunk = run(&frame, argument, items);
            const std::int32_t tasks = threads >= 0 ? threads + 1 : 1;
            const std::int32_t engine = items / tasks / 3 > 1 ? items / tasks / 3 : 1;
            check(frame.tasks == tasks && chunk == frame.chunk, "the engine's task count is unchanged");
            check(chunk == (patched ? 1 : engine), patched ? "patched: one item per claim" : "unpatched: the engine's chunk");
            ++cases;
        }
    }
    return cases;
}

// ---- combat_no_copy -------------------------------------------------------------------------------------------------

const std::uint64_t rva_tls_root = P(0x1cfb4b0), rva_log_slot = P(0x1cfa690), rva_fleet_db = P(0x333e920),
                        rva_default_fleet = P(0x333eea0), rva_micro_update = P(0xdb38f0), rva_free = P(0x21da1ac);
const std::uint64_t rva_insert[] = {P(0x16aef0), P(0x343950), P(0x343ae0)};

struct PdxArray { void* vtable; void* data; std::int32_t capacity; std::int32_t count; };
static_assert(sizeof(PdxArray) == 0x18);
struct Participants { PdxArray arrays[7]; std::uint16_t flags; };
struct alignas(8) TableEntry { std::uint32_t pad0; std::uint8_t distance; std::uint8_t pad1[3]; std::uint32_t key;
                               std::uint32_t pad2; Participants participants; };
static_assert(sizeof(TableEntry) == 0xc0 && offsetof(TableEntry, participants) == 0x10 && offsetof(TableEntry, key) == 8);
struct Table { void* vtable; TableEntry* entries; std::uint32_t pad; std::uint32_t mask; std::uint8_t max_probe; };
static_assert(offsetof(Table, entries) == 8 && offsetof(Table, mask) == 0x14 && offsetof(Table, max_probe) == 0x18);

struct Seen { const void* ship; std::uint32_t random; const Participants* argument; std::array<std::pair<void*, std::int32_t>, 7> arrays;
              std::uint16_t flags; };
static std::vector<Seen> seen;
static int inserts = 0, frees = 0;
static unsigned char log_slot[0x40], tls_root[0x40];

static void* stub_tls_root() { return tls_root; }
static void* stub_log_slot(void*) { return log_slot; }
static void stub_insert(PdxArray* array, std::int32_t index, void* source, std::int32_t count) {
    check(index == 0, "copy inserts at the front");
    array->data = source; array->count = count; array->capacity = count;  // a shallow copy is enough to compare contents
    ++inserts;
}
static void stub_free(void*) { ++frees; }
static void stub_micro_update(const void* ship, std::uint32_t random, const Participants* argument) {
    Seen s{ship, random, argument, {}, argument->flags};
    for (int i = 0; i < 7; ++i) s.arrays[i] = {argument->arrays[i].data, argument->arrays[i].count};
    seen.push_back(s);
}

static std::uint32_t fnv(std::uint32_t id) {
    std::uint32_t h = 0x811c9dc5u;
    for (int i = 0; i < 4; ++i) { h ^= (id >> (8 * i)) & 0xff; h *= 0x1000193u; }
    return h;
}

struct World {
    static constexpr int ships = 12, fleets = 4, mask = 63, probe = 3;
    struct Ship { std::uint8_t pad[0xa58]; std::uint32_t fleet; std::uint8_t tail[0x10]; };
    std::vector<Ship> ship = std::vector<Ship>(ships);
    std::vector<Ship*> ship_list;
    std::vector<std::uint32_t> randoms;
    struct Fleet { std::uint8_t pad[0x30]; std::uint32_t id; std::uint8_t tail[0xc]; };
    std::array<Fleet, fleets> fleet{};
    struct Slot { std::uint64_t pad; Fleet* object; };
    std::array<Slot, 16> db_slots{};
    struct Db { std::uint8_t pad[0x18]; Slot* slots; std::uint32_t capacity; } db{};
    std::vector<TableEntry> entries = std::vector<TableEntry>(mask + 1 + probe + 2);
    Table table{};
    std::vector<std::vector<std::uint64_t>> payload;
    struct Holder { std::uint64_t pad; void* data; } ships_holder{}, randoms_holder{};
    struct Callable { Holder* ships; Holder* randoms; Table* table; } callable{};
    World() {
        std::memset(entries.data(), 0, entries.size() * sizeof(TableEntry));
        entries[mask + 1 + probe].distance = 0xff;  // the end marker the lookup lands on when nothing matches
        for (int f = 0; f < fleets; ++f) {
            fleet[f].id = 0x01000000u * (f + 1) + 3 + f;  // index in the low 24 bits, a generation above
            db_slots[3 + f].object = &fleet[f];
        }
        db.slots = db_slots.data(); db.capacity = 16;
        // Fleets 0 and 2 are in combat (have an entry); 1 and 3 are not.
        for (int f : {0, 2}) {
            std::uint32_t home = fnv(fleet[f].id) & mask;
            std::uint8_t distance = 1;
            while (entries[home].distance) { ++home; ++distance; }
            check(distance <= probe, "test table probe length");
            auto& e = entries[home];
            e.distance = distance; e.key = fleet[f].id;
            for (int a = 0; a < 7; ++a) {
                payload.emplace_back(5 + a + f, 0x1000ull * (f + 1) + a);
                e.participants.arrays[a] = {reinterpret_cast<void*>(0x1111), payload.back().data(), 0,
                                            static_cast<std::int32_t>(payload.back().size())};
            }
            e.participants.flags = static_cast<std::uint16_t>(0xab00 | f);
        }
        table.entries = entries.data(); table.mask = mask; table.max_probe = probe;
        for (int s = 0; s < ships; ++s) {
            ship[s].fleet = s % 5 == 4 ? 0x00ffffffu : fleet[s % fleets].id;  // every fifth ship names no live fleet
            ship_list.push_back(&ship[s]);
            randoms.push_back(0x9000u + s);
        }
        ships_holder.data = ship_list.data(); randoms_holder.data = randoms.data();
        callable = {&ships_holder, &randoms_holder, &table};
    }
};

using RangeBody = void (*)(void* callable, const std::int32_t* range);

static std::vector<Seen> run_range(relocated::Routine& routine, const Fixture& f, const unsigned char* code, std::uint64_t rva,
                                   bool keep_site, World& world, Seen* default_fleet_seen) {
    routine.bind(rva_tls_root, reinterpret_cast<const void*>(&stub_tls_root));
    routine.bind(rva_log_slot, reinterpret_cast<const void*>(&stub_log_slot));
    for (auto insert : rva_insert) routine.bind(insert, reinterpret_cast<const void*>(&stub_insert));
    routine.bind(rva_free, reinterpret_cast<const void*>(&stub_free));
    routine.bind(rva_micro_update, reinterpret_cast<const void*>(&stub_micro_update));
    std::vector<std::pair<std::size_t, std::size_t>> keep;
    if (keep_site) keep.push_back({f.site, f.site + f.length});
    auto* entry = reinterpret_cast<RangeBody>(routine.load(code, f.size, rva, f.externals, keep));
    void* db = &world.db;
    std::memcpy(routine.data(rva_fleet_db), &db, 8);
    static World::Fleet lost{};
    lost.id = 0x00ffffffu;
    void* lost_pointer = &lost;
    std::memcpy(routine.data(rva_default_fleet), &lost_pointer, 8);
    seen.clear(); inserts = 0; frees = 0;
    const std::int32_t range[2] = {0, World::ships};
    entry(&world.callable, range);
    (void)default_fleet_seen;
    return seen;
}

static bool same_view(const std::vector<Seen>& a, const std::vector<Seen>& b, bool report = false) {
    if (a.size() != b.size()) {
        if (report) std::fprintf(stderr, "ships seen: %zu against %zu\n", a.size(), b.size());
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].ship != b[i].ship || a[i].random != b[i].random || a[i].arrays != b[i].arrays || a[i].flags != b[i].flags) {
            if (report)
                std::fprintf(stderr, "ship %zu differs: random %#x/%#x, flags %#x/%#x, first array %d/%d\n", i, a[i].random,
                             b[i].random, a[i].flags, b[i].flags, a[i].arrays[0].second, b[i].arrays[0].second);
            return false;
        }
    return true;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build, "named build is reviewed");
    constexpr std::uint32_t patch_features = smt::fleet_parallel_grain | smt::combat_no_copy;
    // Only this test's features: the AI patches (ai_code_patches_test) share the table.
    std::vector<smt::CodePatch> own_patches;
    for (std::size_t i = 0; i < build->code_patch_count; ++i)
        if (build->code_patches[i].feature & patch_features) own_patches.push_back(build->code_patches[i]);
    smt::BuildAdapter own_build = *build;
    own_build.code_patches = own_patches.data();
    own_build.code_patch_count = own_patches.size();
    build = &own_build;
    check((build->features & patch_features) == patch_features && build->code_patch_count == 2, "named build offers both patches");
    auto fixtures = read_fixture(argv[2]);
    check(fixtures.size() == build->code_patch_count, "one fixture record per reviewed patch");

    // One executable slot per routine at its offset from a fake image base, so the production code sees them as the
    // build's routines: base + rva.
    constexpr std::size_t slot = 0x1000 * 4;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, slot * fixtures.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "allocate routine slots");
    std::vector<smt::CodePatch> moved(build->code_patches, build->code_patches + build->code_patch_count);
    for (std::size_t i = 0; i < fixtures.size(); ++i) {
        const auto& f = fixtures[i];
        const auto& p = build->code_patches[i];
        check(f.feature == p.feature && f.size == p.routine.size && f.site == p.site - p.routine.rva && f.length == p.length &&
              !std::memcmp(f.original, p.original, f.length) && !std::memcmp(f.patched, p.patched, f.length),
              "fixture record matches the reviewed patch");
        check(f.size <= slot, "routine fits its slot");
        std::memcpy(image + i * slot, f.code.data(), f.size);
        char hash[65];
        check(smt::sha256_memory(image + i * slot, f.size, hash) && !std::strcmp(hash, p.routine.sha256), "routine fingerprint");
        moved[i].routine.rva = i * slot;
        moved[i].site = i * slot + f.site;
    }
    smt::BuildAdapter local = *build;
    local.code_patches = moved.data();
    check(!smt::code_patches_match(image, local, patch_features), "routines in non-executable memory are refused");
    DWORD old;
    check(VirtualProtect(image, slot * fixtures.size(), PAGE_EXECUTE_READ, &old), "slots executable");
    check(smt::code_patches_match(image, local, patch_features), "every routine matches its reviewed bytes");
    int mutations = 0;

    // Mutation: one changed byte anywhere in a routine refuses that feature.
    for (std::size_t i = 0; i < fixtures.size(); ++i) {
        DWORD ignored;
        VirtualProtect(image, slot * fixtures.size(), PAGE_EXECUTE_READWRITE, &ignored);
        image[i * slot + fixtures[i].size / 3] ^= 0x10;
        check(!smt::code_patches_match(image, local, moved[i].feature), "a modified routine is refused");
        image[i * slot + fixtures[i].size / 3] ^= 0x10;
        VirtualProtect(image, slot * fixtures.size(), PAGE_EXECUTE_READ, &ignored);
        ++mutations;
    }
    // Mutation: a requested patch feature with no patch on the build is refused, not silently ignored.
    {
        smt::BuildAdapter none = local;
        none.code_patch_count = 1;  // drop combat_no_copy's entry
        check(!smt::code_patches_match(image, none, smt::combat_no_copy), "a patch feature without a patch is refused");
        ++mutations;
    }
    // Write, read back, restore, read back, through the production writer.
    check(smt::apply_code_patches(image, local, patch_features), "patches written");
    for (std::size_t i = 0; i < fixtures.size(); ++i)
        check(!std::memcmp(image + moved[i].site, moved[i].patched, moved[i].length), "site holds the patched bytes");
    check(!smt::code_patches_match(image, local, patch_features), "a patched routine no longer reads as the reviewed one");
    check(smt::apply_code_patches(image, local, patch_features), "writing again over the after-image is a no-op");
    check(smt::apply_code_patches(image, local, patch_features, true), "patches restored");
    check(smt::code_patches_match(image, local, patch_features), "restored routines match their reviewed bytes again");
    // Mutation: a site holding neither image is refused and nothing is written anywhere.
    {
        smt::CodePatch wrong = moved[0];
        wrong.original[0] ^= 0xff; wrong.patched[0] ^= 0xff;
        std::vector<smt::CodePatch> table = {wrong, moved[1]};
        smt::BuildAdapter bad = local;
        bad.code_patches = table.data();
        check(!smt::apply_code_patches(image, bad, patch_features), "an unexpected site is refused");
        check(smt::code_patches_match(image, local, patch_features), "a refused write leaves every routine as it was");
        ++mutations;
    }
    // Threads: a thread stopped strictly inside a patched range blocks the write; one at its first byte does not.
    {
        auto park = [](std::uintptr_t rip) {
            HANDLE thread = CreateThread(nullptr, 0, [](void*) -> DWORD { return 0; }, nullptr, CREATE_SUSPENDED, nullptr);
            check(thread != nullptr, "create parked thread");
            CONTEXT context{};
            context.ContextFlags = CONTEXT_FULL;
            check(GetThreadContext(thread, &context), "read parked thread");
            context.Rip = rip;
            check(SetThreadContext(thread, &context), "park thread");
            return thread;
        };
        const auto site = reinterpret_cast<std::uintptr_t>(image + moved[1].site);
        const std::uint32_t before = smt::code_patch_thread_conflicts();
        HANDLE inside = park(site + 3);
        check(!smt::apply_code_patches(image, local, smt::combat_no_copy), "a thread inside the bytes blocks the patch");
        check(smt::code_patch_thread_conflicts() > before, "the conflict is counted");
        check(smt::code_patches_match(image, local, patch_features), "nothing was written while the thread was inside");
        TerminateThread(inside, 0); WaitForSingleObject(inside, INFINITE); CloseHandle(inside);
        ++mutations;
        HANDLE at_start = park(site);
        check(smt::apply_code_patches(image, local, smt::combat_no_copy), "a thread at the first byte does not block the patch");
        check(smt::apply_code_patches(image, local, smt::combat_no_copy, true), "restored with the thread still parked");
        TerminateThread(at_start, 0); WaitForSingleObject(at_start, INFINITE); CloseHandle(at_start);
    }

    // fleet_parallel_grain: the engine's chunk computation before and after.
    auto* scratch = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(scratch, "runner memory");
    std::size_t grain = fixtures.size(), combat = fixtures.size();
    for (std::size_t i = 0; i < fixtures.size(); ++i) {
        if (fixtures[i].feature == smt::fleet_parallel_grain) grain = i;
        if (fixtures[i].feature == smt::combat_no_copy) combat = i;
    }
    check(grain < fixtures.size() && combat < fixtures.size(), "both patches present");
    const GrainProbe* probe = nullptr;
    for (const auto& p : grain_probes) if (!std::strcmp(p.sha256, build->code_patches[grain].routine.sha256)) probe = &p;
    check(probe && fixtures[grain].site >= probe->begin && fixtures[grain].site + fixtures[grain].length <= probe->end,
          "a reviewed chunk probe covers the grain patch");
    int grain_cases = grain_check(image + grain * slot, *probe, scratch, false);
    check(smt::apply_code_patches(image, local, smt::fleet_parallel_grain), "grain patch written");
    grain_cases += grain_check(image + grain * slot, *probe, scratch, true);
    check(smt::apply_code_patches(image, local, smt::fleet_parallel_grain, true), "grain patch restored");

    // combat_no_copy: the ship range body before and after.
    const auto& cf = fixtures[combat];
    const std::uint64_t combat_rva = build->code_patches[combat].routine.rva;
    std::vector<Seen> engine, shared;
    int engine_inserts = 0, engine_frees = 0;
    World world;  // one world for every run, so the views can be compared address for address
    {
        relocated::Routine routine;
        engine = run_range(routine, cf, image + combat * slot, combat_rva, false, world, nullptr);
        engine_inserts = inserts; engine_frees = frees;
        check(engine.size() == World::ships, "every ship of the range is updated once");
        int in_combat = 0;
        for (const auto& s : engine) {
            const auto& ship = *static_cast<const World::Ship*>(s.ship);
            const bool fighting = ship.fleet == world.fleet[0].id || ship.fleet == world.fleet[2].id;
            in_combat += fighting;
            check(fighting ? s.arrays[0].second > 0 : s.arrays[0].second == 0, "ships in combat see their fleet's participants");
            check(reinterpret_cast<const unsigned char*>(s.argument) < reinterpret_cast<const unsigned char*>(world.entries.data()) ||
                  reinterpret_cast<const unsigned char*>(s.argument) >= reinterpret_cast<const unsigned char*>(world.entries.data() + world.entries.size()),
                  "unpatched: the argument is a copy");
        }
        check(in_combat > 0 && in_combat < World::ships, "the world has ships in and out of combat");
        if (engine_inserts != 7 * in_combat) std::fprintf(stderr, "inserts %d, ships in combat %d\n", engine_inserts, in_combat);
        check(engine_inserts == 7 * in_combat, "unpatched: seven arrays copied per ship in combat");
    }
    check(smt::apply_code_patches(image, local, smt::combat_no_copy), "combat patch written");
    {
        relocated::Routine routine;
        shared = run_range(routine, cf, image + combat * slot, combat_rva, true, world, nullptr);
        check(same_view(engine, shared, true), "patched: every ship sees exactly what it saw unpatched");
        check(inserts == 0, "patched: nothing is copied");
        check(frees < engine_frees, "patched: fewer frees (the copies are gone)");
        for (const auto& s : shared) {
            const auto& ship = *static_cast<const World::Ship*>(s.ship);
            if (s.arrays[0].second == 0) continue;
            bool own = false;
            for (const auto& e : world.entries) own |= (s.argument == &e.participants && e.key == ship.fleet);
            check(own, "patched: the argument is the table entry's own object");
        }
    }
    // Mutation: a patch that hands over the wrong object (+18h instead of +10h) is caught by the comparison.
    {
        unsigned char wrong[0x1000];
        std::memcpy(wrong, image + combat * slot, cf.size);
        wrong[cf.site + 3] = 0x18;
        relocated::Routine routine;
        auto off = run_range(routine, cf, wrong, combat_rva, true, world, nullptr);
        check(!same_view(engine, off), "a wrong participants pointer is detected");
        ++mutations;
    }
    check(smt::apply_code_patches(image, local, smt::combat_no_copy, true), "combat patch restored");
    check(smt::code_patches_match(image, local, patch_features), "both routines end as reviewed");
    std::printf("PASS: %zu code patches on %s: fingerprints, write/restore, thread safety, %d chunk cases on the engine's own "
                "code, %zu ships through the engine's ship range body (copy %d arrays unpatched, 0 patched), %d mutations caught.\n",
                fixtures.size(), build->id, grain_cases, engine.size(), engine_inserts, mutations);
}
