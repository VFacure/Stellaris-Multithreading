#include "start_report.hpp"
#include "adapters/feature_spans.generated.hpp"
#include "build_guard.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>

namespace smt {
namespace {
// The start runs on one thread (the loader's WinMain detour, the injector's thread, or the start test's); notes from
// any other thread are dropped, so this state is the start thread's alone.
struct Note {
    bool set = false;
    char what[48]{};
    const void* address = nullptr;
    char reason[200]{};
};
Note last{};
DWORD start_thread = 0;
const unsigned char* image = nullptr;
std::size_t image_bytes = 0;
const char* build = nullptr;
FeatureSet asked{};
void (*sink)(const char*) = nullptr;
bool reported = false;
char report[1400]{};

void copy(char* to, std::size_t size, const char* from) noexcept { std::snprintf(to, size, "%s", from ? from : ""); }

// The address as an offset in the image the start works on (stellaris.exe), else as it is.
void place(const void* address, char* to, std::size_t size) noexcept {
    if (!address) { copy(to, size, "no address"); return; }
    const auto at = reinterpret_cast<std::uintptr_t>(address);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    if (image && at >= base && at - base < image_bytes)
        std::snprintf(to, size, "stellaris.exe+%#llx", static_cast<unsigned long long>(at - base));
    else
        std::snprintf(to, size, "%#llx", static_cast<unsigned long long>(at));
}
}

const char* start_status_name(std::uint32_t status) noexcept {
    // The loader's names (loader/winmm_proxy.cpp, status_name), so the two lines read alike.
    switch (status) {
    case ok: return "ok";
    case invalid_config: return "invalid settings";
    case unsupported_build: return "unsupported game build";
    case modified_code: return "game code differs from the reviewed build";
    case hook_error: return "hook error";
    case already_initialized: return "already started";
    case system_error: return "system error";
    case unavailable_feature: return "a chosen feature is not available on this build";
    case multiplayer_session: return "multiplayer session";
    case runtime_not_started: return "the game's C runtime has not started";
    case incomplete_feature_set: return "a requested feature could not start, so none started";
    default: return "unknown status";
    }
}

void begin_start_report(const unsigned char* base, std::size_t image_size, const char* build_id, FeatureSet requested,
                        void (*lines)(const char*)) noexcept {
    last = Note{};
    start_thread = GetCurrentThreadId();
    image = base;
    image_bytes = image_size;
    build = build_id;
    asked = requested;
    sink = lines;
    reported = false;
    report[0] = '\0';
    // The checks and writes outside this file (build_guard.hpp) note through this pointer.
    failure_note = &note_start_failure;
}

void note_start_failure(const char* what, const void* address, const char* reason) noexcept {
    if (start_thread && GetCurrentThreadId() != start_thread) return;
    last.set = true;
    copy(last.what, sizeof last.what, what);
    last.address = address;
    copy(last.reason, sizeof last.reason, reason);
}

std::size_t features_at(const char* build_id, std::uint32_t rva, FeatureSet requested, char* out, std::size_t size) noexcept {
    if (size) out[0] = '\0';
    if (!build_id) return 0;
    const BuildSpans* spans = nullptr;
    for (const BuildSpans& b : feature_spans)
        if (std::strcmp(b.build_id, build_id) == 0) spans = &b;
    if (!spans) return 0;
    // Two passes: the requested features first, then the sections that are not one feature (several share them). A
    // feature that was not requested wrote nothing, so it is left out. Each owner once.
    const char* named[24];
    std::size_t count = 0, at = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < spans->count && count < 24; ++i) {
            const FeatureSpan& s = spans->spans[i];
            if (rva < s.rva || rva - s.rva >= s.size) continue;
            const bool feature = s.first || s.second;
            const bool wanted = (s.first & requested.first) || (s.second & requested.second);
            if (pass == 0 ? !wanted : feature) continue;
            bool seen = false;
            for (std::size_t k = 0; k < count; ++k) seen = seen || std::strcmp(named[k], s.owner) == 0;
            if (seen) continue;
            named[count++] = s.owner;
            if (at < size) {
                const int n = std::snprintf(out + at, size - at, "%s%s", at ? ", " : "", s.owner);
                if (n > 0) at += static_cast<std::size_t>(n);
            }
        }
    }
    return count;
}

std::uint32_t report_start_failure(std::uint32_t status, int source_line) noexcept {
    if (reported) return status;
    reported = true;
    char where[160];
    place(last.set ? last.address : nullptr, where, sizeof where);
    char owners[600] = "";
    std::size_t named = 0;
    const auto at = reinterpret_cast<std::uintptr_t>(last.address);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    if (last.set && last.address && image && at >= base && at - base < image_bytes)
        named = features_at(build, static_cast<std::uint32_t>(at - base), asked, owners, sizeof owners);
    if (last.set)
        std::snprintf(report, sizeof report, "start-up failed (%s) at extension.cpp line %d: %s at %s%s%s%s: %s",
                      start_status_name(status), source_line, last.what, where, named ? " (" : "", owners, named ? ")" : "",
                      last.reason);
    else
        std::snprintf(report, sizeof report,
                      "start-up failed (%s) at extension.cpp line %d: no hook, patch or code check noted a failure before it",
                      start_status_name(status), source_line);
    if (sink) sink(report);
    return status;
}

const char* last_start_report() noexcept { return report; }

bool start_report_armed(const char*& build_id, FeatureSet& requested) noexcept {
    build_id = build;
    requested = asked;
    return build != nullptr;
}

bool last_start_note(StartNote& out) noexcept {
    out = StartNote{};
    if (!last.set) return false;
    copy(out.what, sizeof out.what, last.what);
    copy(out.reason, sizeof out.reason, last.reason);
    const auto at = reinterpret_cast<std::uintptr_t>(last.address);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    if (!last.address || !image || at < base || at - base >= image_bytes) return true;
    out.rva = static_cast<std::uint32_t>(at - base);
    for (const BuildSpans& b : feature_spans) {
        if (!build || std::strcmp(b.build_id, build) != 0) continue;
        for (std::size_t i = 0; i < b.count; ++i) {
            const FeatureSpan& s = b.spans[i];
            if (out.rva >= s.rva && out.rva - s.rva < s.size) out.features |= FeatureSet{s.first, s.second};
        }
    }
    return true;
}
}
