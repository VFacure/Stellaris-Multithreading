// The fleet ceiling (fleet_ceiling.hpp), on the engine's own bytes: the queue command's execute and the buildable
// types' type functions (tools/fleet_ceiling.py --fixture), run in a stand-in image behind the hook. The routines the
// execute calls are stubs that record the call; the queue add is one of them. The game is not launched.
//
//   fleet_ceiling_test.exe <build id> <fleet_ceiling.bin>
#include "build_adapter.hpp"
#include "fleet_ceiling.hpp"
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static std::string stage = "start";
static void check(bool ok, const std::string& message) {
    if (ok) return;
    std::printf("FAIL (%s): %s\n", stage.c_str(), message.c_str());
    std::exit(1);
}

namespace {
constexpr std::size_t page = 0x1000;
struct Image {
    unsigned char* base = nullptr;
    explicit Image(std::size_t size) {
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "reserve the stand-in image");
    }
    unsigned char* commit(std::uintptr_t rva, std::size_t bytes) {
        const std::uintptr_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
        check(VirtualAlloc(base + low, high - low, MEM_COMMIT, PAGE_EXECUTE_READWRITE) == base + low, "commit image pages");
        return base + rva;
    }
};

// The world: a game day, single player or not, and the log.
std::int32_t today = 400;
bool single_player = true;
std::vector<std::string> lines;
std::int64_t day_key(void*) { return (std::int64_t{7} << 32) | (today + 1); }
bool allowed(void*) { return single_player; }
void capture(const char* line) { lines.emplace_back(line); }

// The stubs for the routines the execute calls, in call order.
// The queue add is the stub called with the country (r8) and a pointer to the buildable (r9); it writes the new item's
// id through rdx. Other stubs (the log check) get no usable arguments and return a zeroed block (logging off).
std::uintptr_t expected_country = 0, queued_buildable = 0;
int stub_calls = 0;
alignas(16) unsigned char zero_block[0x100];
template<int N> std::uintptr_t stub(std::uintptr_t, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    ++stub_calls;
    if (expected_country && c == expected_country && d) {
        queued_buildable = *reinterpret_cast<const std::uintptr_t*>(d);
        const std::uint32_t id = 0x00000077;
        std::memcpy(reinterpret_cast<void*>(b), &id, 4);
    }
    return reinterpret_cast<std::uintptr_t>(zero_block);
}
using Stub = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);
const Stub stubs[] = {&stub<0>, &stub<1>, &stub<2>, &stub<3>, &stub<4>, &stub<5>, &stub<6>, &stub<7>};

void jump(unsigned char* at, const void* to) {
    const unsigned char op[6] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(at, op, 6);
    const auto target = reinterpret_cast<std::uint64_t>(to);
    std::memcpy(at + 6, &target, 8);
}

// Stand-ins for the engine's objects, laid out by the build adapter.
struct Fake {
    std::vector<unsigned char> bytes;
    explicit Fake(std::size_t n) : bytes(n, 0) {}
    std::uintptr_t at() { return reinterpret_cast<std::uintptr_t>(bytes.data()); }
    template<class T> void put(std::size_t offset, T v) { std::memcpy(bytes.data() + offset, &v, sizeof v); }
    template<class T> T get(std::size_t offset) { T v; std::memcpy(&v, bytes.data() + offset, sizeof v); return v; }
};
std::uintptr_t design_of_fake = 0;
std::uintptr_t design_getter(std::uintptr_t) { return design_of_fake; }
std::uint32_t army_type(std::uintptr_t) { return 0x7fff0001; }   // a buildable type no military token names
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: fleet_ceiling_test <build id> <fleet_ceiling.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const smt::FleetCeilingLayout& l = build->fleet_ceiling;
    check(l.execute.size != 0, "the build offers the fleet ceiling");

    stage = "fixture";
    std::ifstream file(argv[2], std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTFCL01", 8) == 0, "fixture header");
    std::size_t at = 8;
    auto u32 = [&] { std::uint32_t v; check(at + 4 <= data.size(), "fixture length"); std::memcpy(&v, data.data() + at, 4); at += 4; return v; };
    Image image(0x3600000);
    const std::uint32_t blobs = u32();
    check(blobs == 1 + smt::fleet_ceiling_token_count, "the execute and seven type functions");
    std::uintptr_t type_fn[smt::fleet_ceiling_token_count]{};
    for (std::uint32_t i = 0; i < blobs; ++i) {
        const std::uint32_t rva = u32(), size = u32();
        check(at + size <= data.size(), "routine bytes");
        std::memcpy(image.commit(rva, size + 16), data.data() + at, size);
        at += size;
        if (i == 0) check(rva == l.execute.rva && size == l.execute.size, "the execute is the adapter's");
        else type_fn[i - 1] = reinterpret_cast<std::uintptr_t>(image.base + rva);
    }
    // The execute's own bytes hold their reviewed hash.
    {
        const smt::Routine r = l.execute;
        check(smt::routine_matches(r, image.base + r.rva, r.size), "the execute holds its reviewed bytes");
    }
    const std::uint32_t call_count = u32();
    check(call_count >= 2 && call_count <= std::size(stubs), "the execute's call targets");
    for (std::uint32_t i = 0; i < call_count; ++i) jump(image.commit(u32(), 16), reinterpret_cast<const void*>(stubs[i]));
    const std::uint32_t global_count = u32();
    for (std::uint32_t i = 0; i < global_count; ++i) std::memset(image.commit(u32(), 8), 0, 8);
    check(at == data.size(), "nothing else in the fixture");
    // The type functions are the engine's: each returns its token.
    for (std::size_t i = 0; i < smt::fleet_ceiling_token_count; ++i)
        check(reinterpret_cast<std::uint32_t (*)(std::uintptr_t)>(type_fn[i])(0) == l.tokens[i], "a type function returns its token");

    // The country registry with one country, id 0x01000005 (index 5).
    stage = "world";
    const std::uint32_t country_id = 0x01000005;
    Fake country(l.used_naval_offset + 0x100);
    country.put<std::uint32_t>(l.country_id_in_country, country_id);
    Fake entries(16 * l.registry_entry_stride);
    entries.put<std::uintptr_t>(5 * l.registry_entry_stride + l.registry_entry_object, country.at());
    Fake registry(0x40);
    registry.put<std::uintptr_t>(l.registry_entries_offset, entries.at());
    registry.put<std::uint32_t>(l.registry_count_offset, 16);
    { const std::uintptr_t r = registry.at(); std::memcpy(image.commit(l.country_registry_rva, 8), &r, 8); }
    expected_country = country.at();
    auto set_used = [&](std::int64_t whole_units_times_100000) { country.put<std::int64_t>(l.used_naval_offset, whole_units_times_100000); };
    // Stand-in ships the country already has: the ceiling must never touch them.
    std::vector<std::uint32_t> fleet(1700, 0xabcd);

    // A buildable of a given type: its vtable's type slot is the engine's type function for that token.
    std::vector<std::uintptr_t> vtable(64, 0), implementation_vtable(64, 0);
    implementation_vtable[l.design_slot / 8] = reinterpret_cast<std::uintptr_t>(&design_getter);
    Fake buildable(l.embedded_offset + l.stage_index_offset + 0x40);
    buildable.put<std::uintptr_t>(0, reinterpret_cast<std::uintptr_t>(vtable.data()));
    buildable.put<std::uintptr_t>(l.embedded_offset, reinterpret_cast<std::uintptr_t>(implementation_vtable.data()));
    buildable.put<std::int32_t>(l.embedded_offset + l.stage_index_offset, 1);
    // Its design: two growth stages; stage 1's ship size uses `usage` naval capacity.
    Fake size(l.size_usage_offset + 8);
    Fake stages(2 * l.stage_stride);
    stages.put<std::uintptr_t>(l.stage_stride + l.stage_size_offset, size.at());
    Fake design(l.stage_count_offset + 8);
    design.put<std::uintptr_t>(l.stages_offset, stages.at());
    design.put<std::int32_t>(l.stage_count_offset, 2);
    design_of_fake = design.at();

    auto run = [&](std::uintptr_t type_function, std::int64_t usage) {
        vtable[l.type_slot / 8] = type_function;
        size.put<std::int64_t>(l.size_usage_offset, usage);
        Fake command(0x40);
        command.put<std::uint32_t>(0x18, 42);
        command.put<std::uintptr_t>(l.buildable_offset, buildable.at());
        command.put<std::uint32_t>(l.country_id_offset, country_id);
        command.put<std::uint32_t>(0x2c, 0xffffffffu);
        queued_buildable = 0;
        stub_calls = 0;
        std::uint32_t result = 0x5555;
        void* returned = smt::queue_command_execute_entry(reinterpret_cast<void*>(command.at()), &result);
        check(returned == &result, "the execute returns its result pointer");
        const bool queued = command.get<std::uintptr_t>(l.buildable_offset) == 0;   // the engine moved it to the queue
        if (queued) check(stub_calls >= 2, "the engine's execute ran: the log check and the queue add");
        else check(stub_calls == 0 && command.get<std::uintptr_t>(l.buildable_offset) == buildable.at() && result == 0xffffffffu,
                   "a refused order never reaches the engine; the command keeps its buildable; the result is no item");
        if (queued && expected_country)
            check(queued_buildable == buildable.at() && result == 0x77, "the queue add got this country's buildable");
        return queued;
    };
    smt::FleetCeilingWorld world{};
    world.day_key = &day_key;
    world.allowed = &allowed;
    world.sink = &capture;
    smt::original_queue_command_execute = reinterpret_cast<smt::QueueCommandExecute>(image.base + l.execute.rva);
    const std::int64_t one = l.fixed_point_one;

    stage = "under the ceiling";
    smt::configure_fleet_ceiling(image.base, l, 4000, world);
    set_used(4000 * one - 1);
    for (std::size_t i = 0; i < smt::fleet_ceiling_token_count; ++i)
        check(run(type_fn[i], 100000), "under the ceiling every ship order goes through the engine's execute to the queue");
    check(lines.empty(), "nothing logged under the ceiling");

    stage = "at the ceiling";
    set_used(4000 * one);
    for (std::size_t i = 0; i + 1 < smt::fleet_ceiling_token_count; ++i)
        check(!run(type_fn[i], 100000), "at the ceiling a military ship order is refused (type " + std::to_string(i) + ")");
    check(run(type_fn[6], 100000), "a colony ship passes at the ceiling");
    check(run(type_fn[0], 0), "a science or construction ship (no naval capacity) passes at the ceiling");
    check(run(reinterpret_cast<std::uintptr_t>(&army_type), 100000), "an army, a building or a module passes");
    check(country.get<std::int64_t>(l.used_naval_offset) == 4000 * one, "the country's naval capacity is untouched");
    for (std::uint32_t s : fleet) check(s == 0xabcd, "existing ships stay");
    check(lines.size() == 1 && lines[0].find("country 16777221 uses 4000 naval capacity") != std::string::npos,
          "one line for the country when it is first stopped");
    set_used(52000 * one);
    check(!run(type_fn[0], 100000), "far above the ceiling a new warship is refused");
    check(lines.size() == 1, "the same country is not logged twice");
    auto totals = smt::fleet_ceiling_totals();
    check(totals.blocked == 7 && totals.civilian == 1, "the counts");

    stage = "off, multiplayer, no country";
    smt::configure_fleet_ceiling(image.base, l, 0, world);
    check(run(type_fn[0], 100000), "naval_capacity = 0 turns the ceiling off");
    smt::configure_fleet_ceiling(image.base, l, 4000, world);
    single_player = false;
    check(run(type_fn[0], 100000), "multiplayer runs the engine alone");
    single_player = true;
    entries.put<std::uintptr_t>(5 * l.registry_entry_stride + l.registry_entry_object, 0);
    expected_country = 0;
    check(run(type_fn[0], 100000), "an id that names no live country passes");
    entries.put<std::uintptr_t>(5 * l.registry_entry_stride + l.registry_entry_object, country.at());
    expected_country = country.at();

    stage = "the window line";
    lines.clear();
    smt::configure_fleet_ceiling(image.base, l, 4000, world);
    for (int d = 0; d < 31; ++d, ++today) check(!run(type_fn[2], 100000), "a reinforcement is refused every day");
    check(!run(type_fn[2], 100000), "and the next day");
    bool summary = false;
    for (const auto& line : lines) summary = summary || line.find("military ship orders stopped at 4000 naval capacity") != std::string::npos;
    check(summary, "a 30-day line counts the orders stopped");

    std::printf("PASS: fleet ceiling on %s: the engine's queue command execute and type functions; under 4,000 every ship "
                "order reaches the queue, at 4,000 or more every military type is refused (nothing queued, the command keeps "
                "its buildable), colony, civilian and other buildables pass, existing ships and capacity untouched, off at 0, "
                "multiplayer and unknown countries pass, one line per country and a 30-day count. Game not launched.\n",
                argv[1]);
    return 0;
}
