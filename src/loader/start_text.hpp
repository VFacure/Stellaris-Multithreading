#pragma once
#include "smt_api.hpp"
#include <cstdint>
#include <string>

// The start report's text: stellaris_mt_start.txt beside the game, and what the start-up console shows (the loader,
// winmm_proxy.cpp). It names the game's version and its executable's hash, the mod's version and its DLL's hash, every
// feature the start considered (located and injected, or not, with the routine and why), the verdict, and what to do:
// on a game version no release covers, send the file through the unsupported-version form (and, for an AI agent, the
// porting guide); on a supported version that did not start whole, through the bug report form. ASCII only, and no path
// or user name: it is meant to be attached to a public issue.
namespace smt {
inline constexpr char repository_url[] = "https://github.com/VFacure/Stellaris-Multithreading";
inline constexpr char unsupported_version_url[] =
    "https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml";
inline constexpr char bug_report_url[] =
    "https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=bug_report.yml";
inline constexpr char porting_guide_url[] =
    "https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md";
inline constexpr char contributing_url[] = "https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md";
inline constexpr char start_report_file[] = "stellaris_mt_start.txt";

struct StartFacts {
    const char* mod_version = "";     // the loader's VERSION
    bool stable = false;              // a stable loader (no settings file)
    const char* game_version = "";    // launcher-settings.json's "version", empty when it could not be read
    const char* when = "";            // the local date and time of the start, "2026-12-06 14:02"
    // Set when the start stopped before the DLL could report (no settings file, no DLL, another version): the reason.
    const char* stopped = nullptr;
    // The loader could not find the game's start in its executable (likely a game build no release covers yet).
    bool start_not_found = false;
    std::uint32_t status = 0;         // the start's status, when the DLL reported
    const char* status_name = "";     // its name, as stellaris_mt.log writes it
    const StartReport* report = nullptr;  // the DLL's report (SMT_LocateReport), null when it did not report
};
// The report's text, lines ending in CRLF.
std::string start_text(const StartFacts& facts);
// What the verdict asks of the player: nothing (everything runs), the unsupported-version form, or the bug report form.
enum class StartRequest { none, unsupported_version, bug_report };
StartRequest start_request(const StartFacts& facts) noexcept;
}
