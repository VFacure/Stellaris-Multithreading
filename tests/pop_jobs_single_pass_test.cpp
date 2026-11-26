// Feature pop_jobs_single_pass: the engine's daily variant of the colony update, extracted from the installed
// executable, calls a stand-in for the job routine. Plain, it calls it twice with the same colony range; with the
// production hook installed on the stand-in through MinHook, once. Calls from anywhere else, and the first call of
// the pair, reach the routine with every argument. The monthly caller is checked from its instructions by
// tools/pop_jobs_single_pass.py. Usage: pop_jobs_single_pass_test.exe <build-id> <pop_jobs_single_pass.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "pop_jobs_single_pass.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// The stand-in job routine: records the colony range each call is given.
struct Seen { void* date; std::uint32_t* first; std::uint32_t* last; std::uint64_t stack[4]; };
static std::vector<Seen> seen;
// The answer is read from a volatile, and the routine is called through one, so the compiler cannot assume either.
static volatile std::uint64_t answer = 0x1234;
__attribute__((noinline)) static std::uint64_t fake_job_routine(void* date, void* range, void*, void*, std::uint64_t e,
                                                                std::uint64_t f, std::uint64_t g, std::uint64_t h) {
    auto** bounds = static_cast<std::uint32_t**>(range);
    seen.push_back({date, bounds ? bounds[0] : nullptr, bounds ? bounds[1] : nullptr, {e, f, g, h}});
    asm volatile("");
    return answer;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::pop_jobs_single_pass), "named build offers the single pop-job pass");
    const auto& layout = build->pop_jobs_pass;
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint64_t rva = 0; std::uint32_t size = 0, count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTPJP01", 8) && std::fread(&rva, 8, 1, input) == 1 &&
          std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size < 0x10000, "fixture header");
    std::vector<unsigned char> code(size);
    check(std::fread(code.data(), 1, size, input) == size, "routine bytes");
    std::vector<relocated::External> externals(count);
    for (auto& e : externals)
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
              std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(rva == layout.daily_update.rva && size == layout.daily_update.size && smt::routine_matches(layout.daily_update, code.data(), size),
          "the fixture is the build's daily caller");
    check(layout.daily_second_call > rva && layout.daily_second_call + layout.call_length <= rva + size && layout.call_length == 5,
          "the reviewed second call lies inside the daily caller");

    // Fingerprints through the production check: the three routines at base + rva in a fake image. Only the daily
    // caller's bytes are in the fixture, so the other two are refused here and a layout naming the daily caller for
    // all three is accepted.
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image, "image");
    std::memcpy(image, code.data(), size);
    smt::BuildAdapter local = *build;
    local.pop_jobs_pass.daily_update.rva = 0;
    local.pop_jobs_pass.job_routine = local.pop_jobs_pass.monthly_update = local.pop_jobs_pass.daily_update;
    check(smt::pop_jobs_routines_match(image, local), "reviewed bytes are accepted");
    int refused = 0;
    image[size / 2] ^= 1;
    check(!smt::pop_jobs_routines_match(image, local), "a modified caller is refused"); ++refused;
    image[size / 2] ^= 1;
    for (smt::Routine* routine : {&local.pop_jobs_pass.job_routine, &local.pop_jobs_pass.monthly_update, &local.pop_jobs_pass.daily_update}) {
        const smt::Routine kept = *routine;
        routine->size = 0;
        check(!smt::pop_jobs_routines_match(image, local), "a missing routine is refused"); ++refused;
        *routine = build->pop_jobs_pass.monthly_update;  // another routine's hash over these bytes
        routine->rva = 0;
        check(!smt::pop_jobs_routines_match(image, local), "a routine with other bytes is refused"); ++refused;
        *routine = kept;
    }
    local.pop_jobs_pass.call_length = 0;
    check(!smt::pop_jobs_routines_match(image, local), "a layout without a call length is refused"); ++refused;
    VirtualFree(image, 0, MEM_RELEASE);

    // The engine's daily caller: (colony manager, flag byte, date). It compares the flag with a global byte.
    relocated::Routine space;
    space.bind(layout.job_routine.rva, reinterpret_cast<const void*>(&fake_job_routine));
    unsigned char* entry = space.load(code.data(), size, rva, externals);
    unsigned char* flag_global = nullptr;
    for (const auto& e : externals) if (e.kind == 2) flag_global = space.data(e.target);
    check(flag_global, "the caller reads its flag global");
    std::uint32_t colonies[5] = {11, 12, 13, 14, 15};
    unsigned char manager[0x40]{};
    const std::uint32_t* ids = colonies;
    std::memcpy(manager + 8, &ids, sizeof ids);
    const std::int32_t colony_count = 5;
    std::memcpy(manager + 0x14, &colony_count, 4);
    int date = 0;
    const auto daily = reinterpret_cast<void (*)(void*, std::uint8_t, void*)>(entry);
    const auto run = [&](std::uint8_t flag, std::uint8_t global) { seen.clear(); *flag_global = global; daily(manager, flag, &date); return seen.size(); };
    const auto whole_range = [&](const Seen& s) { return s.date == &date && s.first == colonies && s.last == colonies + 5; };

    check(run(0, 0) == 2 && whole_range(seen[0]) && whole_range(seen[1]), "plain: two passes over the same colonies");
    check(run(1, 1) == 1 && whole_range(seen[0]), "plain: a set flag that matches runs the first pass only");
    check(run(1, 0) == 0 && run(0, 1) == 0, "plain: a flag that differs runs no pass");

    // The production hook on the job routine, bound to the relocated caller's second call.
    smt::PopJobsPassLayout bound = layout;
    bound.daily_second_call = layout.daily_second_call - rva;      // base is the relocated caller's entry
    bound.monthly_second_call = 0x7fff0000;                         // no such caller in this test
    smt::configure_pop_jobs_single_pass(entry, bound);
    check(MH_Initialize() == MH_OK, "MinHook");
    void* target = reinterpret_cast<void*>(&fake_job_routine);
    check(MH_CreateHook(target, reinterpret_cast<void*>(&smt::update_pop_jobs_entry), reinterpret_cast<void**>(&smt::original_update_pop_jobs)) == MH_OK &&
          MH_EnableHook(target) == MH_OK, "production detour on the job routine");
    check(run(0, 0) == 1 && whole_range(seen[0]), "hooked: the second pass of the pair is skipped, the first is whole");
    check(run(1, 1) == 1 && whole_range(seen[0]), "hooked: the first pass still runs when the engine itself skips the second");
    check(run(1, 0) == 0 && run(0, 1) == 0, "hooked: a flag that differs still runs no pass");
    // Any other caller reaches the routine with all eight arguments and gets its answer.
    seen.clear();
    void* range[2] = {colonies + 1, colonies + 3};
    const smt::UpdatePopJobs volatile direct = reinterpret_cast<smt::UpdatePopJobs>(target);
    answer = 0x5678;
    check(direct(&date, range, nullptr, nullptr, 5, 6, 7, 8) == 0x5678 && seen.size() == 1 && seen[0].first == colonies + 1 &&
          seen[0].last == colonies + 3 && seen[0].stack[0] == 5 && seen[0].stack[1] == 6 && seen[0].stack[2] == 7 && seen[0].stack[3] == 8,
          "hooked: another caller reaches the engine with every argument");
    check(MH_DisableHook(target) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    check(run(0, 0) == 2, "restored: two passes again");
    std::printf("pop_jobs_single_pass_test: the engine's daily caller on %s runs 2 passes plain and 1 hooked over the same "
                "colonies; flags, other callers and restore pass; %d fingerprint refusals\n", argv[1], refused);
    return 0;
}
