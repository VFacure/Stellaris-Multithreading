#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstddef>
#include <cstdint>

// The save's sections (backlog A8). The gamestate writer (SaveSectionsLayout::writer) writes the
// header itself, then each section as a key token followed by a slot-1 Write of one object, with the writer in rdx.
// Every section call site is a mid-routine hook (mid_hook.hpp): its handler replays the run's register moves
// (SaveSection::ops) and makes the call itself, so the call can be watched, or moved. One mechanism, two uses:
//
// - The save watch (Feature2::country_write_watch with the choice `save`): each section's Write runs inside its own
//   write-watch window (country_write_watch.hpp), so the log names every section that writes outside its own output.
//
// - The save split (Feature2::save_split): a section the manifest marks `parallel` is not written at its site. The
//   handler keeps the writer's state there (a copy of the writer, which holds the depth) and where the text belongs
//   (the blob's size). When the gamestate writer returns, those sections are written on the worker pool
//   (parallel_pool.hpp), each into a private memory file over a private blob, cloned from the real ones, and the texts
//   are spliced into the real blob in section order. The save is then byte for byte the serial one, provided a
//   section's text depends only on the game state and the writer's state, and no section writes what another reads:
//   the save watch's verdicts decide `parallel`, and the first save of a session proves the first half (below).
//
// The game waits while the gamestate writer runs, so the state stands still for the whole save; the sections written
// late read the same state they would have read at their site.
//
// What a session takes before it splits anything (otherwise the save runs exactly as without the feature):
// - a text writer over a plain memory file (the reviewed text write, data write and size query in its slots) with a
//   blob, written at its end (position equal to size), whose storage is not inside the blob object;
// - a writer copy that points into nothing of itself, so a copy cannot write the original;
// - the token table built for every id (the fast writer's rebuild would otherwise race on the workers).
// The first save of a process with the feature on verifies: every parallel section is written at its site as usual and
// also on the workers, and the two texts must be equal. Then the split is on for the process. One difference, or a
// session refused for a reason that can change mid-save, turns it off for the process, and saves stay serial.
namespace smt {
constexpr std::size_t save_section_capacity = 96;
// The largest clones the layout may ask for (tools/save_sections.py derives the sizes).
constexpr std::size_t save_writer_clone_max = 64, save_file_clone_max = 256, save_blob_clone_max = 64;

enum class SaveSectionsMode : std::uint8_t { off = 0, watch = 1, split = 2 };
enum class SaveSplitState : std::uint8_t { unverified = 0, verified = 1, refused = 2 };

// True when the gamestate writer holds its reviewed bytes and every section's run holds its original bytes.
bool save_sections_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the hooks to the running image and prepares one mid-routine hook per section (nothing in the engine changes
// yet). False when the layout is empty or malformed, a hook cannot be prepared, or the parallel list is malformed.
// `parallel_list` (split only; may be null or name no file): a text file whose lines are the keys of the sections to
// write on the workers, `#` starting a comment. When it exists it replaces the manifest's `parallel` flags, so the
// test sitting can turn on the sections its save watch shows clean without a rebuild (tools/owner_sitting.ps1).
bool configure_save_sections(unsigned char* base, const BuildAdapter& build, SaveSectionsMode mode,
                             const wchar_t* parallel_list = nullptr) noexcept;
// The file name of the parallel list, beside the DLL.
inline constexpr wchar_t save_parallel_list_name[] = L"stellaris_mt_save_parallel.ini";
// Writes the prepared section sites (or their original bytes back, with `restore`), by the code-patch rules.
bool apply_save_sections(bool restore = false) noexcept;

// The gamestate writer, hooked with MinHook: a save's session opens before it runs and closes after it returns.
using GamestateWriter = std::uintptr_t (*)(void* state, void* writer);
extern GamestateWriter original_gamestate_writer;
std::uintptr_t gamestate_writer_entry(void* state, void* writer);

// One section's call, as the hook makes it: `write` is the object's slot 1. Public for the tests, which drive a model
// gamestate writer through it; the hooks call it after replaying a run.
using SectionWrite = std::uintptr_t (*)(void* object, void* writer);
std::uintptr_t save_section_call(std::size_t section, void* object, void* writer, SectionWrite write) noexcept;
// A run's register moves on a hook's context, as the engine would make them (tests).
bool replay_section_ops(const SaveSectionOp* ops, std::size_t count, MidContext& context) noexcept;

// Inserts `count` texts into `data`, which holds `size` bytes and has room for the texts too. `at` is where each text
// belongs in the original bytes, non-decreasing; texts at the same place keep their order.
struct SpliceInsert { std::size_t at; const char* text; std::size_t length; };
void splice_sections(char* data, std::size_t size, const SpliceInsert* inserts, std::size_t count) noexcept;

struct SaveSplitTotals {
    std::uint64_t saves = 0;            // gamestate writer calls
    std::uint64_t sessions = 0;         // saves that met every condition above
    std::uint64_t refused_sessions = 0; // saves that did not, and ran as without the feature: off_saves + unsplittable
    std::uint64_t off_saves = 0;        // of those, saves after the verifying save turned the split off
    std::uint64_t unsplittable = 0;     // and saves the split cannot take (save_split.hpp's conditions); each reason logged once
    std::uint64_t split_saves = 0;      // saves whose parallel sections were written on the workers and spliced
    std::uint64_t watched = 0;          // section calls inside a watch window
    std::uint64_t deferred = 0;         // sections written on the workers and spliced
    std::uint64_t verified = 0;         // sections written both ways in the verifying save
    std::uint64_t mismatches = 0;       // of those, the ones whose texts differed
    std::uint64_t serial = 0;           // section calls made at their site
    SaveSplitState state = SaveSplitState::unverified;
};
SaveSplitTotals save_split_totals() noexcept;
// Tests: back to a fresh process (unverified, no totals). The DLL never calls it.
void reset_save_split_for_tests() noexcept;
// Tests: the split's lines (the verifying save's outcome, each reason a save cannot be split) go to `sink` instead of
// stellaris_mt.log beside the module; nullptr puts them back. The DLL never calls it.
void capture_save_split_log_for_tests(void (*sink)(const char* line) noexcept) noexcept;
}
