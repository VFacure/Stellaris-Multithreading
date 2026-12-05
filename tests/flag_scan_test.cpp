// Feature flag_simd: the engine's has-flag evaluator, extracted from the installed executable, run plain and behind the
// production hook through MinHook. Every answer of the hooked evaluator equals the engine's, for every count and every
// position of the id, with the id array ending at a page the test cannot read. The triggers and containers are test
// objects laid out as the manifest says; tools/flag_scan.py checks that layout against the instructions.
// Usage: flag_scan_test.exe <build-id> <flag_scan.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "flag_scan.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTFLG01", 8) && std::fread(&routines, 4, 1, input) == 1 && routines == 1,
          "fixture header");
    std::vector<Extracted> found(routines);
    for (auto& routine : found) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&routine.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              std::fread(&count, 4, 1, input) == 1 && size && size < 0x10000 && count < 0x1000, "routine header");
        routine.code.resize(size);
        check(std::fread(routine.code.data(), 1, size, input) == size, "routine bytes");
        routine.externals.resize(count);
        for (auto& e : routine.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return found;
}

template <class Value> static void put(unsigned char* at, Value value) { std::memcpy(at, &value, sizeof value); }
template <class Value> static Value get(const unsigned char* at) { Value value; std::memcpy(&value, at, sizeof value); return value; }

static const smt::FlagScanLayout* layout = nullptr;
constexpr std::size_t container_size = 0x60;
constexpr std::size_t trigger_size = 0x300;

// ---- What the engine routines call ----
static int container_requests = 0, null_answers = 0;
// The trigger's virtual: the scope is the container itself. It answers null `null_answers` times first.
static unsigned char* get_flags(const void*, void* scope) {
    ++container_requests;
    if (null_answers > 0) { --null_answers; return nullptr; }
    return static_cast<unsigned char*>(scope);
}
static const void* trigger_table[64] = {};
static std::uint16_t dynamic_id = 0;
static int dynamic_resolutions = 0;
static void resolve_dynamic(std::uint16_t* id, void*, void*, void*, void*, bool) { *id = dynamic_id; ++dynamic_resolutions; }

// A block whose last byte is followed by a page that cannot be read.
struct Guarded {
    unsigned char* pages = nullptr;
    std::size_t committed = 0;
    explicit Guarded(std::size_t bytes) {
        SYSTEM_INFO info; GetSystemInfo(&info);
        committed = (bytes + info.dwPageSize - 1) / info.dwPageSize * info.dwPageSize + info.dwPageSize;
        pages = static_cast<unsigned char*>(VirtualAlloc(nullptr, committed + info.dwPageSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        DWORD old;
        check(pages && VirtualProtect(pages + committed, info.dwPageSize, PAGE_NOACCESS, &old), "guard page");
    }
    ~Guarded() { VirtualFree(pages, 0, MEM_RELEASE); }
    // Where an array of `bytes` bytes starts when it ends at the guard page.
    unsigned char* ending(std::size_t bytes) const { return pages + committed - bytes; }
};

struct Container {
    unsigned char block[container_size] = {};
    std::vector<std::uint16_t> ids;
    void bind() {
        std::memset(block, 0, sizeof block);
        const auto count = static_cast<std::int32_t>(ids.size());
        put(block + layout->flags_ids, ids.data());
        put(block + layout->flags_count, count);
    }
    std::int32_t count() const { return get<std::int32_t>(block + layout->flags_count); }
};

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::flag_simd), "named build offers flag_simd");
    const smt::FlagScanLayout& reviewed = build->flag_scan;
    layout = &reviewed;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const Extracted& has_flag_code = fixture[0];
    check(has_flag_code.rva == reviewed.has_flag.rva && smt::routine_matches(reviewed.has_flag, has_flag_code.code.data(), has_flag_code.code.size()),
          "the fixture routine is the build's");
    check(reviewed.trigger_get_flags / 8 < sizeof trigger_table / sizeof trigger_table[0] && reviewed.trigger_get_flags % 8 == 0 &&
          reviewed.trigger_dynamic + 8 <= trigger_size && reviewed.trigger_flag + 2 <= trigger_size, "the trigger fields fit the test trigger");

    // ---- Fingerprints through the production checks ----
    int refused = 0;
    {
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(image, "image");
        smt::BuildAdapter local = *build;
        std::memcpy(image + 0x100, has_flag_code.code.data(), has_flag_code.code.size());
        local.flag_scan.has_flag.rva = 0x100;
        check(smt::flag_simd_routine_matches(image, local), "the reviewed routine is accepted");
        image[0x100 + has_flag_code.code.size() / 2] ^= 0x01;
        check(!smt::flag_simd_routine_matches(image, local), "a changed evaluator is refused"); ++refused;
        image[0x100 + has_flag_code.code.size() / 2] ^= 0x01;
        smt::BuildAdapter empty = local;
        empty.flag_scan.has_flag.size = 0;
        check(!smt::flag_simd_routine_matches(image, empty), "a build without the routine is refused");
        ++refused;
        VirtualFree(image, 0, MEM_RELEASE);
    }

    // ---- The scan on its own: every count and position, the array ending at an unreadable page ----
    const Guarded guard(0x1000);
    std::mt19937 random(20261126);
    long scan_checks = 0;
    for (std::int32_t count = 0; count <= 70; ++count) {
        auto* ids = reinterpret_cast<std::uint16_t*>(guard.ending(static_cast<std::size_t>(count) * 2));
        for (std::int32_t i = 0; i < count; ++i) ids[i] = static_cast<std::uint16_t>(1000 + i);
        check(!smt::flag_ids_contain(ids, count, 7) && !smt::flag_ids_contain(ids, count, static_cast<std::uint16_t>(1000 + count)),
              "an id that is not in the array is not found");
        for (std::int32_t i = 0; i < count; ++i, ++scan_checks)
            check(smt::flag_ids_contain(ids, count, static_cast<std::uint16_t>(1000 + i)) &&
                  !smt::flag_ids_contain(ids, i, static_cast<std::uint16_t>(1000 + i)), "an id is found at its position, and not before it");
    }

    // ---- The engine routine ----
    relocated::Routine has_flag_space;
    check(has_flag_code.externals.size() == 1 && has_flag_code.externals[0].kind == 0, "the evaluator calls one engine routine");
    has_flag_space.bind(has_flag_code.externals[0].target, reinterpret_cast<const void*>(&resolve_dynamic));
    unsigned char* has_flag_entry = has_flag_space.load(has_flag_code.code.data(), has_flag_code.code.size(), has_flag_code.rva, has_flag_code.externals);
    // Called through volatile pointers so that each call goes to the routine's entry, where the hook sits.
    const smt::HasFlag volatile evaluate = reinterpret_cast<smt::HasFlag>(has_flag_entry);
    trigger_table[reviewed.trigger_get_flags / 8] = reinterpret_cast<const void*>(&get_flags);
    unsigned char trigger[trigger_size] = {};
    put(trigger, static_cast<const void*>(trigger_table));
    const auto ask = [&](Container& container, std::uint16_t id, bool is_dynamic) {
        put(trigger + reviewed.trigger_flag, is_dynamic ? static_cast<std::uint16_t>(id ^ 0x5555) : id);
        put(trigger + reviewed.trigger_dynamic, static_cast<std::uint64_t>(is_dynamic ? 3 : 0));
        dynamic_id = id;
        return evaluate(trigger, container.block);
    };

    // Plain: the engine's own answers on a small container.
    Container small;
    small.ids = {5, 9, 2};
    small.bind();
    check(ask(small, 9, false) && !ask(small, 4, false) && ask(small, 2, true) && !ask(small, 7, true) && dynamic_resolutions == 2,
          "plain: the engine finds a static and a dynamic flag, and misses an absent one");

    smt::configure_flag_scan(reviewed);
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(has_flag_entry, reinterpret_cast<void*>(&smt::has_flag_entry), reinterpret_cast<void**>(&smt::original_has_flag)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "the production detour on the evaluator");
    smt::FlagScanCounts start = smt::flag_scan_counts();
    check(start.answered == 0 && start.dynamic == 0, "nothing counted before the first hooked call");

    // ---- Hooked evaluator against the engine's ----
    std::uint64_t answered = 0, passed = 0;
    long evaluations = 0, found = 0;
    for (int round = 0; round < 1500; ++round) {
        const std::int32_t count = round < 140 ? round / 2 : static_cast<std::int32_t>(random() % 700);
        Container container;
        // The id array ends at the unreadable page: a scan that reads past the count faults.
        auto* ids = reinterpret_cast<std::uint16_t*>(guard.ending(static_cast<std::size_t>(count) * 2));
        for (std::int32_t i = 0; i < count; ++i) ids[i] = static_cast<std::uint16_t>(random() % 900);
        container.bind();
        put(container.block + reviewed.flags_ids, ids);
        put(container.block + reviewed.flags_count, count);
        const int questions = count < 70 ? count + 6 : 40;
        for (int q = 0; q < questions; ++q) {
            const std::uint16_t id = q < count && count < 70 ? ids[q] : static_cast<std::uint16_t>(random() % 1000);
            const bool is_dynamic = random() % 9 == 0;
            put(trigger + reviewed.trigger_flag, is_dynamic ? static_cast<std::uint16_t>(id ^ 0x5555) : id);
            put(trigger + reviewed.trigger_dynamic, static_cast<std::uint64_t>(is_dynamic ? 1 + random() % 5 : 0));
            dynamic_id = id;
            dynamic_resolutions = 0; container_requests = 0;
            const bool engine = smt::original_has_flag(trigger, container.block);
            check(dynamic_resolutions == (is_dynamic ? 1 : 0) && container_requests == 1, "the engine resolves a dynamic flag once and asks for the container once");
            dynamic_resolutions = 0; container_requests = 0;
            const bool hooked = evaluate(trigger, container.block);
            if (hooked != engine || dynamic_resolutions != (is_dynamic ? 1 : 0) || container_requests != 1) {
                std::fprintf(stderr, "FAIL: evaluation differs from the engine's: count %d, id %u, %s flag\n", count, id, is_dynamic ? "dynamic" : "static");
                return 1;
            }
            is_dynamic ? ++passed : ++answered;
            ++evaluations; found += engine;
        }
    }
    check(found > evaluations / 10 && found < evaluations * 9 / 10, "the evaluations cover found and missing flags");
    // A trigger whose virtual gives no container is left to the engine, which asks again.
    null_answers = 1; container_requests = 0;
    check(ask(small, 9, false) && container_requests == 2, "hooked: without a container the engine's routine answers");
    ++passed;
    smt::FlagScanCounts counts = smt::flag_scan_counts();
    check(counts.answered == answered && counts.dynamic == passed && answered > 8192, "the evaluator's counters equal the test's, across several batches");

    // ---- Four threads at once on shared containers ----
    {
        Container shared;
        for (int i = 0; i < 300; ++i) shared.ids.push_back(static_cast<std::uint16_t>(i * 3));
        shared.bind();
        unsigned char triggers[4][trigger_size] = {};
        bool agree[4] = {true, true, true, true};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            put(triggers[t], static_cast<const void*>(trigger_table));
            threads.emplace_back([&, t] {
                for (int i = 0; i < 20000; ++i) {
                    const auto id = static_cast<std::uint16_t>((i * 7 + t) % 1000);
                    put(triggers[t] + reviewed.trigger_flag, id);
                    const bool expected = id % 3 == 0 && id < 900;
                    agree[t] &= evaluate(triggers[t], shared.block) == expected;
                }
            });
        }
        for (auto& thread : threads) thread.join();
        check(agree[0] && agree[1] && agree[2] && agree[3] && shared.count() == 300, "four threads get the engine's answers at once");
    }

    // ---- Restored ----
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    const smt::FlagScanCounts end = smt::flag_scan_counts();
    check(ask(small, 9, false) && !ask(small, 4, false), "restored: the engine answers again");
    const smt::FlagScanCounts after = smt::flag_scan_counts();
    check(after.answered == end.answered && after.dynamic == end.dynamic, "restored: nothing reaches the hook");
    std::printf("flag_scan_test: the engine's has-flag evaluator on %s; %ld evaluations equal the engine's (%ld found), "
                "the id array ending at an unreadable page; %ld scan positions; no container, four threads and restore pass; "
                "%d fingerprint refusals\n", argv[1], evaluations, found, scan_checks, refused);
    return 0;
}
