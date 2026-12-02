#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Which mod defines each event id, scripted trigger, scripted effect and on_action, for the script watch's report
// (script_watch.hpp).
//
// Read-only: it lists and reads the base game's and every enabled mod's events/, common/scripted_triggers/,
// common/scripted_effects/ and common/on_actions/ folders, the mod list
// (dlc_load.json) and the mods' descriptors. It writes, creates, moves and deletes nothing (tools/i3_audit.py checks
// that this file opens files for reading only).
//
// It follows the game's read order, as profiler/msp/mod_index.py does:
// - the base game first, then the enabled mods in dlc_load.json order;
// - a mod's folder is its descriptor's `path=` (relative to the user folder), else <user folder>/mod/<descriptor stem>;
//   zip (`archive=`) mods are not read, and a warning says so;
// - a later mod's file at the same path under events/ (compared ignoring case) replaces the earlier one;
// - the remaining files are read in order of their lower-cased path, and the last definition of an id wins;
// - an id is `id = x` directly inside a top-level block whose name ends in "event"; ids ignore case;
// - a scripted trigger, scripted effect or on_action is a top-level `name = { ... }` block of its folder. The last
//   definition of a scripted trigger or effect wins; an on_action is merged from every file that names it, so all
//   of its contributors are kept, in read order.
namespace smt {

struct EventMod { std::string name, workshop_id; };   // UTF-8; workshop_id empty for the base game and local mods
struct EventModIndex {
    std::vector<EventMod> mods;                              // in load order; [0] is the base game when it was found
    std::unordered_map<std::string, std::size_t> owner;      // lower-case event id -> index into mods
    // "scripted_trigger:<name>" / "scripted_effect:<name>" (lower case) -> index into mods: the last definer.
    std::unordered_map<std::string, std::size_t> object_owner;
    // "on_action:<name>" (lower case) -> every mod that adds to it, in read order, each once.
    std::unordered_map<std::string, std::vector<std::size_t>> contributors;
    std::vector<std::string> warnings;                       // a mod or file that could not be read
    std::size_t files = 0;                                   // event files read
};

// Builds the index. `documents` is the Stellaris user folder, `game` the install folder.
EventModIndex build_event_mod_index(const std::wstring& documents, const std::wstring& game, const std::wstring& dlc_load);

// The parts, for tests: the event ids one file defines (lower case, in file order), a descriptor's top-level fields
// (the first value of each key), and dlc_load.json's enabled_mods entries.
std::vector<std::string> event_ids_in(std::string_view text);
// The top-level block names of a common/ file (lower case, in file order), without variables and inline scripts.
std::vector<std::string> top_level_keys_in(std::string_view text);
std::unordered_map<std::string, std::string> read_mod_descriptor(std::string_view text);
std::vector<std::string> enabled_mods_in(std::string_view dlc_load_json);

// Starts building the index for the running game on a short background thread (once; later calls do nothing). The
// game never waits for it. When it is built, one line in stellaris_mt_script.log says how long it took.
void start_event_mod_index() noexcept;
bool event_mod_index_ready() noexcept;
// The mod and Workshop id of an event id; false while the index is being built, or when no file defines the id.
bool event_mod_of(const char* event_id, std::string& mod, std::string& workshop_id);
// The mod of a scripted trigger or effect, or the mods (joined with ", ") adding to an on_action. `kind` is
// "scripted_trigger", "scripted_effect" or "on_action". False while the index is being built or when no file names it.
bool script_object_mod_of(const char* kind, const char* name, std::string& mod, std::string& workshop_id);

}
