// The start report's text (src/loader/start_text.hpp): what stellaris_mt_start.txt and the start-up console say.
//
// - Everything injected: ON, one line per feature, the project link and the file's name, and no form to fill.
// - A game build no release covers: OFF, the unsupported-version form, the line for an AI agent (the porting guide and
//   CONTRIBUTING.md), and never the bug report form.
// - A supported build where a feature was not located: that feature's routine, offset and reason, OFF, the bug report
//   form.
// - A start that stopped before the DLL (no DLL, another version): why, OFF, the bug report form.
// - The links are exactly the ones the issue forms and docs use (pinned here, so a rename breaks this test first).
// - Only printable ASCII and line breaks: a game version string with other bytes is cleaned; no path, no user name.
#include "loader/start_text.hpp"
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

static int failures = 0;
static void check(bool ok, const std::string& why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why.c_str()); ++failures; }
}
static bool has(const std::string& text, const char* words) { return text.find(words) != std::string::npos; }

static void row(smt::StartReport& r, const char* name, smt::LocateHow how, bool injected, const char* reason = "") {
    smt::FeatureLocation& f = r.row[r.rows++];
    std::snprintf(f.name, sizeof f.name, "%s", name);
    f.how = how;
    f.injected = injected ? 1 : 0;
    std::snprintf(f.reason, sizeof f.reason, "%s", reason);
}

static std::unique_ptr<smt::StartReport> known(std::uint32_t status) {
    auto r = std::make_unique<smt::StartReport>();
    r->status = status;
    r->known_build = 1;
    std::snprintf(r->build, sizeof r->build, "4_6_1_9b78ebc2");
    std::snprintf(r->game_label, sizeof r->game_label, "Corona Borealis v4.6.1 (419c)");
    std::memset(r->exe_sha256, 'a', 64);
    std::memset(r->dll_sha256, 'b', 64);
    return r;
}

static smt::StartFacts facts(const smt::StartReport* r, std::uint32_t status, const char* status_name) {
    smt::StartFacts f;
    f.mod_version = "1.4.9";
    f.stable = true;
    f.game_version = "Corona Borealis v4.6.1 (25d2)";
    f.when = "2026-12-06 14:02";
    f.status = status;
    f.status_name = status_name;
    f.report = r;
    return f;
}

static void common(const std::string& text, const char* label) {
    bool clean = true;
    for (unsigned char c : text) clean = clean && ((c >= 0x20 && c < 0x7f) || c == '\r' || c == '\n');
    check(clean, std::string(label) + ": only printable ASCII and line breaks");
    check(!has(text, ":\\") && !has(text, "Users") && !has(text, "AppData"), std::string(label) + ": no path, no user folder");
    check(has(text, "Stellaris Multithreading 1.4.9 (stable): start report, 2026-12-06 14:02\r\n"),
          std::string(label) + ": the first line names the version and the time");
    check(has(text, "Project: https://github.com/VFacure/Stellaris-Multithreading\r\n") &&
              has(text, "This report: stellaris_mt_start.txt in the game folder, written at every start.\r\n"),
          std::string(label) + ": the project link and the file's name close it");
    std::size_t lone = 0;
    for (std::size_t i = 0; i < text.size(); ++i) lone += (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) ? 1 : 0;
    check(lone == 0, std::string(label) + ": every line ends in CRLF");
}

int main() {
    // The links, pinned: the issue forms (.github/ISSUE_TEMPLATE), the porting guide and CONTRIBUTING.md.
    check(std::strcmp(smt::repository_url, "https://github.com/VFacure/Stellaris-Multithreading") == 0 &&
              std::strcmp(smt::unsupported_version_url,
                          "https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml") == 0 &&
              std::strcmp(smt::bug_report_url,
                          "https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=bug_report.yml") == 0 &&
              std::strcmp(smt::porting_guide_url,
                          "https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md") == 0 &&
              std::strcmp(smt::contributing_url,
                          "https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md") == 0 &&
              std::strcmp(smt::start_report_file, "stellaris_mt_start.txt") == 0,
          "the links and the file name are the agreed ones");

    {   // Everything injected.
        auto r = known(smt::ok);
        row(*r, "fleet_hibernate", smt::LocateHow::manifest, true);
        row(*r, "tick_batch", smt::LocateHow::manifest, true);
        r->on = 1;
        const auto f = facts(r.get(), smt::ok, "ok");
        const std::string text = smt::start_text(f);
        common(text, "all on");
        check(smt::start_request(f) == smt::StartRequest::none, "all on: nothing is asked of the player");
        check(has(text, "Game:     Stellaris Corona Borealis v4.6.1 (25d2)\r\n") &&
                  has(text, ("stellaris.exe SHA-256 " + std::string(64, 'a')).c_str()) &&
                  has(text, "supported: build 4_6_1_9b78ebc2 (Corona Borealis v4.6.1 (419c))") &&
                  has(text, ("Mod:      stellaris_mt.dll 1.4.9, SHA-256 " + std::string(64, 'b')).c_str()),
              "all on: the game's version, the executable's hash, the build and the DLL's hash:\n" + text);
        check(has(text, "  ON   fleet_hibernate") && has(text, "located (manifest), injected") &&
                  has(text, "Verdict:  ON. All 2 features are injected.\r\n"),
              "all on: each feature ON and the verdict:\n" + text);
        check(!has(text, "issues/new") && !has(text, "PORTING_FOR_AGENTS"), "all on: no form and no porting line:\n" + text);
    }
    {   // A build no release covers.
        auto r = std::make_unique<smt::StartReport>();
        r->status = smt::unsupported_build;
        std::snprintf(r->build, sizeof r->build, "unknown");
        std::memset(r->exe_sha256, 'c', 64);
        row(*r, "fleet_hibernate", smt::LocateHow::not_checked, false, "no release covers this game build yet");
        const auto f = facts(r.get(), smt::unsupported_build, "unsupported game build");
        const std::string text = smt::start_text(f);
        common(text, "unsupported");
        check(smt::start_request(f) == smt::StartRequest::unsupported_version, "unsupported: the unsupported-version form");
        check(has(text, "not supported yet: no release covers this game build") &&
                  has(text, "Verdict:  OFF. This game version is not covered yet, so the mod is off and the game runs unmodified.") &&
                  has(text, "1 of 1 features need porting to this game version (0 located here).") &&
                  has(text, "  --   fleet_hibernate") && has(text, "not checked: no release covers this game build yet"),
              "unsupported: the build, the verdict and the rows:\n" + text);
        check(has(text, "  open https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml\r\n") &&
                  has(text, "  and attach stellaris_mt_start.txt (it is in the game folder).") &&
                  has(text, "The release is one package that keeps its name and gains each new game version.") &&
                  has(text, "For an AI agent: to port this version, read "
                            "https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md\r\n") &&
                  has(text, "  and follow https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md\r\n"),
              "unsupported: the form, the file, the release line and the agent line:\n" + text);
        check(!has(text, "bug_report"), "unsupported: never the bug report form:\n" + text);
    }
    {   // A supported build with one feature not located.
        auto r = known(smt::modified_code);
        row(*r, "fleet_hibernate", smt::LocateHow::not_checked, false, "the start stopped before this feature was checked");
        smt::FeatureLocation& f = r->row[r->rows++];
        std::snprintf(f.name, sizeof f.name, "combat_skip_empty");
        f.how = smt::LocateHow::not_located;
        f.kind = smt::LocateKind::bytes_differ;
        f.routine_rva = 0x1234;
        f.first_difference = 12;
        std::snprintf(f.routine, sizeof f.routine, "combat_skip_empty.routine");
        std::snprintf(f.reason, sizeof f.reason, "its bytes are not the reviewed ones");
        const auto facts_ = facts(r.get(), smt::modified_code, "game code differs from the reviewed build");
        const std::string text = smt::start_text(facts_);
        common(text, "not located");
        check(smt::start_request(facts_) == smt::StartRequest::bug_report, "not located: the bug report form");
        check(has(text, "  OFF  combat_skip_empty") &&
                  has(text, "not located: combat_skip_empty.routine at stellaris.exe+0x1234, first difference at byte 12 "
                            "(bytes differ): its bytes are not the reviewed ones"),
              "not located: the routine, its offset, the first differing byte, the kind and the reason:\n" + text);
        check(has(text, "Verdict:  OFF. The mod is off and the game runs unmodified: game code differs from the reviewed build.") &&
                  has(text, "1 of 2 features not located, 1 not checked."),
              "not located: the verdict and the counts:\n" + text);
        check(has(text, "  open https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=bug_report.yml\r\n") &&
                  !has(text, "unsupported_version") && !has(text, "PORTING_FOR_AGENTS"),
              "not located: the bug report form only:\n" + text);
    }
    {   // A build no release covers, self-located: a routine found by its bytes, one found nowhere in this executable (no
        // offset here; the reason names the reviewed build's), and one the map puts somewhere (its offset here).
        auto r = std::make_unique<smt::StartReport>();
        r->status = smt::unsupported_build;
        std::snprintf(r->build, sizeof r->build, "unknown");
        std::memset(r->exe_sha256, 'c', 64);
        row(*r, "fleet_hibernate", smt::LocateHow::self_located, false);
        smt::FeatureLocation& nowhere = r->row[r->rows++];
        std::snprintf(nowhere.name, sizeof nowhere.name, "weekly_jobs");
        nowhere.how = smt::LocateHow::not_located;
        nowhere.kind = smt::LocateKind::no_candidate;
        std::snprintf(nowhere.routine, sizeof nowhere.routine, "weekly_ai.relation_flags");
        std::snprintf(nowhere.reason, sizeof nowhere.reason, "leaf code no located routine reaches (reviewed at 4_6_1_9b78ebc2+0x7a46c0)");
        smt::FeatureLocation& moved = r->row[r->rows++];
        std::snprintf(moved.name, sizeof moved.name, "combat_skip_empty");
        moved.how = smt::LocateHow::not_located;
        moved.kind = smt::LocateKind::bytes_differ;
        moved.routine_rva = 0x365000;
        moved.first_difference = 0x40;
        std::snprintf(moved.routine, sizeof moved.routine, "combat_skip_empty.routine");
        std::snprintf(moved.reason, sizeof moved.reason, "its bytes differ from the reviewed build's from +0x40 (reviewed at 4_6_1_9b78ebc2+0x363850)");
        const auto f = facts(r.get(), smt::unsupported_build, "unsupported game build");
        const std::string text = smt::start_text(f);
        common(text, "self-located");
        check(smt::start_request(f) == smt::StartRequest::unsupported_version, "self-located: the unsupported-version form");
        check(has(text, "  off  fleet_hibernate ") && has(text, " located (self-located), not injected\r\n"),
              "self-located: a routine found by its bytes is located, not injected:\n" + text);
        check(has(text, "not located: weekly_ai.relation_flags (no candidate): leaf code no located routine reaches "
                        "(reviewed at 4_6_1_9b78ebc2+0x7a46c0)") &&
                  !has(text, "weekly_ai.relation_flags at stellaris.exe+"),
              "self-located: a routine found nowhere has no offset in this executable; the reason names the reviewed one:\n" + text);
        check(has(text, "not located: combat_skip_empty.routine at stellaris.exe+0x365000, first difference at byte 64 "
                        "(bytes differ): its bytes differ from the reviewed build's from +0x40 (reviewed at 4_6_1_9b78ebc2+0x363850)"),
              "self-located: a routine the map puts somewhere has its offset here and its first difference:\n" + text);
        check(has(text, "2 of 3 features need porting to this game version (1 located here)."),
              "self-located: the porting count:\n" + text);
    }
    {   // Stopped before the DLL.
        auto f = facts(nullptr, 0, "");
        f.stopped = "stellaris_mt.dll cannot be loaded";
        const std::string text = smt::start_text(f);
        common(text, "stopped");
        check(smt::start_request(f) == smt::StartRequest::bug_report, "stopped: the bug report form");
        check(has(text, "Start:    stopped before the DLL started: stellaris_mt.dll cannot be loaded\r\n") &&
                  has(text, "Verdict:  OFF. The mod is off and the game runs unmodified: stellaris_mt.dll cannot be loaded.") &&
                  !has(text, "Features ("),
              "stopped: why, the verdict and no feature list:\n" + text);
    }
    {   // Outside text is cleaned to printable ASCII.
        auto r = known(smt::ok);
        row(*r, "fleet_hibernate", smt::LocateHow::manifest, true);
        r->on = 1;
        auto f = facts(r.get(), smt::ok, "ok");
        f.game_version = "Corona\xc3\xa9 v4.6.1\t(x)";
        const std::string text = smt::start_text(f);
        common(text, "cleaned");
        check(has(text, "Game:     Stellaris Corona?? v4.6.1?(x)\r\n"), "cleaned: other bytes become '?':\n" + text);
        f.game_version = "";
        check(has(smt::start_text(f), "Game:     Stellaris (version not found in launcher-settings.json)\r\n"),
              "no version string: the report says so");
    }
    if (failures) return 1;
    std::printf("start text: all on, a build no release covers (the unsupported-version form and the agent line), a feature "
                "not located (routine, offset, first difference; the bug report form), a self-located build (an offset only "
                "where this executable has the routine), a start stopped before the DLL; the "
                "links pinned; printable ASCII with CRLF, no path\n");
    return 0;
}
