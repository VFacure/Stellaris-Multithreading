// The start report's rows (src/locate_report.hpp, fill_locate_report), from a start's record.
//
// - A start that succeeded: one row per requested feature, located by the manifest and injected, ON.
// - A build no release covers: the release's features (every build's stable set together), not checked, OFF.
// - A start that failed at a noted routine: exactly the features at the note not located (bytes differ, the routine's
//   offset and why), the rest not checked, OFF; a feature the build does not offer is named so.
// - The locator's own rows, when it ran: listed exactly as given, in their order and from its set; only `injected` is
//   set here (located, the start succeeded, the feature runs; a row without bits runs with the start), and the verdict.
#include "locate_report.hpp"
#include "feature_names.hpp"
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

static int failures = 0;
static void check(bool ok, const std::string& why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why.c_str()); ++failures; }
}
static std::unique_ptr<smt::StartReport> fresh() { return std::make_unique<smt::StartReport>(); }
static const smt::FeatureLocation* find(const smt::StartReport& r, const char* name) {
    for (std::uint32_t i = 0; i < r.rows; ++i)
        if (std::strcmp(r.row[i].name, name) == 0) return &r.row[i];
    return nullptr;
}
static std::uint32_t count(smt::FeatureSet set) {
    std::uint32_t n = 0;
    for (const auto& feature : smt::feature_names) n += (feature.bit & set) ? 1u : 0u;
    return n;
}

int main() {
    const smt::BuildAdapter* build = smt::find_build_id("4_6_1_9b78ebc2");
    check(build != nullptr, "the 4.6.1 adapter");
    if (!build) return 1;
    const smt::FeatureSet two{smt::weekly_ai | smt::tick_batch};

    {   // Success.
        auto r = fresh();
        smt::StartRecord record;
        record.status = smt::ok;
        record.considered = two;
        record.active = two;
        record.build = build;
        smt::fill_locate_report(*r, record, build->executable_sha256);
        check(r->magic == smt::api_magic && r->size == sizeof(smt::StartReport), "the caller's magic and size are kept");
        check(r->known_build == 1 && std::strcmp(r->build, build->id) == 0 && std::strcmp(r->game_label, build->game_label) == 0 &&
                  std::strcmp(r->exe_sha256, build->executable_sha256) == 0,
              "success: the build, its label and the executable's hash");
        const auto* weekly = find(*r, "weekly_ai");
        check(r->rows == 2 && weekly && weekly->how == smt::LocateHow::manifest && weekly->injected == 1 &&
                  weekly->first == smt::weekly_ai && weekly->first_difference == 0xffffffffu && r->on == 1,
              "success: each requested feature located by the manifest and injected, ON");
    }
    {   // A build no release covers.
        auto r = fresh();
        smt::StartRecord record;
        record.status = smt::unsupported_build;
        smt::fill_locate_report(*r, record, "c0ffee");
        bool all = true;
        for (std::uint32_t i = 0; i < r->rows; ++i)
            all = all && r->row[i].how == smt::LocateHow::not_checked && r->row[i].kind == smt::LocateKind::not_offered &&
                  r->row[i].injected == 0 && std::strcmp(r->row[i].reason, "no release covers this game build yet") == 0;
        check(r->known_build == 0 && std::strcmp(r->build, "unknown") == 0 && r->game_label[0] == '\0' &&
                  std::strcmp(r->exe_sha256, "c0ffee") == 0,
              "unknown build: named unknown, with the executable's hash");
        check(r->rows == count(smt::release_feature_set()) && r->rows > 0 && all && r->on == 0,
              "unknown build: the release's features, none checked, OFF (" + std::to_string(r->rows) + " rows)");
    }
    {   // A failure at a noted routine, and a feature the build does not offer.
        auto r = fresh();
        smt::StartRecord record;
        record.status = smt::modified_code;
        record.considered = smt::FeatureSet{smt::combat_skip_empty | smt::weekly_ai};
        record.build = build;
        record.noted = true;
        std::snprintf(record.note.what, sizeof record.note.what, "reviewed code");
        std::snprintf(record.note.reason, sizeof record.note.reason, "its bytes differ from the reviewed ones");
        record.note.rva = 0x123456;
        record.note.features = smt::FeatureSet{smt::combat_skip_empty};
        smt::fill_locate_report(*r, record, build->executable_sha256);
        const auto* failed = find(*r, "combat_skip_empty");
        const auto* other = find(*r, "weekly_ai");
        check(failed && failed->how == smt::LocateHow::not_located && failed->kind == smt::LocateKind::bytes_differ &&
                  failed->routine_rva == 0x123456 && std::strcmp(failed->routine, "reviewed code") == 0 &&
                  std::strcmp(failed->reason, "its bytes differ from the reviewed ones") == 0 && failed->injected == 0,
              "failure: the noted feature not located, at its routine, and why");
        check(other && other->how == smt::LocateHow::not_checked && other->injected == 0 && r->on == 0,
              "failure: the other feature not checked, OFF");
        // A reason longer than the field (the build guard's is): cut at a word, ending in "...".
        const char* longer = "its bytes differ from the reviewed ones (a game update, or a feature wrote into it before this "
                             "check ran, which the start report names)";
        std::snprintf(record.note.reason, sizeof record.note.reason, "%s", longer);
        auto cut = fresh();
        smt::fill_locate_report(*cut, record, build->executable_sha256);
        const auto* row = find(*cut, "combat_skip_empty");
        const std::string reason = row ? row->reason : "";
        const std::size_t kept = reason.size() >= 3 ? reason.size() - 3 : 0;
        check(reason.size() < sizeof row->reason && reason.size() > 60 && reason.compare(kept, 3, "...") == 0 &&
                  std::strncmp(longer, reason.c_str(), kept) == 0 && std::strchr(" ,;(", longer[kept]) != nullptr &&
                  reason[kept - 1] != ' ',
              "a long reason is cut at a word and ends in \"...\": '" + reason + "'");
        std::snprintf(record.note.reason, sizeof record.note.reason, "%s", std::string(150, 'x').c_str());
        auto word = fresh();
        smt::fill_locate_report(*word, record, build->executable_sha256);
        const auto* one = find(*word, "combat_skip_empty");
        check(one && std::strlen(one->reason) == sizeof one->reason - 1 &&
                  std::string(one->reason).compare(sizeof one->reason - 4, 3, "...") == 0,
              "one word longer than the field is cut where it must be, ending in \"...\"");
    }
    {   // The locator's own rows win, and only `injected` is set here.
        smt::FeatureLocation rows[3]{};
        std::snprintf(rows[0].name, sizeof rows[0].name, "tick_batch");
        rows[0].first = smt::tick_batch;
        rows[0].how = smt::LocateHow::self_located_normalised;
        std::snprintf(rows[0].reason, sizeof rows[0].reason, "TLS offset 0x10620->0x10610");
        std::snprintf(rows[1].name, sizeof rows[1].name, "multiplayer_flag");
        rows[1].how = smt::LocateHow::self_located;
        std::snprintf(rows[2].name, sizeof rows[2].name, "weekly_ai");
        rows[2].first = smt::weekly_ai;
        rows[2].how = smt::LocateHow::self_located;
        smt::StartRecord record;
        record.status = smt::ok;
        record.considered = smt::FeatureSet{smt::combat_skip_empty};  // ignored: the locator's rows decide the list
        record.active = two;
        record.located = rows;
        record.located_rows = 3;
        auto r = fresh();
        smt::fill_locate_report(*r, record, "c0ffee");
        check(r->rows == 3 && std::strcmp(r->row[0].name, "tick_batch") == 0 && std::strcmp(r->row[1].name, "multiplayer_flag") == 0 &&
                  r->row[0].how == smt::LocateHow::self_located_normalised &&
                  std::strcmp(r->row[0].reason, "TLS offset 0x10620->0x10610") == 0 && !find(*r, "combat_skip_empty"),
              "locator: its rows exactly, in its order, its reasons kept");
        check(r->row[0].injected == 1 && r->row[1].injected == 1 && r->row[2].injected == 1 && r->on == 1,
              "locator: located and running rows injected (the guard row with the start), ON");
        rows[2].how = smt::LocateHow::not_located;
        rows[2].kind = smt::LocateKind::several_candidates;
        record.status = smt::modified_code;
        record.active = smt::FeatureSet{};
        auto off = fresh();
        smt::fill_locate_report(*off, record, "c0ffee");
        check(off->rows == 3 && off->row[2].how == smt::LocateHow::not_located &&
                  off->row[2].kind == smt::LocateKind::several_candidates && off->row[0].injected == 0 && off->on == 0,
              "locator: a row not located, nothing injected, OFF");
    }
    if (failures) return 1;
    std::printf("locate report: success (manifest, injected, ON), an unknown build (the release's features, not checked), a "
                "noted failure (that feature not located, the rest not checked), the locator's own rows kept as given\n");
    return 0;
}
