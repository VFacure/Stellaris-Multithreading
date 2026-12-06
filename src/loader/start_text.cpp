#include "loader/start_text.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace smt {
namespace {
// One line, formatted, with CRLF; a line longer than 600 characters is cut there.
__attribute__((format(printf, 2, 3))) void line(std::string& out, const char* format, ...) {
    char text[600];
    va_list arguments;
    va_start(arguments, format);
    const int n = std::vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);
    if (n > 0) out.append(text, static_cast<std::size_t>(n) < sizeof text ? static_cast<std::size_t>(n) : sizeof text - 1);
    out += "\r\n";
}

// Text from outside (the game's version string, the DLL's fields) as printable ASCII: anything else becomes '?'.
std::string ascii(const char* text, std::size_t limit) {
    std::string out;
    for (std::size_t i = 0; text && text[i] && i < limit; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        out += (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '?';
    }
    return out;
}

const char* how_name(LocateHow how) noexcept {
    switch (how) {
    case LocateHow::manifest: return "manifest";
    case LocateHow::self_located: return "self-located";
    case LocateHow::self_located_normalised: return "self-located, normalised";
    default: return "";
    }
}

const char* kind_name(LocateKind kind) noexcept {
    switch (kind) {
    case LocateKind::bytes_differ: return "bytes differ";
    case LocateKind::no_candidate: return "no candidate";
    case LocateKind::several_candidates: return "several candidates";
    case LocateKind::references_disagree: return "references disagree";
    case LocateKind::global_not_unique: return "global not unique";
    case LocateKind::hook_failed: return "hook failed";
    case LocateKind::not_offered: return "not offered";
    default: return "";
    }
}

bool located(const FeatureLocation& row) noexcept {
    return row.how == LocateHow::manifest || row.how == LocateHow::self_located ||
           row.how == LocateHow::self_located_normalised;
}

void feature_line(std::string& out, const FeatureLocation& row) {
    const std::string name = ascii(row.name, sizeof row.name);
    const std::string reason = ascii(row.reason, sizeof row.reason);
    if (row.injected) {
        line(out, "  ON   %-34s located (%s), injected", name.c_str(), how_name(row.how));
    } else if (located(row)) {
        line(out, "  off  %-34s located (%s), not injected%s%s", name.c_str(), how_name(row.how), reason.empty() ? "" : ": ",
             reason.c_str());
    } else if (row.how == LocateHow::not_located) {
        std::string where;
        if (row.routine[0] || row.routine_rva) {
            // The routine's offset in this executable, when the row knows it (a routine self-location did not find
            // has none here; its reason names where the reviewed build has it).
            char at[160];
            where = ascii(row.routine, sizeof row.routine);
            if (row.routine_rva) {
                std::snprintf(at, sizeof at, " at stellaris.exe+0x%x", static_cast<unsigned>(row.routine_rva));
                where += at;
            }
            if (row.routine_rva && row.first_difference != 0xffffffffu) {
                std::snprintf(at, sizeof at, ", first difference at byte %u", static_cast<unsigned>(row.first_difference));
                where += at;
            }
            where += ' ';
        }
        line(out, "  OFF  %-34s not located: %s(%s)%s%s", name.c_str(), where.c_str(),
             row.kind == LocateKind::none ? "unknown" : kind_name(row.kind), reason.empty() ? "" : ": ", reason.c_str());
    } else {
        line(out, "  --   %-34s not checked%s%s", name.c_str(), reason.empty() ? "" : ": ", reason.c_str());
    }
}
}

StartRequest start_request(const StartFacts& facts) noexcept {
    const StartReport* r = facts.report;
    if (facts.stopped) return facts.start_not_found ? StartRequest::unsupported_version : StartRequest::bug_report;
    // Without the DLL's report (a DLL that does not give one), the start's status alone decides.
    const bool unsupported = r ? (r->status == unsupported_build || !r->known_build) : facts.status == unsupported_build;
    if (unsupported) return StartRequest::unsupported_version;
    const bool on = r ? r->on != 0 : facts.status == ok;
    return on ? StartRequest::none : StartRequest::bug_report;
}

std::string start_text(const StartFacts& facts) {
    std::string out;
    const StartReport* r = facts.report;
    line(out, "Stellaris Multithreading %s%s: start report, %s", ascii(facts.mod_version, 32).c_str(),
         facts.stable ? " (stable)" : "", ascii(facts.when, 32).c_str());
    const std::string version = ascii(facts.game_version, 96);
    line(out, "Game:     Stellaris %s", version.empty() ? "(version not found in launcher-settings.json)" : version.c_str());
    if (r) {
        line(out, "          stellaris.exe SHA-256 %s", r->exe_sha256[0] ? ascii(r->exe_sha256, 64).c_str() : "(not read)");
        if (r->known_build && r->status != unsupported_build)
            line(out, "          supported: build %s (%s)", ascii(r->build, sizeof r->build).c_str(),
                 ascii(r->game_label, sizeof r->game_label).c_str());
        else
            line(out, "          not supported yet: no release covers this game build");
        line(out, "Mod:      stellaris_mt.dll %s, SHA-256 %s", ascii(facts.mod_version, 32).c_str(),
             r->dll_sha256[0] ? ascii(r->dll_sha256, 64).c_str() : "(not read)");
        line(out, "Start:    %s", ascii(facts.status_name, 96).c_str());
    } else {
        line(out, "Mod:      stellaris_mt.dll %s", ascii(facts.mod_version, 32).c_str());
        if (facts.stopped)
            line(out, "Start:    stopped before the DLL started: %s", ascii(facts.stopped, 160).c_str());
        else
            line(out, "Start:    %s (the DLL gave no feature report)", ascii(facts.status_name, 96).c_str());
    }

    std::uint32_t injected = 0, not_located = 0, not_checked = 0, rows = 0;
    if (r) {
        rows = r->rows < start_report_rows ? r->rows : start_report_rows;
        out += "\r\n";
        line(out, "Features (%u):", static_cast<unsigned>(rows));
        for (std::uint32_t i = 0; i < rows; ++i) {
            const FeatureLocation& row = r->row[i];
            feature_line(out, row);
            injected += row.injected ? 1u : 0u;
            not_located += row.how == LocateHow::not_located ? 1u : 0u;
            not_checked += row.how == LocateHow::not_checked ? 1u : 0u;
        }
    }

    out += "\r\n";
    const StartRequest request = start_request(facts);
    if (request == StartRequest::none && r) {
        line(out, "Verdict:  ON. All %u features are injected.", static_cast<unsigned>(injected));
    } else if (request == StartRequest::none) {
        line(out, "Verdict:  ON. The extension started.");
    } else if (request == StartRequest::unsupported_version && facts.stopped) {
        line(out, "Verdict:  OFF. The mod is off and the game runs unmodified: %s, likely a game version not covered yet.",
             ascii(facts.stopped, 160).c_str());
    } else if (request == StartRequest::unsupported_version) {
        line(out, "Verdict:  OFF. This game version is not covered yet, so the mod is off and the game runs unmodified.");
        if (rows)
            line(out, "          %u of %u features need porting to this game version (%u located here).",
                 static_cast<unsigned>(not_located + not_checked), static_cast<unsigned>(rows),
                 static_cast<unsigned>(rows - not_located - not_checked));
    } else {
        line(out, "Verdict:  OFF. The mod is off and the game runs unmodified: %s.",
             ascii(facts.stopped ? facts.stopped : facts.status_name, 160).c_str());
        if (r && rows)
            line(out, "          %u of %u features not located, %u not checked.", static_cast<unsigned>(not_located),
                 static_cast<unsigned>(rows), static_cast<unsigned>(not_checked));
    }

    out += "\r\n";
    if (request == StartRequest::unsupported_version) {
        line(out, "Please send us this file so the next stable release covers this game version:");
        line(out, "  open %s", unsupported_version_url);
        line(out, "  and attach %s (it is in the game folder).", start_report_file);
        line(out, "The release is one package that keeps its name and gains each new game version.");
        line(out, "For an AI agent: to port this version, read %s", porting_guide_url);
        line(out, "  and follow %s", contributing_url);
    } else if (request == StartRequest::bug_report) {
        line(out, "Something did not start. Please send us this file:");
        line(out, "  open %s", bug_report_url);
        line(out, "  and attach %s (it is in the game folder).", start_report_file);
    }
    line(out, "Project: %s", repository_url);
    line(out, "This report: %s in the game folder, written at every start.", start_report_file);
    return out;
}
}
