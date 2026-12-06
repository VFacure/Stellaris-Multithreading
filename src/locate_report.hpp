#pragma once
#include "smt_api.hpp"
#include "build_adapter.hpp"
#include "start_report.hpp"

// The start report's rows (SMT_LocateReport, smt_api.hpp StartReport): for every feature the start considered, how its
// code was found and whether it was injected, and if not, where and why. The loader writes them to
// stellaris_mt_start.txt and the start-up console.
//
// Until the per-feature locator fills its own rows (every feature located before any hook, self_locate.hpp), the rows
// come from what the start already knows: a start that succeeded found every feature at its manifest's addresses; a
// start that failed names the features at its failure note (start_report.hpp) as not located and the rest as not
// checked (the start stops at its first failure); a build no release covers lists the release's features, none checked.
namespace smt {
// What the last start was asked and how it ended (SMT_LocateReport, extension.cpp): the status the caller's start
// returned, and what the start report armed for it (start_report.hpp).
struct StartRecord {
    std::uint32_t status = 0;         // its Status
    FeatureSet considered{};          // the features it was asked for (the stable set, for the stable start)
    FeatureSet active{};              // the features running after it
    const BuildAdapter* build = nullptr;  // the build a manifest covers, or null
    bool noted = false;               // the start's failure note, when it failed after one
    StartNote note{};
    // The per-feature locator's own rows (self_locate.hpp), when it ran: every feature it located or not, in its order,
    // from the one stable set it checks. When there are any, the report lists exactly these (their `injected` set here
    // from the active features); without them it builds its rows from the fields above.
    const FeatureLocation* located = nullptr;
    std::uint32_t located_rows = 0;
};
// Fills `report` (whose magic and size the caller checked) from `record` and the executable's hash. Rows follow the
// settings file's order (feature_names.hpp); at most start_report_rows.
void fill_locate_report(StartReport& report, const StartRecord& record, const char* exe_sha256) noexcept;
}
