// AI code patches (features ai_war_distance 2^49 and ai_survey_monthly 2^50; from stellaris-engine-fixes by Anodarai,
// MIT, re-implemented). The engine routines that hold each patch, extracted from the installed executable, are laid
// out at their own RVAs in a reserved fake image, so every RIP-relative operand of the original and of the patched
// bytes reaches the define stand-ins at the defines' own RVAs. The production code (src/code_patch.cpp) checks and
// writes the patches; the engine's own instructions run before and after. Usage:
//     ai_code_patches_test.exe <build-id> <ai_code_patches.bin>
//
// - ai_war_distance: the distance malus of CalcGoingToWarScoreAgainst runs over a grid of distances, bordering flags
//   and define values. Unpatched it must give max(MIN, 1.0 - d * MALUS) past the malus distance; patched
//   max(MIN, 1.0 - (d - DISTANCE) * MALUS); at or below the distance, 1.0, both ways.
// - ai_survey_monthly: the survey blacklist clear of the AI's MonthlyUpdate runs over months and country ids.
//   Unpatched the list is emptied only when id % 12 equals the month; patched, every month.
// - Stacked with ai_war_plan_check (merged build, I2): that feature detours the same routine at its entry. The test
//   detours it with MinHook in the order SMT_Initialize uses (create the hook, write the patch, enable the hook), runs
//   the patched window under the detour, then undoes it in the DLL's order (disable, restore) and finds the reviewed
//   bytes again.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "code_patch.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

constexpr std::uint64_t ai_features = smt::ai_war_distance | smt::ai_survey_monthly;

struct Fixture {
    std::uint64_t feature = 0;
    std::uint32_t size = 0, site = 0, length = 0;
    std::uint8_t original[16]{}, patched[16]{};
    std::vector<unsigned char> code;
};

static std::vector<Fixture> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private AI code patch fixture");
    char magic[8]; std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && std::memcmp(magic, "SMTPAT01", 8) == 0 && std::fread(&count, 4, 1, input) == 1,
          "fixture header");
    std::vector<Fixture> out(count);
    for (auto& f : out) {
        std::uint32_t head[4], externals = 0;
        check(std::fread(head, 4, 4, input) == 4, "patch record header");
        f.feature = static_cast<std::uint64_t>(head[0]) << 32;  // the AI bits are above 2^32: stored shifted down
        f.size = head[1]; f.site = head[2]; f.length = head[3];
        check(f.length > 0 && f.length <= 16 && f.site + f.length <= f.size, "patch site inside its routine");
        check(std::fread(f.original, 1, 16, input) == 16 && std::fread(f.patched, 1, 16, input) == 16 &&
              std::fread(&externals, 4, 1, input) == 1, "patch images");
        f.code.resize(f.size);
        check(std::fread(f.code.data(), 1, f.size, input) == f.size, "patch routine bytes");
        for (std::uint32_t i = 0; i < externals; ++i) {  // not needed: the routine runs at its own RVA
            unsigned char record[20];
            check(std::fread(record, 1, 20, input) == 20, "external record");
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return out;
}

// ---- the fake image -------------------------------------------------------------------------------------------------

struct Image {
    unsigned char* base = nullptr;
    explicit Image(std::size_t size) {
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
        check(base, "reserve the fake image");
    }
    unsigned char* commit(std::uint64_t rva, std::size_t size, DWORD protect) {
        const std::uint64_t first = rva & ~0xfffull, last = (rva + size + 0xfff) & ~0xfffull;
        check(VirtualAlloc(base + first, last - first, MEM_COMMIT, protect) == base + first, "commit fake image pages");
        return base + rva;
    }
};

// Probe windows on 4.6.0: [begin, end) as RVAs, and the RVAs of the defines the window reads (NAI
// WAR_DECLARATION_MALUS_DISTANCE, _MALUS and _MINIMUM_SCORE, from the defines map). The routines' hashes are the
// reviewed ones, checked above, so the windows are the reviewed bytes.
struct WarProbe { std::uint64_t begin, end, distance, malus, minimum; };
const WarProbe war_probes[] = {{P(0xd52040), P(0xd52074), P(0x3341d18), P(0x337ef98), P(0x337efa0)}};
struct SurveyProbe { std::uint64_t begin, end; };
const SurveyProbe survey_probe{P(0xcc1c14), P(0xcc1c3c)};

constexpr std::int64_t one = 100000;  // CFixedPoint 1.0

// War window: rcx = distance, edx = bordering (sil), r8d = r14d; returns r9 (the factor).
using WarRun = std::int64_t (*)(std::int32_t distance, std::int32_t bordering, std::int32_t r14d);
// Survey window: rcx = date object (month at +128h), rdx = frame (country id at +20h), r8 = list (count at +5Ch).
using SurveyRun = void (*)(void* date, void* frame, void* list);

static unsigned char* put(unsigned char* p, std::initializer_list<unsigned char> bytes) {
    for (unsigned char b : bytes) *p++ = b;
    return p;
}
static unsigned char* put64(unsigned char* p, std::uint64_t value) { std::memcpy(p, &value, 8); return p + 8; }

static WarRun war_stub(unsigned char* at, unsigned char* window) {
    unsigned char* p = at;
    p = put(p, {0x55, 0x56, 0x41, 0x56});              // push rbp ; push rsi ; push r14
    p = put(p, {0x89, 0xcd, 0x89, 0xd6, 0x45, 0x89, 0xc6});  // mov ebp,ecx ; mov esi,edx ; mov r14d,r8d
    p = put(p, {0x49, 0xc7, 0xc1, 0x11, 0x11, 0x00, 0x00});  // mov r9,1111h (the window sets it)
    p = put(p, {0x48, 0xb8}); p = put64(p, reinterpret_cast<std::uint64_t>(window));
    p = put(p, {0xff, 0xd0});                          // call rax
    p = put(p, {0x4c, 0x89, 0xc8});                    // mov rax,r9
    put(p, {0x41, 0x5e, 0x5e, 0x5d, 0xc3});            // pop r14 ; pop rsi ; pop rbp ; ret
    return reinterpret_cast<WarRun>(at);
}

static SurveyRun survey_stub(unsigned char* at, unsigned char* window) {
    unsigned char* p = at;
    p = put(p, {0x53, 0x55, 0x56, 0x41, 0x56});        // push rbx ; push rbp ; push rsi ; push r14
    p = put(p, {0x48, 0x89, 0xcb, 0x48, 0x89, 0xd5, 0x4c, 0x89, 0xc6});  // mov rbx,rcx ; mov rbp,rdx ; mov rsi,r8
    p = put(p, {0x48, 0xb8}); p = put64(p, reinterpret_cast<std::uint64_t>(window));
    p = put(p, {0xff, 0xd0});                          // call rax
    put(p, {0x41, 0x5e, 0x5e, 0x5d, 0x5b, 0xc3});      // pop r14 ; pop rsi ; pop rbp ; pop rbx ; ret
    return reinterpret_cast<SurveyRun>(at);
}

// Runs `body` with a `ret` written at `end` (outside every patch site), then puts the byte back.
template <class Body> static void with_ret(unsigned char* end, Body body) {
    const unsigned char saved = *end;
    *end = 0xc3;
    FlushInstructionCache(GetCurrentProcess(), end, 1);
    body();
    *end = saved;
    FlushInstructionCache(GetCurrentProcess(), end, 1);
}

// ---- expectations, independent of the engine bytes ------------------------------------------------------------------

struct WarDefines { std::int32_t distance; std::int64_t malus, minimum; };

static std::int64_t war_expected(std::int32_t d, bool bordering, std::int32_t r14d, const WarDefines& w, bool patched) {
    const std::int32_t jumps = bordering ? r14d : d;
    if (jumps <= w.distance) return one;
    const std::int64_t counted = patched ? static_cast<std::int64_t>(jumps) - w.distance : jumps;
    const std::int64_t factor = one - counted * w.malus;
    return factor > w.minimum ? factor : w.minimum;
}

static int war_grid(WarRun run, unsigned char* image, const WarProbe& probe, bool patched, bool expect_equal = true) {
    int cases = 0, wrong = 0;
    const WarDefines defines[] = {{6, 10000, 10000}, {6, 5000, 0}, {0, 20000, 30000}, {3, 1, 99000}, {10, 33333, 25000},
                                  {-2, 7000, -50000}, {40, 0, 0}};
    for (const auto& w : defines) {
        std::memcpy(image + probe.distance, &w.distance, 4);
        std::memcpy(image + probe.malus, &w.malus, 8);
        std::memcpy(image + probe.minimum, &w.minimum, 8);
        for (std::int32_t d = -3; d <= 60; ++d) {
            for (int bordering = 0; bordering < 2; ++bordering) {
                for (std::int32_t r14d : {0, 1, 9}) {
                    const std::int64_t got = run(d, bordering ? 0x7701 : 0x7700, r14d);  // only sil is tested
                    wrong += got != war_expected(d, bordering, r14d, w, patched);
                    ++cases;
                }
            }
        }
    }
    check(expect_equal ? wrong == 0 : wrong > 0,
          expect_equal ? (patched ? "patched: the malus counts the jumps above the distance"
                                  : "unpatched: the malus counts every jump")
                       : "a wrong patch image is seen in the results");
    return cases;
}

static int survey_grid(SurveyRun run, bool patched, bool expect_equal = true) {
    alignas(16) unsigned char date[0x200]{}, frame[0x100]{}, list[0x100]{};
    int cases = 0, wrong = 0;
    for (std::uint32_t month = 0; month < 14; ++month) {
        for (std::uint32_t id : {0u, 1u, 5u, 11u, 12u, 13u, 23u, 24u, 100u, 4095u, 0x7fffffffu, 0xfffffffeu, 0xffffffffu}) {
            std::memcpy(date + 0x128, &month, 4);
            std::memcpy(frame + 0x20, &id, 4);
            const std::int32_t before = 7;
            std::memcpy(list + 0x5c, &before, 4);
            run(date, frame, list);
            std::int32_t after;
            std::memcpy(&after, list + 0x5c, 4);
            const bool cleared = patched || id % 12 == month;
            wrong += after != (cleared ? 0 : before);
            ++cases;
        }
    }
    check(expect_equal ? wrong == 0 : wrong > 0,
          expect_equal ? (patched ? "patched: the survey blacklist is emptied every month"
                                  : "unpatched: emptied only in the month id % 12")
                       : "a wrong survey patch image is seen in the results");
    return cases;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build, "named build is reviewed");
    check((build->features & ai_features) == ai_features, "named build offers both AI patches");
    std::vector<smt::CodePatch> own;
    for (std::size_t i = 0; i < build->code_patch_count; ++i)
        if (build->code_patches[i].feature & ai_features) own.push_back(build->code_patches[i]);
    check(own.size() == 2 && own[0].feature != own[1].feature, "one reviewed patch per AI feature");
    auto fixtures = read_fixture(argv[2]);
    check(fixtures.size() == own.size(), "one fixture record per reviewed AI patch");

    Image image(0x3400000);
    for (std::size_t i = 0; i < fixtures.size(); ++i) {
        const auto& f = fixtures[i];
        const auto& p = own[i];
        check(f.feature == p.feature && f.size == p.routine.size && f.site == p.site - p.routine.rva && f.length == p.length &&
              !std::memcmp(f.original, p.original, f.length) && !std::memcmp(f.patched, p.patched, f.length),
              "fixture record matches the reviewed patch");
        std::memcpy(image.commit(p.routine.rva, f.size, PAGE_EXECUTE_READWRITE), f.code.data(), f.size);
        char hash[65];
        check(smt::sha256_memory(image.base + p.routine.rva, f.size, hash) && !std::strcmp(hash, p.routine.sha256),
              "routine fingerprint");
    }
    const smt::CodePatch& war = own[0].feature == smt::ai_war_distance ? own[0] : own[1];
    const smt::CodePatch& survey = own[0].feature == smt::ai_survey_monthly ? own[0] : own[1];
    const WarProbe& wp = war_probes[0];
    check(war.routine.rva <= wp.begin && war.site >= wp.begin && war.site + war.length <= wp.end &&
          wp.end < war.routine.rva + war.routine.size, "the war probe window holds the whole patch");
    check(survey.routine.rva <= survey_probe.begin && survey.site >= survey_probe.begin &&
          survey.site + survey.length <= survey_probe.end && survey_probe.end < survey.routine.rva + survey.routine.size,
          "the survey probe window holds the whole patch");
    for (std::uint64_t define : {wp.distance, wp.malus, wp.minimum}) image.commit(define, 8, PAGE_READWRITE);
    unsigned char* stubs = image.commit(0x1000, 0x100, PAGE_EXECUTE_READWRITE);
    WarRun war_run = war_stub(stubs, image.base + wp.begin);
    SurveyRun survey_run = survey_stub(stubs + 0x80, image.base + survey_probe.begin);
    unsigned char* war_end = image.base + wp.end;
    unsigned char* survey_end = image.base + survey_probe.end;

    smt::BuildAdapter local = *build;
    local.code_patches = own.data();
    local.code_patch_count = own.size();
    check(smt::code_patches_match(image.base, local, ai_features), "every routine matches its reviewed bytes");
    int cases = 0, mutations = 0;

    // Unpatched: the engine's own arithmetic.
    with_ret(war_end, [&] { cases += war_grid(war_run, image.base, wp, false); });
    with_ret(survey_end, [&] { cases += survey_grid(survey_run, false); });

    // One feature at a time: the other routine keeps the engine's bytes.
    check(smt::apply_code_patches(image.base, local, smt::ai_war_distance), "war distance patch written");
    with_ret(war_end, [&] { cases += war_grid(war_run, image.base, wp, true); });
    with_ret(survey_end, [&] { cases += survey_grid(survey_run, false); });
    check(smt::apply_code_patches(image.base, local, smt::ai_survey_monthly), "survey patch written");
    with_ret(war_end, [&] { cases += war_grid(war_run, image.base, wp, true); });
    with_ret(survey_end, [&] { cases += survey_grid(survey_run, true); });
    check(!smt::code_patches_match(image.base, local, ai_features), "patched routines no longer read as the reviewed ones");
    check(smt::apply_code_patches(image.base, local, ai_features), "writing again over the after-image is a no-op");

    // Restore: the engine's behaviour again.
    check(smt::apply_code_patches(image.base, local, ai_features, true), "patches restored");
    check(smt::code_patches_match(image.base, local, ai_features), "restored routines match their reviewed bytes");
    with_ret(war_end, [&] { cases += war_grid(war_run, image.base, wp, false); });
    with_ret(survey_end, [&] { cases += survey_grid(survey_run, false); });

    // Stacked with ai_war_plan_check: the score routine detoured at its entry, the distance patch inside it.
    {
        unsigned char* entry = image.base + war.routine.rva;
        check(build->ai_mid_fixes.war_score.rva == war.routine.rva, "ai_war_plan_check detours the routine that holds the patch");
        check(war.site >= war.routine.rva + 16, "the patch lies past the bytes a detour relocates");
        unsigned char prologue[16];
        std::memcpy(prologue, entry, sizeof(prologue));
        // A pass-through detour, `jmp [rip+0]` to the trampoline, as the war score hook ends in the engine's routine.
        unsigned char* detour = stubs + 0xc0;
        static void* trampoline = nullptr;
        check(MH_Initialize() == MH_OK && MH_CreateHook(entry, detour, &trampoline) == MH_OK && trampoline,
              "detour created on the score routine");
        const unsigned char jump[6] = {0xff, 0x25, 0, 0, 0, 0};
        std::memcpy(detour, jump, sizeof(jump));
        std::memcpy(detour + 6, &trampoline, 8);
        check(smt::apply_code_patches(image.base, local, smt::ai_war_distance), "patch written beside the created detour");
        check(MH_EnableHook(entry) == MH_OK && std::memcmp(entry, prologue, sizeof(prologue)) != 0, "detour enabled");
        check(!std::memcmp(image.base + war.site, war.patched, war.length), "the patch survives the detour");
        with_ret(war_end, [&] { cases += war_grid(war_run, image.base, wp, true); });
        check(MH_DisableHook(entry) == MH_OK && !std::memcmp(entry, prologue, sizeof(prologue)), "detour removed");
        check(!std::memcmp(image.base + war.site, war.patched, war.length), "the patch outlives the detour");
        check(smt::apply_code_patches(image.base, local, smt::ai_war_distance, true), "patch restored after the detour");
        check(smt::code_patches_match(image.base, local, ai_features), "stacked and undone: the reviewed bytes again");
        check(MH_RemoveHook(entry) == MH_OK && MH_Uninitialize() == MH_OK, "MinHook released");
        with_ret(war_end, [&] { cases += war_grid(war_run, image.base, wp, false); });
    }

    // Mutation: one changed byte in a routine refuses that feature.
    for (const auto* p : {&war, &survey}) {
        image.base[p->routine.rva + p->routine.size / 3] ^= 0x10;
        check(!smt::code_patches_match(image.base, local, p->feature), "a modified routine is refused");
        image.base[p->routine.rva + p->routine.size / 3] ^= 0x10;
        ++mutations;
    }
    // Mutation: a requested AI feature with no patch on the build is refused.
    {
        smt::BuildAdapter none = local;
        std::vector<smt::CodePatch> only = {war};
        none.code_patches = only.data();
        none.code_patch_count = 1;
        check(!smt::code_patches_match(image.base, none, smt::ai_survey_monthly), "a patch feature without a patch is refused");
        ++mutations;
    }
    // Mutation: wrong patch images are visible in the engine's results (each written by the production writer).
    auto wrong_image = [&](const smt::CodePatch& base_patch, auto edit, auto run_check) {
        smt::CodePatch bad = base_patch;
        edit(bad);
        check(std::memcmp(bad.patched, base_patch.patched, bad.length) != 0, "the mutation changes the image");
        smt::BuildAdapter one_patch = local;
        one_patch.code_patches = &bad;
        one_patch.code_patch_count = 1;
        check(smt::apply_code_patches(image.base, one_patch, bad.feature), "mutated patch written");
        run_check();
        check(smt::apply_code_patches(image.base, one_patch, bad.feature, true), "mutated patch restored");
        check(smt::code_patches_match(image.base, local, ai_features), "routines intact after the mutation");
        ++mutations;
    };
    // The skip lands on the clamp's `mov r9,[MIN]` instead of after it: the minimum where 1.0 is due.
    wrong_image(war, [](smt::CodePatch& p) { p.patched[9] -= 14; },
                [&] { with_ret(war_end, [&] { war_grid(war_run, image.base, wp, true, false); }); });
    // `cmp` instead of `sub`: every jump counted again (the engine's result, not the fix).
    wrong_image(war, [](smt::CodePatch& p) { p.patched[2] = 0x3b; },
                [&] { with_ret(war_end, [&] { war_grid(war_run, image.base, wp, true, false); }); });
    // The distance operand points 4 bytes off (the next define): a wrong subtraction.
    wrong_image(war, [](smt::CodePatch& p) { std::int32_t d; std::memcpy(&d, p.patched + 4, 4); d += 4; std::memcpy(p.patched + 4, &d, 4); },
                [&] { with_ret(war_end, [&] { war_grid(war_run, image.base, wp, true, false); }); });
    // The survey branch inverted instead of removed.
    wrong_image(survey, [](smt::CodePatch& p) { p.patched[0] = 0x74; p.patched[1] = 0x04; },
                [&] { with_ret(survey_end, [&] { survey_grid(survey_run, true, false); }); });

    std::printf("ai code patches: %d engine runs, %d mutations caught\n", cases, mutations);
    return 0;
}
