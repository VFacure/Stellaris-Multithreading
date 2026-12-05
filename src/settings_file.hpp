#pragma once
#include "smt_api.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// stellaris_mt.ini: the player's feature choices, read by the loader when the game starts and written by the
// installer. The section `[features]` has one `name = on|off` line per feature (names from feature_names.hpp). The
// optional section `[spam_guard]` holds the spam guard's three numbers (spam_guard.hpp); the DLL reads it itself.
// One more line in [features], `profile_only = on`, starts the measurement alone (profile_features, feature_names.hpp)
// whatever the other lines say: the bench baseline, with the engine on its own code paths.
//
// The reader fails closed: an unknown section or key, a repeated name, a value other than on/off (or, in
// [spam_guard], a whole number outside its range), or a line that is not `name = value` makes the whole file invalid,
// and the loader then starts nothing. A typo never turns a feature on or silently drops one.
namespace smt {
// [spam_guard]: what counts as spam, and how far a cut scope is reduced.
struct SpamGuardSettings {
    std::uint32_t threshold=64;   // passes (or runs) one scope may take in a game day without reaching its goal
    std::uint32_t budget=2;       // passes a game day a cut scope still gets
    std::uint32_t every_days=30;  // game days between two runs of a cut scope whose operation has no passes
    bool detect=true;             // write a line for each scope found spamming (and each cut lifted)
    bool cut=true;                // cut a scope found spamming; off: only watch and log (the detector mode)
};
struct SpamGuardSwitch { std::string_view name; bool SpamGuardSettings::*field; };
inline constexpr SpamGuardSwitch spam_guard_switches[]={{"detect",&SpamGuardSettings::detect},{"cut",&SpamGuardSettings::cut}};
struct SpamGuardRange { std::string_view name; std::uint32_t SpamGuardSettings::*field; std::uint32_t low, high; };
inline constexpr SpamGuardRange spam_guard_ranges[]={
    {"threshold",&SpamGuardSettings::threshold,8,100000},
    {"budget",&SpamGuardSettings::budget,1,1000},
    {"every_days",&SpamGuardSettings::every_days,1,3600}};
// [script_watch]: how many events the report lists, and how often (script_watch.hpp).
struct ScriptWatchSettings {
    std::uint32_t top=10;          // events listed by time and by runs
    std::uint32_t every_days=30;   // game days between two reports
    // 1: the sampled section (script_sampler.hpp), a hidden thread sampling which event, scripted trigger or on_action the
    // main thread is inside. Off by default: a 1.4 test game crashed with it on (a heap corruption in the engine's own
    // code, its cause not yet named), and the event lists alone were proven in 1.3.
    std::uint32_t sampled=0;
};
struct ScriptWatchRange { std::string_view name; std::uint32_t ScriptWatchSettings::*field; std::uint32_t low, high; };
inline constexpr ScriptWatchRange script_watch_ranges[]={
    {"top",&ScriptWatchSettings::top,1,100},
    {"every_days",&ScriptWatchSettings::every_days,1,3600},
    {"sampled",&ScriptWatchSettings::sampled,0,1}};
// [fleet_ceiling]: the most naval capacity one country may use before it can start no new military ship
// (fleet_ceiling.hpp). 0 turns the ceiling off.
struct FleetCeilingSettings {
    std::uint32_t naval_capacity=4000;
};
inline constexpr std::uint32_t fleet_ceiling_max=1000000;
struct Settings {
    bool valid=false;
    FeatureSet enabled;        // names set to on
    FeatureSet named;          // names present, on or off
    SpamGuardSettings spam;    // [spam_guard], the defaults where a key is absent
    ScriptWatchSettings watch; // [script_watch], the defaults where a key is absent
    FleetCeilingSettings fleet; // [fleet_ceiling], the default where the key is absent
    bool profile_only=false;   // [features] profile_only = on
    std::string version;       // from the installer's first line, "; Stellaris Multithreading <version>."; empty if none
    std::size_t error_line=0;  // 1-based line of the first error; 0 when valid, or when the file is empty
    std::string error;         // what is wrong with that line
};
Settings parse_settings(std::string_view text);

// The file the installer writes: every feature in `offered` that the settings file can start (not the injector-only
// ones, feature_names.hpp), in table order, `on` when it is in `enabled`.
// The [spam_guard] section follows, with `spam`'s values (the defaults unless an upgrade keeps the player's).
std::string render_settings(FeatureSet offered, FeatureSet enabled, std::string_view version,
                            const SpamGuardSettings& spam = {}, const ScriptWatchSettings& watch = {},
                            const FleetCeilingSettings& fleet = {});

// The choices an upgrade keeps: a valid existing file's values for the features it names, the defaults for features it
// does not name (new in this version). An invalid or missing file gives the defaults.
// A file written before 1.4 (its version line older, or none) also takes the 1.4 defaults for the safety reset features
// (feature_names.hpp): an older install named the three split pieces on, and 1.4 turned them off for a race with the
// engine.
FeatureSet merged_choices(const Settings& existing, FeatureSet offered);
// The features the loader starts from a valid file: the ones set on, or with profile_only exactly profile_features.
FeatureSet started_features(const Settings& settings) noexcept;
// The safety reset features merged_choices set back to their default for this file (for the installer's report).
FeatureSet safety_reset_applied(const Settings& existing, FeatureSet offered);
}
