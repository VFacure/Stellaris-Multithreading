// The map end guard (map_end_guard.hpp) on the engine's own merge task (fixture from tools/map_end_guard.py --fixture).
//
// The engine's bytes run in a test region (tests/relocated_routine.hpp); the insert they call records each id.
// - A healthy chain of id sets: the engine merges every live id once, in slot order, and clears each set.
// - One set's end marker is 0 and only zeroed memory follows it up to an unmapped page, as in the crash:
//   - unguarded (a child process), the engine walks past the set's end and faults with an access violation;
//   - through the production detour, the marker is restored first and the engine merges exactly the live ids.
// - The guard leaves alone a set whose marker is intact, a set in the executable's range (the shared empty set), and
//   a record with a negative mask; it changes nothing but the marker byte.
//
//   map_end_guard_test.exe <build id> <map_end_guard.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "map_end_guard.hpp"
#include "relocated_routine.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
std::string stage = "start";
void check(bool ok, const std::string& message) {
    if (ok) return;
    std::printf("FAIL (%s): %s\n", stage.c_str(), message.c_str());
    std::exit(1);
}

struct Fixture { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
Fixture read_fixture(const char* path) {
    FILE* f = std::fopen(path, "rb");
    check(f != nullptr, std::string("open the fixture ") + path);
    char magic[8];
    std::uint32_t size = 0, count = 0;
    Fixture out{};
    check(std::fread(magic, 1, 8, f) == 8 && std::memcmp(magic, "SMTMEG01", 8) == 0, "fixture header");
    check(std::fread(&out.rva, 8, 1, f) == 1 && std::fread(&size, 4, 1, f) == 1 && std::fread(&count, 4, 1, f) == 1, "fixture sizes");
    out.code.resize(size);
    check(std::fread(out.code.data(), 1, size, f) == size, "routine bytes");
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, f) == 1 && std::fread(&e.offset, 4, 1, f) == 1 && std::fread(&e.disp, 4, 1, f) == 1 &&
                  std::fread(&e.target, 8, 1, f) == 1, "external record");
        out.externals.push_back(e);
    }
    check(std::fgetc(f) == EOF, "no trailing fixture data");
    std::fclose(f);
    return out;
}

// ---- The engine's objects, as the merge task reads them (offsets proven by tools/map_end_guard.py) ----------------
constexpr smt::MapEndLayout layout{0x30, 0x40, 0x580, 40, 0x8, 0x14, 0x18};
constexpr std::uint32_t item = 3;          // the record index of the task item
constexpr int mask = 7, extra = 5;         // 8 slots + 5 probe slots + the end marker: 14 slots
constexpr std::size_t slots_per_set = mask + 1 + extra + 1;

std::vector<std::uint32_t> inserted;
std::uintptr_t insert_stub(void*, void* out, void*, const std::uint32_t* key) {
    inserted.push_back(*key);
    return reinterpret_cast<std::uintptr_t>(out);
}
void* copy_stub(void* destination, const void* source, std::size_t size) { return std::memmove(destination, source, size); }

// A set's slots: ids at the given slots, the end marker unless `marker` is 0.
void fill(unsigned char* slots, const std::vector<std::pair<int, std::uint32_t>>& ids, unsigned char marker) {
    std::memset(slots, 0, slots_per_set * 8);
    for (const auto& [slot, id] : ids) {
        slots[slot * 8] = 1;
        std::memcpy(slots + slot * 8 + 4, &id, 4);
    }
    slots[(slots_per_set - 1) * 8] = marker;
}
void set_record(unsigned char* object, unsigned char* slots, int count) {
    unsigned char* record = object + item * layout.stride;
    std::memcpy(record + layout.slots, &slots, 8);
    std::memcpy(record + 0x10, &count, 4);
    const int m = mask;
    std::memcpy(record + layout.mask, &m, 4);
    record[layout.extra] = static_cast<unsigned char>(extra);
}
int count_of(unsigned char* object) { int c; std::memcpy(&c, object + item * layout.stride + 0x10, 4); return c; }

struct World {
    alignas(16) unsigned char task[0x400]{}, context[0x100]{}, head[0x600]{}, first[0x600]{}, second[0x600]{};
    std::vector<unsigned char> head_slots = std::vector<unsigned char>(slots_per_set * 8),
                               first_slots = std::vector<unsigned char>(slots_per_set * 8);
    unsigned char* second_slots = nullptr;   // at the end of a committed range, unmapped memory 192 KB after it
    unsigned char* region = nullptr;
    World() {
        unsigned char* p = context;
        std::memcpy(task + layout.context, &p, 8);
        p = head;
        std::memcpy(context + layout.head, &p, 8);
        p = first;
        std::memcpy(head + layout.chain, &p, 8);
        p = second;
        std::memcpy(first + layout.chain, &p, 8);
        // The second set sits 192 KB before a reserved, never committed page: past its end, zeroed memory, then a fault.
        region = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x50000, MEM_RESERVE, PAGE_NOACCESS));
        check(region && VirtualAlloc(region, 0x40000, MEM_COMMIT, PAGE_READWRITE), "reserve the tail region");
        second_slots = region + 0x40000 - 0x30000 - slots_per_set * 8;
        fill(head_slots.data(), {{2, 99}}, 0xff);
        set_record(head, head_slots.data(), 1);
        fill(first_slots.data(), {{0, 10}, {5, 11}}, 0xff);
        set_record(first, first_slots.data(), 2);
    }
    ~World() { VirtualFree(region, 0, MEM_RELEASE); }
    void second_set(unsigned char marker) {
        fill(second_slots, {{1, 12}}, marker);
        set_record(second, second_slots, 1);
    }
};

using Task = void (*)(void* task, std::uint32_t index);
Task load(relocated::Routine& routine, const Fixture& fixture) {
    std::uint64_t insert = 0, copy = 0;
    for (const auto& e : fixture.externals)
        if (e.kind == 0) (e.offset == 0xeb ? insert : copy) = e.target;   // the call just before `add rbx, 8` (the tool's rule)
    check(insert && copy, "the merge task's two calls: the insert and the copy");
    routine.bind(insert, reinterpret_cast<const void*>(&insert_stub));
    routine.bind(copy, reinterpret_cast<const void*>(&copy_stub));
    return reinterpret_cast<Task>(routine.load(fixture.code.data(), fixture.code.size(), fixture.rva, fixture.externals));
}

LONG WINAPI die_quietly(EXCEPTION_POINTERS* info) {
    TerminateProcess(GetCurrentProcess(), info->ExceptionRecord->ExceptionCode);   // no error dialog, no report
    return EXCEPTION_EXECUTE_HANDLER;
}
}

int main(int argc, char** argv) {
    const bool unguarded = argc == 4 && std::strcmp(argv[1], "--unguarded") == 0;
    check(argc == 3 || unguarded, "usage: map_end_guard_test <build id> <map_end_guard.bin>");
    const char* build = unguarded ? argv[2] : argv[1];
    const char* fixture_path = unguarded ? argv[3] : argv[2];
    SetEnvironmentVariableA("SMT_TEST_BUILD", build);
    const Fixture fixture = read_fixture(fixture_path);
    relocated::Routine routine;
    const Task engine = load(routine, fixture);

    if (unguarded) {
        // The child: the engine's task on the set with no end marker, without the guard. It must fault.
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        SetUnhandledExceptionFilter(&die_quietly);
        World world;
        world.second_set(0);
        engine(world.task, item);
        std::printf("the engine walked a set without its end marker and did not fault\n");
        return 3;
    }

    stage = "healthy sets, the engine's bytes";
    {
        World world;
        world.second_set(0xff);
        inserted.clear();
        engine(world.task, item);
        check(inserted == std::vector<std::uint32_t>{10, 11, 12}, "every live id merged once, in slot order");
        check(count_of(world.first) == 0 && count_of(world.second) == 0 && count_of(world.head) == 0, "every set cleared");
        check(world.second_slots[(slots_per_set - 1) * 8] == 0xff, "the end marker is untouched by a clean run");
    }

    stage = "a set without its end marker, unguarded: the crash";
    {
        char self[MAX_PATH];
        check(GetModuleFileNameA(nullptr, self, MAX_PATH) > 0, "own path");
        std::string command = std::string("\"") + self + "\" --unguarded " + build + " \"" + fixture_path + "\"";
        STARTUPINFOA startup{sizeof startup};
        PROCESS_INFORMATION process{};
        check(CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                             &process) != 0, "start the unguarded run");
        WaitForSingleObject(process.hProcess, 60000);
        DWORD code = 0;
        GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        check(code == 0xC0000005u, "the engine's walk past the set's end faults (access violation), exit code " + std::to_string(code));
    }

    stage = "the same set through the production detour";
    {
        World world;
        world.second_set(0);
        smt::original_merge_task = reinterpret_cast<smt::MergeTask>(engine);
        smt::configure_map_end_guard(layout, 1, 2);   // no set here lies in the executable's range
        const std::uint64_t before = smt::map_end_repairs();
        inserted.clear();
        smt::merge_task_entry(world.task, reinterpret_cast<void*>(static_cast<std::uintptr_t>(item)), nullptr, nullptr);
        check(smt::map_end_repairs() - before == 1, "one end marker restored");
        check(inserted == std::vector<std::uint32_t>{10, 11, 12}, "exactly the live ids merged, as on the healthy sets");
        check(count_of(world.second) == 0 && world.second_slots[(slots_per_set - 1) * 8] == 0xff, "the set cleared, its marker kept");
    }

    stage = "what the guard leaves alone";
    {
        World world;
        world.second_set(0xff);
        unsigned char before[slots_per_set * 8];
        std::memcpy(before, world.second_slots, sizeof before);
        check(smt::guard_merge_task(world.task, item, layout, 1, 2) == 0, "intact markers: nothing to restore");
        check(std::memcmp(before, world.second_slots, sizeof before) == 0, "intact sets unchanged");
        world.second_set(0);
        const auto lo = reinterpret_cast<std::uintptr_t>(world.region), hi = lo + 0x50000;
        check(smt::guard_merge_task(world.task, item, layout, lo, hi) == 0 && world.second_slots[(slots_per_set - 1) * 8] == 0,
              "a set inside the executable's range (the shared empty set) is not written");
        const int negative = -1;
        std::memcpy(world.second + item * layout.stride + layout.mask, &negative, 4);
        check(!smt::restore_map_end(world.second + item * layout.stride, layout, 1, 2), "a negative mask is not a set to repair");
        std::memcpy(before, world.second_slots, sizeof before);
        world.second_set(0);
        before[(slots_per_set - 1) * 8] = 0xff;
        check(smt::restore_map_end(world.second + item * layout.stride, layout, 1, 2), "a zero marker is restored");
        check(std::memcmp(before, world.second_slots, sizeof before) == 0, "only the marker byte changed");
        check(smt::guard_merge_task(nullptr, item, layout, 1, 2) == 0, "no task: nothing");
    }

    std::printf("PASS: map end guard on %s's merge task (%zu bytes): healthy sets merge every live id once; a set with no "
                "end marker faults unguarded (the crash) and merges exactly its live ids through the detour, with one "
                "marker restored; intact sets, the shared empty set and bad records are left alone.\n",
                build, fixture.code.size());
    return 0;
}
