#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// stellaris_mt.ini: the player's feature choices, read by the loader when the game starts and written by the
// installer. One section, `[features]`, with one `name = on|off` line per feature (names from feature_names.hpp).
//
// The reader fails closed: an unknown section, an unknown or repeated name, a value other than on/off, or a line that
// is not `name = value` makes the whole file invalid, and the loader then starts nothing. A typo never turns a feature
// on or silently drops one.
namespace smt {
struct Settings {
    bool valid=false;
    std::uint64_t enabled=0;   // names set to on
    std::uint64_t named=0;     // names present, on or off
    std::size_t error_line=0;  // 1-based line of the first error; 0 when valid, or when the file is empty
    std::string error;         // what is wrong with that line
};
Settings parse_settings(std::string_view text);

// The file the installer writes: every feature in `offered`, in table order, `on` when it is in `enabled`.
std::string render_settings(std::uint64_t offered, std::uint64_t enabled, std::string_view version);

// The choices an upgrade keeps: a valid existing file's values for the features it names, the defaults for features it
// does not name (new in this version). An invalid or missing file gives the defaults.
std::uint64_t merged_choices(const Settings& existing, std::uint64_t offered);
}
