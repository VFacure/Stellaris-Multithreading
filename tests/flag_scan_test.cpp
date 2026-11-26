// Features flag_simd and flag_expiry_skip: the engine's has-flag evaluator and its flag container's daily update,
// extracted from the installed executable, run plain and behind the production hooks through MinHook. Every answer of
// the hooked evaluator equals the engine's, for every count and every position of the id, with the id array ending at
// a page the test cannot read. Every container the hooked daily update leaves equals the one the engine leaves, and a
// container with no timed flag is not handed to the engine at all. The triggers and containers are test objects laid
// out as the manifest says; tools/flag_scan.py checks that layout against the instructions.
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
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTFLG01", 8) && std::fread(&routines, 4, 1, input) == 1 && routines == 2,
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
// Container fields the engine's daily update uses beside the ones the hooks read: the dates array, and the counts of
// the dates and days arrays. They are in the fixture's instructions.
constexpr std::size_t flags_dates = 0x28, flags_date_count = 0x34, flags_day_array = 0x38, array_count = 0x14, container_size = 0x60;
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
// The engine's array resize, as the daily update uses it: one entry fewer.
static void shrink_array(unsigned char* array, std::int32_t count) { put(array + array_count, count); }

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
    std::vector<std::int32_t> dates, days;
    void bind() {
        std::memset(block, 0, sizeof block);
        const auto count = static_cast<std::int32_t>(ids.size());
        put(block + layout->flags_ids, ids.data());
        put(block + layout->flags_count, count);
        put(block + flags_dates, dates.data());
        put(block + flags_date_count, count);
        put(block + layout->flags_days, days.data());
        put(block + flags_day_array + array_count, count);
    }
    std::int32_t count() const { return get<std::int32_t>(block + layout->flags_count); }
    bool same(const Container& other) const {
        const std::int32_t n = count();
        if (n != other.count() || get<std::int32_t>(block + flags_date_count) != get<std::int32_t>(other.block + flags_date_count) ||
            get<std::int32_t>(block + flags_day_array + array_count) != get<std::int32_t>(other.block + flags_day_array + array_count)) return false;
        // Past the count the arrays keep what a removal left behind; the engine reads none of it, but it must match too.
        return ids == other.ids && dates == other.dates && days == other.days;
    }
};

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::flag_simd) && (build->features & smt::flag_expiry_skip), "named build offers both flag features");
    const smt::FlagScanLayout& reviewed = build->flag_scan;
    layout = &reviewed;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const Extracted& has_flag_code = fixture[0];
    const Extracted& update_code = fixture[1];
    check(has_flag_code.rva == reviewed.has_flag.rva && smt::routine_matches(reviewed.has_flag, has_flag_code.code.data(), has_flag_code.code.size()) &&
          update_code.rva == reviewed.update_flags.rva && smt::routine_matches(reviewed.update_flags, update_code.code.data(), update_code.code.size()),
          "each fixture routine is the build's");
    check(reviewed.trigger_get_flags / 8 < sizeof trigger_table / sizeof trigger_table[0] && reviewed.trigger_get_flags % 8 == 0 &&
          reviewed.trigger_dynamic + 8 <= trigger_size && reviewed.trigger_flag + 2 <= trigger_size, "the trigger fields fit the test trigger");

    // ---- Fingerprints through the production checks ----
    int refused = 0;
    {
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(image, "image");
        smt::BuildAdapter local = *build;
        std::memcpy(image + 0x100, has_flag_code.code.data(), has_flag_code.code.size());
        std::memcpy(image + 0x800, update_code.code.data(), update_code.code.size());
        local.flag_scan.has_flag.rva = 0x100;
        local.flag_scan.update_flags.rva = 0x800;
        check(smt::flag_simd_routine_matches(image, local) && smt::flag_expiry_routine_matches(image, local), "the reviewed routines are accepted");
        image[0x100 + has_flag_code.code.size() / 2] ^= 0x01;
        check(!smt::flag_simd_routine_matches(image, local) && smt::flag_expiry_routine_matches(image, local),
              "a changed evaluator is refused, and only by its own feature"); ++refused;
        image[0x100 + has_flag_code.code.size() / 2] ^= 0x01;
        image[0x800 + update_code.code.size() / 2] ^= 0x01;
        check(smt::flag_simd_routine_matches(image, local) && !smt::flag_expiry_routine_matches(image, local),
              "a changed daily update is refused, and only by its own feature"); ++refused;
        image[0x800 + update_code.code.size() / 2] ^= 0x01;
        smt::BuildAdapter empty = local;
        empty.flag_scan.has_flag.size = 0;
        empty.flag_scan.update_flags.size = 0;
        check(!smt::flag_simd_routine_matches(image, empty) && !smt::flag_expiry_routine_matches(image, empty), "a build without the routines is refused");
        refused += 2;
        VirtualFree(image, 0, MEM_RELEASE);
    }

    // ---- The two scans on their own: every count and position, the array ending at an unreadable page ----
    const Guarded guard(0x1000);
    std::mt19937 random(20261126);
    long scan_checks = 0;
    for (std::int32_t count = 0; count <= 70; ++count) {
        auto* ids = reinterpret_cast<std::uint16_t*>(guard.ending(static_cast<std::size_t>(count) * 2));
        auto* days = reinterpret_cast<std::int32_t*>(guard.ending(static_cast<std::size_t>(count) * 4));
        for (std::int32_t i = 0; i < count; ++i) ids[i] = static_cast<std::uint16_t>(1000 + i);
        check(!smt::flag_ids_contain(ids, count, 7) && !smt::flag_ids_contain(ids, count, static_cast<std::uint16_t>(1000 + count)),
              "an id that is not in the array is not found");
        for (std::int32_t i = 0; i < count; ++i, ++scan_checks)
            check(smt::flag_ids_contain(ids, count, static_cast<std::uint16_t>(1000 + i)) &&
                  !smt::flag_ids_contain(ids, i, static_cast<std::uint16_t>(1000 + i)), "an id is found at its position, and not before it");
        for (std::int32_t i = 0; i < count; ++i) days[i] = i % 3 ? -1 : INT_MIN;
        check(!smt::flag_days_any_timed(days, count), "entries of -1 and less are not timed");
        for (std::int32_t i = 0; i < count; ++i)
            for (const std::int32_t value : {0, 1, INT_MAX}) {
                days[i] = value;
                check(smt::flag_days_any_timed(days, count) && !smt::flag_days_any_timed(days, i), "an entry above -1 is timed, at its position only");
                days[i] = -1;
                ++scan_checks;
            }
    }

    // ---- The engine routines ----
    relocated::Routine has_flag_space, update_space;
    check(has_flag_code.externals.size() == 1 && has_flag_code.externals[0].kind == 0 && update_code.externals.size() == 1 &&
          update_code.externals[0].kind == 0, "each routine calls one engine routine");
    has_flag_space.bind(has_flag_code.externals[0].target, reinterpret_cast<const void*>(&resolve_dynamic));
    update_space.bind(update_code.externals[0].target, reinterpret_cast<const void*>(&shrink_array));
    unsigned char* has_flag_entry = has_flag_space.load(has_flag_code.code.data(), has_flag_code.code.size(), has_flag_code.rva, has_flag_code.externals);
    unsigned char* update_entry = update_space.load(update_code.code.data(), update_code.code.size(), update_code.rva, update_code.externals);
    // Called through volatile pointers so that each call goes to the routine's entry, where the hook sits.
    const smt::HasFlag volatile evaluate = reinterpret_cast<smt::HasFlag>(has_flag_entry);
    const smt::UpdateFlags volatile daily_update = reinterpret_cast<smt::UpdateFlags>(update_entry);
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
    small.ids = {5, 9, 2}; small.dates.assign(3, 0); small.days.assign(3, -1);
    small.bind();
    check(ask(small, 9, false) && !ask(small, 4, false) && ask(small, 2, true) && !ask(small, 7, true) && dynamic_resolutions == 2,
          "plain: the engine finds a static and a dynamic flag, and misses an absent one");

    smt::configure_flag_scan(reviewed);
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(has_flag_entry, reinterpret_cast<void*>(&smt::has_flag_entry), reinterpret_cast<void**>(&smt::original_has_flag)) == MH_OK &&
          MH_CreateHook(update_entry, reinterpret_cast<void*>(&smt::update_flags_entry), reinterpret_cast<void**>(&smt::original_update_flags)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on the evaluator and the daily update");
    smt::FlagScanCounts start = smt::flag_scan_counts();
    check(start.answered == 0 && start.dynamic == 0 && start.skipped == 0 && start.updated == 0, "nothing counted before the first hooked call");

    // ---- Hooked evaluator against the engine's ----
    std::uint64_t answered = 0, passed = 0;
    long evaluations = 0, found = 0;
    for (int round = 0; round < 1500; ++round) {
        const std::int32_t count = round < 140 ? round / 2 : static_cast<std::int32_t>(random() % 700);
        Container container;
        // The id array ends at the unreadable page: a scan that reads past the count faults.
        auto* ids = reinterpret_cast<std::uint16_t*>(guard.ending(static_cast<std::size_t>(count) * 2));
        for (std::int32_t i = 0; i < count; ++i) ids[i] = static_cast<std::uint16_t>(random() % 900);
        container.dates.assign(static_cast<std::size_t>(count), 0); container.days.assign(static_cast<std::size_t>(count), -1);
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

    // ---- Hooked daily update against the engine's ----
    std::uint64_t skipped = 0, updated = 0;
    long removed = 0;
    for (int round = 0; round < 30000; ++round) {
        const auto count = static_cast<std::int32_t>(round < 200 ? round / 4 : random() % 120);
        const int timed_share = round % 3 == 0 ? 0 : 1 + static_cast<int>(random() % 12);  // one container in three has no timed flag
        Container engine, hooked;
        bool any_timed = false;
        for (std::int32_t i = 0; i < count; ++i) {
            engine.ids.push_back(static_cast<std::uint16_t>(random()));
            engine.dates.push_back(static_cast<std::int32_t>(random()));
            std::int32_t days = -1;
            if (timed_share && random() % static_cast<unsigned>(timed_share * 4) == 0) days = static_cast<std::int32_t>(random() % 4);
            else if (random() % 50 == 0) days = -2 - static_cast<std::int32_t>(random() % 5);
            any_timed |= days > -1;
            engine.days.push_back(days);
        }
        hooked.ids = engine.ids; hooked.dates = engine.dates; hooked.days = engine.days;
        engine.bind(); hooked.bind();
        const Container before = hooked;
        smt::original_update_flags(engine.block);
        daily_update(hooked.block);
        if (!hooked.same(engine)) { std::fprintf(stderr, "FAIL: daily update differs from the engine's: count %d\n", count); return 1; }
        const bool skip = count >= smt::flag_expiry_min_count && !any_timed;
        if (skip && (hooked.ids != before.ids || hooked.days != before.days || hooked.count() != count)) {
            std::fprintf(stderr, "FAIL: a container with no timed flag changed\n"); return 1;
        }
        skip ? ++skipped : ++updated;
        removed += count - hooked.count();
    }
    counts = smt::flag_scan_counts();
    check(counts.skipped == skipped && counts.updated == updated && skipped > 4096 && updated > 4096 && removed > 1000,
          "the daily update's counters equal the test's; flags expired, and containers without timed flags were skipped");

    // ---- Four threads at once on shared containers ----
    {
        Container shared;
        for (int i = 0; i < 300; ++i) shared.ids.push_back(static_cast<std::uint16_t>(i * 3));
        shared.dates.assign(300, 0); shared.days.assign(300, -1);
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
                    daily_update(shared.block);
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
    daily_update(small.block);
    const smt::FlagScanCounts after = smt::flag_scan_counts();
    check(after.answered == end.answered && after.updated == end.updated, "restored: nothing reaches the hooks");
    std::printf("flag_scan_test: the engine's has-flag evaluator and daily flag update on %s; %ld evaluations equal the engine's (%ld found), "
                "the id array ending at an unreadable page; %llu daily updates skipped and %llu passed on, every container equal to the "
                "engine's, %ld flags expired; %ld scan positions; no container, four threads and restore pass; %d fingerprint refusals\n",
                argv[1], evaluations, found, static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(updated), removed,
                scan_checks, refused);
    return 0;
}
