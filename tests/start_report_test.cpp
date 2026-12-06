// The start-up failure report (src/start_report.hpp): what a failed start writes to stellaris_mt.log before the loader's
// status line. Over a fake image (an executable page standing for stellaris.exe) it fails unless:
//   - a failed code check (build_guard's expected_code) notes itself through the report's pointer, and the report's one
//     line names the status as the loader does, the source line, what failed, the address as stellaris.exe+offset and
//     the reason;
//   - the features at an address come from the build's generated spans: on 4.6.1 the strike craft body holds
//     strike_angle_wrap's site and one of isqrt_exact's, so the line names both when both were requested and neither
//     feature that was not (sections several features share are always named);
//   - each note replaces the one before, a start reports once, and a note from another thread is dropped;
//   - with nothing noted the line still names the status and the source line.
// Usage: start_report_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "start_report.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
static std::vector<std::string> lines;
static void sink(const char* line) noexcept { lines.emplace_back(line); }
static bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

int main() {
    // A page of "code" standing for the image, executable as expected_code requires.
    constexpr std::size_t image_size = 0x10000;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr, "a fake image");
    std::memset(image, 0xcc, image_size);
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READ, &old) != 0, "the fake image is executable");

    const smt::FeatureSet both{0, smt::bit(smt::Feature2::strike_angle_wrap) | smt::bit(smt::Feature2::isqrt_exact)};
    const smt::FeatureSet angle_only{0, smt::bit(smt::Feature2::strike_angle_wrap)};

    // 1. A failing code check, through build_guard's pointer, named by the report.
    check(smt::failure_note == nullptr, "nothing notes before a start is armed");
    smt::begin_start_report(image, image_size, "4_6_1_9b78ebc2", both, &sink);
    check(smt::failure_note != nullptr, "the report arms build_guard's note");
    check(!smt::expected_code(image + 0x1200, 0x40, "00"), "a wrong digest fails the check");
    check(smt::report_start_failure(smt::modified_code, 1234) == smt::modified_code, "the report returns the status");
    check(lines.size() == 1, "one line for one failure");
    const std::string& line = lines[0];
    check(has(line, "start-up failed (game code differs from the reviewed build)"), "the status as the loader names it");
    check(has(line, "extension.cpp line 1234"), "the source line");
    check(has(line, "reviewed code at stellaris.exe+0x1200"), "what failed and where, as an offset in the image");
    check(has(line, "its bytes differ from the reviewed ones"), "why");
    check(smt::report_start_failure(smt::hook_error, 99) == smt::hook_error && lines.size() == 1, "a start reports once");

    // 2. The features at an address, from the generated spans of 4.6.1.
    char names[600];
    const std::size_t at_site = smt::features_at("4_6_1_9b78ebc2", 0x91b388, both, names, sizeof names);
    check(at_site == 2 && has(names, "strike_angle_wrap") && has(names, "isqrt_exact"),
          "the strike craft body's angle wrap site names both features that write into that body");
    check(smt::features_at("4_6_1_9b78ebc2", 0x91b388, angle_only, names, sizeof names) == 1 &&
              std::strcmp(names, "strike_angle_wrap") == 0, "a feature that was not requested is not named");
    check(smt::features_at("4_6_1_9b78ebc2", 0x10, both, names, sizeof names) == 0 && names[0] == '\0',
          "an address no section reviews names nothing");
    check(smt::features_at("no_such_build", 0x91b388, both, names, sizeof names) == 0, "an unknown build names nothing");
    const smt::FeatureSet everything{smt::all_features, smt::all_features2};
    check(smt::features_at("4_6_0_6b23d65a", 0x2eea90, everything, names, sizeof names) >= 3 &&
              has(names, "combat_skip_empty") && has(names, "micro_prefetch"),
          "the micro update on 4.6.0 names the features that review it");

    // 3. An address inside a reviewed span, with the last note winning and other threads' notes dropped.
    lines.clear();
    smt::begin_start_report(image, image_size, "4_6_1_9b78ebc2", both, &sink);
    smt::note_start_failure("hook", image + 0x500, "an earlier failure");
    smt::note_start_failure("live patch", image + 0x91b388 % image_size, "the last failure");
    std::thread([&] { smt::note_start_failure("hook", image + 0x20, "from another thread"); }).join();
    smt::report_start_failure(smt::hook_error, 1784);
    check(lines.size() == 1 && has(lines[0], "start-up failed (hook error) at extension.cpp line 1784: live patch at "),
          "the last note of the start thread is reported");
    check(has(lines[0], "the last failure") && !has(lines[0], "earlier") && !has(lines[0], "another thread"),
          "earlier notes and other threads' notes are not");

    // 4. The image's own offsets name features: a fake image as large as 4.6.1's, the site inside it.
    lines.clear();
    const std::size_t big = 0x1000000;
    auto* wide = static_cast<unsigned char*>(VirtualAlloc(nullptr, big, MEM_RESERVE, PAGE_NOACCESS));
    check(wide != nullptr, "a reserved image of 16 MB");
    smt::begin_start_report(wide, big, "4_6_1_9b78ebc2", both, &sink);
    smt::note_start_failure("live patch", wide + 0x91b388, "the site holds neither its reviewed bytes nor the patch");
    smt::report_start_failure(smt::hook_error, 1784);
    check(lines.size() == 1 && has(lines[0], "live patch at stellaris.exe+0x91b388 (") &&
              has(lines[0], "strike_angle_wrap") && has(lines[0], "isqrt_exact") &&
              has(lines[0], "): the site holds neither"),
          "the line names the features whose reviewed code holds the address");

    // 5. Nothing noted.
    lines.clear();
    smt::begin_start_report(image, image_size, "4_6_1_9b78ebc2", both, &sink);
    smt::report_start_failure(smt::hook_error, 7);
    check(lines.size() == 1 && has(lines[0], "start-up failed (hook error) at extension.cpp line 7: no hook, patch or code "
                                             "check noted a failure before it"), "a failure nothing noted still names its line");
    check(std::strcmp(smt::last_start_report(), lines[0].c_str()) == 0, "the last line is kept for the tests");

    std::printf("start_report_test: a failed start's line names the status, the source line, what failed, its address in "
                "the image, the reason and the requested features whose reviewed code holds it (4.6.1's strike craft body: "
                "strike_angle_wrap and isqrt_exact); one line a start, the start thread's last note\n");
    return 0;
}
