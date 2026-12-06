#pragma once
#include "smt_api.hpp"
#include <cstddef>
#include <cstdint>

// The start-up failure report. When SMT_Initialize gives up (a hook error, code that differs from the reviewed bytes),
// stellaris_mt.log says which feature, which hook or patch, where and why, before the loader writes its status line.
//
// Two halves meet here:
//   - where the start fails, the code that failed notes what it was doing, the engine address and the reason
//     (note_start_failure): MinHook's create and enable calls (extension.cpp), a mid-routine hook (mid_hook.cpp), a
//     redirected call (call_redirect.cpp), a code or live patch (code_patch.cpp), a reviewed routine whose bytes
//     differ (build_guard.cpp). Each note replaces the one before, so the report shows the last thing that failed;
//   - where the start returns a failure, it reports once (report_start_failure): the status, the source line that gave
//     up, the last note, the address as module and offset, and the features whose reviewed code holds that address,
//     from the spans the manifests give each build (adapters/build_adapters.generated.hpp, feature_spans), of the
//     requested features first.
// The all-or-nothing unwind is untouched: the report only reads what was noted.
namespace smt {
// One range of the executable that a manifest section reviews or writes: a routine, or a patched site. `owner` is the
// feature (or, for a section several features share, the section) and `first`/`second` its feature bits, 0 when the
// section is not one feature.
struct FeatureSpan {
    std::uint32_t rva = 0, size = 0;
    const char* owner = nullptr;
    std::uint64_t first = 0, second = 0;
};
struct BuildSpans { const char* build_id; const FeatureSpan* spans; std::size_t count; };

// Arms the report for one start: the image it works on (its base and size), the build's spans, the features the start
// was asked for, and where the lines go. Clears the last note.
void begin_start_report(const unsigned char* base, std::size_t image_size, const char* build_id, FeatureSet requested,
                        void (*sink)(const char* line)) noexcept;
// Notes what failed: what the code was doing ("hook", "mid-routine hook", "call redirect", "live patch", ...), the
// address (null when none) and why. Safe to call when no start is armed (it then only keeps the note).
void note_start_failure(const char* what, const void* address, const char* reason) noexcept;
// Reports the start's failure once: the status's name, the source line, the last note and the features at its address.
// Returns `status`, so a failing return reads `return report_start_failure(status, __LINE__)`.
std::uint32_t report_start_failure(std::uint32_t status, int source_line) noexcept;

// For the report and the tests: the features whose spans hold `rva` on `build_id`, the requested ones first, joined
// by ", " into `out`. Returns how many it named.
std::size_t features_at(const char* build_id, std::uint32_t rva, FeatureSet requested, char* out, std::size_t size) noexcept;
// The status's name as the loader prints it ("hook error", "modified code", ...).
const char* start_status_name(std::uint32_t status) noexcept;
// For tests: the report's last line, empty when none was written since begin_start_report.
const char* last_start_report() noexcept;

// The start's last failure note, for the start report (SMT_LocateReport, locate_report.hpp): what failed, its offset
// in the image (0 when it lies outside), why, and the features whose own spans hold that offset (none when only a
// section several features share holds it). False when nothing was noted since begin_start_report.
struct StartNote {
    char what[48]{};
    std::uint32_t rva = 0;
    char reason[200]{};
    FeatureSet features{};
};
bool last_start_note(StartNote& out) noexcept;
// The build and the features the last armed start was asked for (begin_start_report). False when no start got that far
// (it was refused before its build was known to offer the features).
bool start_report_armed(const char*& build_id, FeatureSet& requested) noexcept;
}
