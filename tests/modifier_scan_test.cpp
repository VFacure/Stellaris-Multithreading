// Feature modifier_scan: the engine's two modifier value lookups, extracted from the executable, run plain and then
// behind the production hooks through MinHook. Every answer and every call to the map routine of the hooked lookups
// equals the engine's: containers of 0 to 2,000 ids, duplicate ids, absent ids, ids found only through the map, capped
// and uncapped types with negative and oversized values, and containers changed between calls. Each id array ends at a
// page the test cannot read, so a read at or past the count fails the test. The containers and the type table are
// test objects laid out as the manifest says; tools/modifier_scan.py checks that layout against the instructions.
// Usage: modifier_scan_test.exe <build-id> <modifier_scan.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "modifier_scan.hpp"
#include "relocated_routine.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTMOD01", 8) && std::fread(&routines, 4, 1, input) == 1 && routines == 2,
          "fixture header");
    std::vector<Extracted> found(routines);
    for (auto& routine : found) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&routine.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              std::fread(&count, 4, 1, input) == 1 && size && size < 0x10000 && count < 0x100, "routine header");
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

static const smt::ModifierScanLayout* layout = nullptr;
constexpr std::int32_t type_count = 300;
static std::vector<unsigned char> type_table;

// The engine's map routine, as the paired lookup calls it: (owner, id) -> another id. Counted per call.
static void* expected_owner = nullptr;
static int map_calls = 0;
static std::int32_t map_id(void* owner, std::int32_t id) {
    check(owner == expected_owner, "the map routine gets the lookup's owner");
    ++map_calls;
    return (id * 7 + 3) % type_count;
}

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
    unsigned char* ending(std::size_t bytes) const { return pages + committed - bytes; }
};

constexpr std::int32_t max_ids = 2000;
struct Container {
    unsigned char block[0x60] = {};
    Guarded id_space{max_ids * 4 + 64};
    std::vector<std::int64_t> values;  // 16-byte entries: value, then a word the routines never read
    std::int32_t* ids = nullptr;
    void set(const std::vector<std::int32_t>& list, const std::vector<std::int64_t>& entry_values) {
        ids = reinterpret_cast<std::int32_t*>(id_space.ending(list.size() * 4));
        if (!list.empty()) std::memcpy(ids, list.data(), list.size() * 4);
        values.assign(list.size() * 2 + 2, 0x5a5a5a5a5a5a5a5all);
        for (std::size_t i = 0; i < entry_values.size(); ++i) values[i * 2] = entry_values[i];
        put(block + layout->container_ids, ids);
        put(block + layout->container_count, static_cast<std::int32_t>(list.size()));
        put(block + layout->container_values, values.data());
    }
};

using General = std::int64_t* (*)(const void*, std::int64_t*, std::int32_t);
using Paired = std::int64_t* (*)(void*, std::int64_t*, const void*, std::int32_t);

int main(int argc, char** argv) {
    check(argc == 3, "usage: modifier_scan_test.exe <build-id> <modifier_scan.bin>");
    // The fixture carries this build's own targets: no porting from 4.6.0 names.
    _putenv("SMT_TEST_BUILD=");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && build->modifier_scan.general.size, "the build offers modifier_scan");
    layout = &build->modifier_scan;
    check(layout->value_stride == 16 && layout->container_count == layout->container_ids + 0xc, "reviewed layout");
    const auto routines = read_fixture(argv[2]);
    check(routines[0].rva == layout->general.rva && routines[1].rva == layout->paired.rva, "fixture routines are the manifest's");

    // The type table global and the map routine, as the engine's bytes reach them.
    type_table.assign(static_cast<std::size_t>(type_count) * layout->type_stride, 0);
    relocated::Routine general_space, paired_space;
    for (auto* space : {&general_space, &paired_space}) put(space->data(layout->type_table_rva), type_table.data());
    paired_space.bind(layout->map_rva, reinterpret_cast<const void*>(&map_id));
    auto* general = reinterpret_cast<General>(general_space.load(routines[0].code.data(), routines[0].code.size(), routines[0].rva, routines[0].externals));
    auto* paired = reinterpret_cast<Paired>(paired_space.load(routines[1].code.data(), routines[1].code.size(), routines[1].rva, routines[1].externals));

    // The hooks read the type table global and the map routine through `image + rva`: an image base that puts the
    // table's stand-in and the map stub where the manifest says.
    smt::ModifierScanLayout hooked = *layout;
    const auto* slot = general_space.data(layout->type_table_rva);
    const auto* image = slot - layout->type_table_rva;
    hooked.map_rva = reinterpret_cast<std::uintptr_t>(&map_id) - reinterpret_cast<std::uintptr_t>(image);
    // The paired routine's own stand-in for the global must agree with the general one's.
    check(*reinterpret_cast<unsigned char* const*>(paired_space.data(layout->type_table_rva)) == type_table.data(), "one table");
    smt::configure_modifier_scan(image, hooked);

    std::mt19937_64 random(0x4d4f4453ull);
    auto pick = [&](std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(random); };
    for (std::int32_t t = 0; t < type_count; ++t)
        put(type_table.data() + static_cast<std::size_t>(t) * layout->type_stride + layout->type_flags,
            static_cast<std::uint32_t>(pick(0, 0xffff)));

    Container container;
    unsigned char owner_object[16];
    expected_owner = owner_object;
    long long compared = 0, found_first = 0, found_mapped = 0, capped = 0;

    auto random_container = [&](std::int32_t size, std::int32_t id_range) {
        std::vector<std::int32_t> list(size);
        std::vector<std::int64_t> entry_values(size);
        for (auto& id : list) id = static_cast<std::int32_t>(pick(0, id_range - 1));
        for (auto& v : entry_values) {
            switch (pick(0, 4)) {
                case 0: v = -pick(1, 1'000'000); break;
                case 1: v = pick(100'001, 10'000'000'000ll); break;
                case 2: v = layout->cap; break;
                default: v = pick(0, 100'000); break;
            }
        }
        container.set(list, entry_values);
    };

    // One question to both: the engine plain, then the hooks; every answer and map call equal.
    auto compare = [&](std::int32_t id) {
        std::int64_t engine_out = -7, hook_out = -9;
        check(general(container.block, &engine_out, id) == &engine_out, "engine general returns out");
        check(smt::general_lookup_entry(container.block, &hook_out, id) == &hook_out, "hook general returns out");
        check(engine_out == hook_out, "general lookup answers equal");
        map_calls = 0;
        std::int64_t engine_pair = -7, hook_pair = -9;
        check(paired(owner_object, &engine_pair, container.block, id) == &engine_pair, "engine paired returns out");
        const int engine_calls = map_calls;
        map_calls = 0;
        check(smt::paired_lookup_entry(owner_object, &hook_pair, container.block, id) == &hook_pair, "hook paired returns out");
        check(engine_calls == 1 && map_calls == 1, "the map routine is called exactly once by each");
        check(engine_pair == hook_pair, "paired lookup answers equal");
        ++compared;
        if (engine_out) ++found_first;
        if (engine_pair != engine_out) ++found_mapped;
        if (engine_out == layout->cap) ++capped;
    };

    // Every size from 0 to 80 (every SIMD tail), then random sizes up to 2,000, over small and wide id ranges.
    for (std::int32_t size = 0; size <= 80; ++size)
        for (int round = 0; round < 6; ++round) {
            random_container(size, round < 3 ? 24 : type_count);
            for (std::int32_t id = 0; id < 40; ++id) compare(static_cast<std::int32_t>(pick(0, type_count - 1)));
        }
    for (int round = 0; round < 300; ++round) {
        random_container(static_cast<std::int32_t>(pick(81, max_ids)), round % 2 ? 64 : type_count);
        for (int q = 0; q < 60; ++q) compare(static_cast<std::int32_t>(pick(0, type_count - 1)));
    }
    // Mutated containers: an entry replaced, one appended, one removed, a value changed between questions.
    random_container(500, type_count);
    std::vector<std::int32_t> list(container.ids, container.ids + 500);
    std::vector<std::int64_t> entry_values(500);
    for (int i = 0; i < 500; ++i) entry_values[i] = container.values[i * 2];
    for (int step = 0; step < 400; ++step) {
        switch (step % 4) {
            case 0: list[pick(0, list.size() - 1)] = static_cast<std::int32_t>(pick(0, type_count - 1)); break;
            case 1: list.push_back(static_cast<std::int32_t>(pick(0, type_count - 1))); entry_values.push_back(pick(-50, 200'000)); break;
            case 2: if (list.size() > 1) { const auto at = pick(0, list.size() - 1); list.erase(list.begin() + at); entry_values.erase(entry_values.begin() + at); } break;
            default: entry_values[pick(0, entry_values.size() - 1)] = pick(-200'000, 200'000); break;
        }
        container.set(list, entry_values);
        for (int q = 0; q < 20; ++q) compare(static_cast<std::int32_t>(pick(0, type_count - 1)));
    }
    check(found_first > 1000 && found_mapped > 1000 && capped > 10, "the questions reach found, mapped and capped answers");

    // The hooks installed with MinHook on the engine's own bytes answer through the routines' entries.
    check(MH_Initialize() == MH_OK, "MinHook");
    check(MH_CreateHook(reinterpret_cast<void*>(general), reinterpret_cast<void*>(&smt::general_lookup_entry),
                        reinterpret_cast<void**>(&smt::original_general_lookup)) == MH_OK &&
          MH_CreateHook(reinterpret_cast<void*>(paired), reinterpret_cast<void*>(&smt::paired_lookup_entry),
                        reinterpret_cast<void**>(&smt::original_paired_lookup)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "hooks installed");
    long long hooked_compared = 0;
    for (int round = 0; round < 50; ++round) {
        random_container(static_cast<std::int32_t>(pick(0, max_ids)), type_count);
        for (int q = 0; q < 40; ++q) {
            const auto id = static_cast<std::int32_t>(pick(0, type_count - 1));
            std::int64_t plain = 0, through = 1, plain_pair = 0, through_pair = 1;
            smt::original_general_lookup(container.block, &plain, id);
            general(container.block, &through, id);
            map_calls = 0;
            smt::original_paired_lookup(owner_object, &plain_pair, container.block, id);
            paired(owner_object, &through_pair, container.block, id);
            check(plain == through && plain_pair == through_pair && map_calls == 2, "hooked entries answer as the engine");
            ++hooked_compared;
        }
    }
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "hooks removed");
    std::printf("modifier_scan_test: both engine lookups on %s, %lld questions equal plain and %lld through MinHook "
                "(%lld found, %lld with a mapped value, %lld capped); one map call each; no read past the count\n",
                argv[1], compared, hooked_compared, found_first, found_mapped, capped);
    return 0;
}
