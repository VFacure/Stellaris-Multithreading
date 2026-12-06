#include "locate_report.hpp"
#include "feature_names.hpp"
#include <cstdio>
#include <cstring>

namespace smt {
namespace {
void copy(char* to, std::size_t size, const char* from) noexcept { std::snprintf(to, size, "%s", from ? from : ""); }

// A reason that does not fit its field is cut at the last word that fits, and ends in "...", never mid-word.
void copy_reason(char* to, std::size_t size, const char* from) noexcept {
    if (!from) from = "";
    const std::size_t length = std::strlen(from);
    if (length < size) { std::memcpy(to, from, length + 1); return; }
    std::size_t cut = size - 4;  // room for "..." and the terminator
    while (cut > 0 && from[cut] != ' ') --cut;
    while (cut > 0 && (from[cut - 1] == ' ' || from[cut - 1] == ',' || from[cut - 1] == ';' || from[cut - 1] == '(')) --cut;
    if (cut == 0) cut = size - 4;  // one long word: cut it where it must be
    std::memcpy(to, from, cut);
    std::memcpy(to + cut, "...", 4);
}

// The kind of failure a start's status names, for the rows at its failure note.
LocateKind kind_of(std::uint32_t status) noexcept {
    switch (status) {
    case modified_code: return LocateKind::bytes_differ;
    case hook_error: return LocateKind::hook_failed;
    default: return LocateKind::none;
    }
}
}

void fill_locate_report(StartReport& report, const StartRecord& record, const char* exe_sha256) noexcept {
    // Cleared in place: a StartReport{} temporary would put 30 KB on the caller's stack.
    const std::uint32_t magic = report.magic, size = report.size;
    std::memset(static_cast<void*>(&report), 0, sizeof report);
    report.magic = magic;
    report.size = size;
    report.status = record.status;
    report.known_build = record.build ? 1 : 0;
    copy(report.build, sizeof report.build, record.build ? record.build->id : "unknown");
    copy(report.game_label, sizeof report.game_label, record.build ? record.build->game_label : "");
    copy(report.exe_sha256, sizeof report.exe_sha256, exe_sha256);

    // The locator's rows, when it ran: its list and its verdicts, injected only when the start succeeded and the feature
    // runs.
    if (record.located && record.located_rows) {
        bool all_injected = true;
        for (std::uint32_t i = 0; i < record.located_rows && report.rows < start_report_rows; ++i) {
            FeatureLocation& row = report.row[report.rows++];
            row = record.located[i];
            const bool found = row.how == LocateHow::manifest || row.how == LocateHow::self_located ||
                               row.how == LocateHow::self_located_normalised;
            const FeatureSet bits{row.first, row.second};
            // A row with no bits (the multiplayer flag's guard) runs with the start itself.
            row.injected = (found && record.status == ok && (!bits || (bits & record.active))) ? 1 : 0;
            all_injected = all_injected && row.injected;
        }
        report.on = (record.status == ok && report.rows && all_injected) ? 1 : 0;
        return;
    }

    // A build no release covers (an unknown hash, or a known build without a stable set) lists the release's features.
    const bool uncovered = record.status == unsupported_build;
    const FeatureSet listed = record.considered ? record.considered : release_feature_set();
    const FeatureSet unoffered = record.build ? unavailable_features(*record.build, listed) : FeatureSet{};
    bool all_injected = true;
    for (const FeatureName& feature : feature_names) {
        if (!(feature.bit & listed) || report.rows >= start_report_rows) continue;
        FeatureLocation& row = report.row[report.rows++];
        std::snprintf(row.name, sizeof row.name, "%.*s", static_cast<int>(feature.name.size()), feature.name.data());
        row.first = feature.bit.first;
        row.second = feature.bit.second;
        row.first_difference = 0xffffffffu;  // the failure note names a routine, not the byte where it differs
        if (record.status == ok) {
            row.how = LocateHow::manifest;
            row.injected = (feature.bit & record.active) ? 1 : 0;
            if (!row.injected) copy(row.reason, sizeof row.reason, "located, but not running after the start");
        } else if (uncovered) {
            row.how = LocateHow::not_checked;
            row.kind = LocateKind::not_offered;
            copy(row.reason, sizeof row.reason, "no release covers this game build yet");
        } else if (feature.bit & unoffered) {
            row.how = LocateHow::not_located;
            row.kind = LocateKind::not_offered;
            copy(row.reason, sizeof row.reason, "this build's manifest does not offer it");
        } else if (record.noted && (feature.bit & record.note.features)) {
            row.how = LocateHow::not_located;
            row.kind = kind_of(record.status);
            row.routine_rva = record.note.rva;
            copy(row.routine, sizeof row.routine, record.note.what);
            copy_reason(row.reason, sizeof row.reason, record.note.reason);
        } else {
            row.how = LocateHow::not_checked;
            copy(row.reason, sizeof row.reason, "the start stopped before this feature was checked");
        }
        all_injected = all_injected && row.injected;
    }
    report.on = (record.status == ok && report.rows && all_injected) ? 1 : 0;
}
}
