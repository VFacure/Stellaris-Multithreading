// Feature save_fast_format: the engine's sprintf and snprintf thunks, extracted from the installed executable, are
// loaded twice: one copy left alone, one behind the production hooks (installed with MinHook on the relocated
// entries, as in the game). Both end in this process's C runtime, which stands in for the engine's. Every call is
// made on both copies and must leave the same bytes in the whole buffer and return the same value: the fast formats
// over a grid of values, counts and widths, and formats the hooks do not write themselves.
// Then the fast formats are shown to reach the runtime zero times, the others once, and a runtime that formats one
// of them differently is shown to keep that format for itself.
// Usage: save_format_test.exe <build-id> <save_format.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
#include "save_format.hpp"
#include "smt_api.hpp"
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// ---- the runtime both copies end in ----------------------------------------------------------------------------------
static std::uint64_t option_word = 0;
static std::uint64_t* fake_options() { return &option_word; }
static volatile long runtime_calls = 0;
// A runtime that writes "%u" in hexadecimal: the comparison at configuration must notice.
static volatile bool odd_unsigned = false;
// The option word and count of the last call, and a format this runtime fails on with a result other than -1.
constexpr std::uint64_t not_called = ~0ull;
static std::uint64_t last_options = not_called;
static std::size_t last_count = 0;
static int fake_runtime(std::uint64_t options, char* buffer, std::size_t count, const char* format, void* locale, va_list arguments) {
    InterlockedIncrement(&runtime_calls);
    last_options = options;
    last_count = count;
    if (!std::strcmp(format, "fails")) return -7;
    if (odd_unsigned && !std::strcmp(format, "%u")) format = "%x";
    return __stdio_common_vsprintf(options, buffer, count, format, static_cast<_locale_t>(locale), arguments);
}

// ---- the fixture: sprintf thunk, snprintf thunk, vsnprintf --------------------------------------------------------------
enum Name { sprintf_thunk, snprintf_thunk, vsnprintf_routine, routine_count };
struct Extracted { std::uint64_t rva = 0; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
static Extracted routines[routine_count];
struct Copy { relocated::Routine space[routine_count]; unsigned char* entry[routine_count] = {}; };

static void load_copy(Copy& copy, const smt::SaveFormatLayout& layout) {
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < routine_count; ++i) {
            if (pass) {
                copy.space[i].bind(layout.options_getter.rva, reinterpret_cast<const void*>(&fake_options));
                copy.space[i].bind(layout.runtime.rva, reinterpret_cast<const void*>(&fake_runtime));
                copy.space[i].bind(routines[vsnprintf_routine].rva, copy.entry[vsnprintf_routine]);
            }
            copy.entry[i] = copy.space[i].load(routines[i].code.data(), routines[i].code.size(), routines[i].rva, routines[i].externals);
        }
}

using Sprintf = int (*)(char*, const char*, ...);
using Snprintf = int (*)(char*, std::size_t, const char*, ...);
static Sprintf plain_sprintf, hooked_sprintf;
static Snprintf plain_snprintf, hooked_snprintf;
static long calls_made = 0;
constexpr std::size_t room = 192;

template <class... Arguments> static void same_sprintf(const char* format, Arguments... arguments) {
    unsigned char a[room], b[room];
    std::memset(a, 0xaa, room); std::memset(b, 0xaa, room);
    const int plain = plain_sprintf(reinterpret_cast<char*>(a), format, arguments...);
    const std::uint64_t plain_options = last_options;
    const std::size_t plain_count = last_count;
    last_options = not_called;
    const int hooked = hooked_sprintf(reinterpret_cast<char*>(b), format, arguments...);
    ++calls_made;
    // When the hook asks the runtime, it asks with the thunk's own option word and count.
    check(last_options == not_called || (last_options == plain_options && last_count == plain_count), "sprintf: the runtime is asked as the thunk asks it");
    if (plain != hooked || std::memcmp(a, b, room)) {
        std::fprintf(stderr, "FAIL: sprintf \"%s\" differs behind the hook: %d \"%.60s\" against %d \"%.60s\"\n", format, plain, a, hooked, b);
        std::exit(1);
    }
}
template <class... Arguments> static void same_snprintf(std::size_t count, const char* format, Arguments... arguments) {
    unsigned char a[room], b[room];
    std::memset(a, 0xaa, room); std::memset(b, 0xaa, room);
    const int plain = plain_snprintf(reinterpret_cast<char*>(a), count, format, arguments...);
    const std::uint64_t plain_options = last_options;
    const std::size_t plain_count = last_count;
    last_options = not_called;
    const int hooked = hooked_snprintf(reinterpret_cast<char*>(b), count, format, arguments...);
    ++calls_made;
    check(last_options == not_called || (last_options == plain_options && last_count == plain_count), "snprintf: the runtime is asked as the thunk asks it");
    if (plain != hooked || std::memcmp(a, b, room)) {
        std::fprintf(stderr, "FAIL: snprintf \"%s\" count %zu differs behind the hook: %d against %d\n", format, count, plain, hooked);
        std::exit(1);
    }
}

static const long long longs[] = {0, 1, -1, 5, 9, 10, -10, 42, 99999, 100000, -100000, 123456789, -987654321, 2147483647LL,
                                  -2147483648LL, 4294967295LL, 4294967296LL, 9007199254740993LL, 9223372036854775807LL,
                                  -9223372036854775807LL - 1};
static const int ints[] = {0, 1, -1, 9, 10, 99, 100, 9999, 10000, 12345, -12345, 99999, 100000, -100000, 2147483647, -2147483647 - 1};

static void compare_everything() {
    const std::string long_sign(40, 's');  // longer than the hooks take: the runtime's
    same_sprintf("fails");                   // a runtime failure: both thunks answer -1 whatever the negative result
    same_snprintf(8, "fails");
    for (int value : ints) {
        same_sprintf("%d", value);
        same_sprintf("%u", static_cast<unsigned>(value));
        for (std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{5}, std::size_t{11}, std::size_t{12}, std::size_t{64}})
            same_snprintf(count, "%d", value);
        // Formats the hooks leave alone.
        same_sprintf("%02x", value & 0xff);
        same_sprintf("%hd", value);
        same_sprintf("Item %d", value);
        same_sprintf("%.3f", value / 7.0);
        same_snprintf(64, "%s %d", "name", value);
        same_snprintf(6, "%d-%02d-%02d", 2200 + value % 100, 1 + value % 12, 1 + value % 28);
    }
    for (long long value : longs) {
        same_sprintf("%lld", value);
        same_sprintf("%llu", static_cast<unsigned long long>(value));
        same_sprintf("%s", value & 1 ? "yes" : "no");
        for (std::size_t count : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{19}, std::size_t{20}, std::size_t{21}, std::size_t{22}, std::size_t{64}}) {
            same_snprintf(count, "%lld", value);
            same_snprintf(count, "-%lld", value);
            same_snprintf(count, "%llu", static_cast<unsigned long long>(value));
        }
        for (int width : {-30, -3, -1, 0, 1, 2, 5, 9, 10, 19, 20, 21, 30, 40, 41, 60})
            for (std::size_t count : {std::size_t{0}, std::size_t{7}, std::size_t{32}, std::size_t{64}})
                same_snprintf(count, "%0*lld", width, value);
        for (const char* sign : {"", "-", "+", "a b", long_sign.c_str()})
            for (int fraction : ints)
                for (std::size_t count : {std::size_t{0}, std::size_t{4}, std::size_t{0x20}, std::size_t{120}})
                    same_snprintf(count, "%s%lld.%0.5d", sign, value, fraction);
    }
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::save_fast_format), "named build offers the fast save formats");
    const auto& layout = build->save_format;
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSVF01", 8) && std::fread(&count, 4, 1, input) == 1 &&
          count == routine_count, "fixture header");
    for (auto& r : routines) {
        std::uint32_t size = 0, externals = 0;
        check(std::fread(&r.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && std::fread(&externals, 4, 1, input) == 1 &&
              size > 0 && size < 0x1000, "routine header");
        r.code.resize(size);
        check(std::fread(r.code.data(), 1, size, input) == size, "routine bytes");
        for (std::uint32_t i = 0; i < externals; ++i) {
            relocated::External e{};
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
            r.externals.push_back(e);
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* reviewed[routine_count] = {&layout.sprintf_thunk, &layout.snprintf_thunk, &layout.vsnprintf};
    for (int i = 0; i < routine_count; ++i)
        check(routines[i].rva == reviewed[i]->rva && smt::routine_matches(*reviewed[i], routines[i].code.data(), routines[i].code.size()),
              "fixture routines are the build's");

    // Fingerprints through the production check: the three fixture routines stand in for all five.
    constexpr std::size_t slot = 0x200;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image, "image");
    smt::BuildAdapter local = *build;
    auto& placed = local.save_format;
    smt::Routine* five[] = {&placed.sprintf_thunk, &placed.snprintf_thunk, &placed.vsnprintf, &placed.options_getter, &placed.runtime};
    for (int i = 0; i < 5; ++i) {
        const int source = i % routine_count;
        std::memcpy(image + i * slot, routines[source].code.data(), routines[source].code.size());
        *five[i] = *reviewed[source];
        five[i]->rva = i * slot;
    }
    check(smt::save_format_routines_match(image, local), "reviewed bytes are accepted");
    int refused = 0;
    for (int i = 0; i < 5; ++i) {
        image[i * slot + 3] ^= 1;
        check(!smt::save_format_routines_match(image, local), "a modified routine is refused"); ++refused;
        image[i * slot + 3] ^= 1;
        const std::size_t size = five[i]->size;
        five[i]->size = 0;
        check(!smt::save_format_routines_match(image, local), "a missing routine is refused"); ++refused;
        five[i]->size = size;
    }
    for (std::uint64_t* option : {&placed.sprintf_option, &placed.snprintf_option}) {
        const std::uint64_t kept = *option;
        *option = 0;
        check(!smt::save_format_routines_match(image, local), "a layout without an option is refused"); ++refused;
        *option = kept;
    }
    check(smt::save_format_routines_match(image, local), "the image matches again");
    VirtualFree(image, 0, MEM_RELEASE);

    static Copy plain, hooked;
    load_copy(plain, layout);
    load_copy(hooked, layout);
    plain_sprintf = reinterpret_cast<Sprintf>(plain.entry[sprintf_thunk]);
    plain_snprintf = reinterpret_cast<Snprintf>(plain.entry[snprintf_thunk]);
    hooked_sprintf = reinterpret_cast<Sprintf>(hooked.entry[sprintf_thunk]);
    hooked_snprintf = reinterpret_cast<Snprintf>(hooked.entry[snprintf_thunk]);

    // The production code names the runtime and the options getter by base + rva.
    const auto* base = reinterpret_cast<const unsigned char*>(&fake_runtime);
    const auto from_base = [base](const void* address) { return reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(base); };
    smt::SaveFormatLayout bound = layout;
    bound.runtime.rva = 0;
    bound.options_getter.rva = from_base(reinterpret_cast<const void*>(&fake_options));
    check(MH_Initialize() == MH_OK, "MinHook");
    std::vector<unsigned char> before[2] = {{hooked.entry[sprintf_thunk], hooked.entry[sprintf_thunk] + routines[sprintf_thunk].code.size()},
                                            {hooked.entry[snprintf_thunk], hooked.entry[snprintf_thunk] + routines[snprintf_thunk].code.size()}};
    check(MH_CreateHook(hooked.entry[sprintf_thunk], reinterpret_cast<void*>(&smt::sprintf_entry), nullptr) == MH_OK &&
          MH_CreateHook(hooked.entry[snprintf_thunk], reinterpret_cast<void*>(&smt::snprintf_entry), nullptr) == MH_OK, "production detours created");

    // 1. A runtime that formats "%u" differently keeps that format; the other six are in use.
    odd_unsigned = true;
    check(smt::configure_save_format(base, bound) == smt::save_format_count - 1, "one format differs from the odd runtime");
    for (int i = 0; i < smt::save_format_count; ++i)
        check(smt::save_format_in_use(i) == (std::strcmp(smt::save_format_text(i), "%u") != 0), "only the differing format is left to the runtime");
    check(MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "hooks enabled");
    compare_everything();   // "%u" reads as hexadecimal on both copies: the hook sent it to the runtime
    const long with_odd_runtime = calls_made;

    // 2. The usual runtime: all seven formats in use, everything identical.
    odd_unsigned = false;
    check(smt::configure_save_format(base, bound) == smt::save_format_count, "every fast format matches the runtime");
    calls_made = 0;
    compare_everything();

    // 3. The fast formats reach the runtime zero times, anything else once.
    char text[64];
    runtime_calls = 0;
    check(hooked_sprintf(text, "%d", -17) == 3 && !std::strcmp(text, "-17") && hooked_sprintf(text, "%u", 4000000000u) == 10 &&
          !std::strcmp(text, "4000000000") && hooked_sprintf(text, "%lld", -5000000000LL) == 11 && !std::strcmp(text, "-5000000000") &&
          hooked_sprintf(text, "%llu", 18446744073709551615ULL) == 20 && !std::strcmp(text, "18446744073709551615") &&
          hooked_snprintf(text, 0x20, "%s%lld.%0.5d", "-", 12LL, 340) == 9 && !std::strcmp(text, "-12.00340") &&
          hooked_snprintf(text, 64, "%0*lld", 6, -42LL) == 6 && !std::strcmp(text, "-00042") &&
          hooked_snprintf(text, 64, "-%lld", 7LL) == 2 && !std::strcmp(text, "-7") &&
          hooked_snprintf(text, 4, "%lld", 123456LL) == 6 && !std::strcmp(text, "123"), "the fast formats write the expected text");
    check(runtime_calls == 0, "the fast formats do not reach the runtime");
    int expected = 0;
    const auto runtime_only = [&](const char* why) { ++expected; check(runtime_calls == expected, why); };
    hooked_sprintf(text, "%x", 255); runtime_only("another format is the runtime's");
    hooked_sprintf(text, "%d ", 1); runtime_only("a format that only starts like a fast one is the runtime's");
    hooked_snprintf(text, 64, "%0*lld", -4, 5LL); runtime_only("a negative width is the runtime's");
    hooked_snprintf(text, 64, "%0*lld", 41, 5LL); runtime_only("a width past the hook's limit is the runtime's");
    hooked_snprintf(text, 64, "%s%lld.%0.5d", "a_sign_longer_than_thirty_two_characters", 1LL, 2); runtime_only("a long sign string is the runtime's");
    hooked_snprintf(nullptr, 0, "%.1f", 1.5); runtime_only("a length query of another format is the runtime's");
    check(hooked_snprintf(nullptr, 0, "%lld", 123456LL) == 6 && runtime_calls == expected, "a length query of a fast format needs no runtime");

    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    check(!std::memcmp(before[0].data(), hooked.entry[sprintf_thunk], before[0].size()) &&
          !std::memcmp(before[1].data(), hooked.entry[snprintf_thunk], before[1].size()), "both thunks are restored byte for byte");
    std::printf("save_format_test: %ld calls identical on the engine's thunks plain and hooked (and %ld more with a runtime that "
                "formats %%u differently); %d fast formats reach no runtime; %d runtime-only cases; %d fingerprint refusals\n",
                calls_made, with_odd_runtime, smt::save_format_count, expected, refused);
    return 0;
}
