#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// The country pieces (Caspar, A7 option 1; Feature2::piece_research, piece_projects, piece_diplomacy, piece_detection):
// one whole piece of CCountry::DailyUpdate (a write watch candidate, CountryWriteWatchLayout) runs for every AI empire
// on the worker pool at the start of the day, instead of once per empire at its turn in the country loop.
//
// The first time the country loop calls a switched-on piece on a new game day, one split runs (country_split.hpp):
// every AI empire in the country registry that the loop will not kill today (the loop's own read-only predicate) runs
// the engine's piece on a worker, with its own random stream (seeded from the main generator, in country order, before
// any worker starts), its own null message, and its posts recorded and replayed on the main thread in country order
// (split_enablers.hpp). When the loop then reaches an empire that ran ahead today, the call returns at once. The
// player's empire, every empire a human controls, and any call outside the country loop take the engine's own path, and
// so does every call in multiplayer.
//
// What this relies on, and what guards it. A piece writes its own country by purpose, so it cannot run behind the
// safety net's fence (country_safety_net.hpp): a page fence is the same for every thread. It runs on evidence instead:
// a piece is switched on only when the owner's A3 sitting reads `clean` or `clean apart from the random generator` for
// it (research/A3 Diagnostic Run.md). That is why each bit is evidence-gated (feature_names.hpp) until its own verdict
// reads clean, and then starts on in a fresh install.
//
// What a piece writes beyond its country's object, it writes into objects its country's lists name (C-104,
// country_owned.hpp: the projects piece's special projects and situations) and into the calling thread's own scratch pool
// (every script trigger borrows from it). The pass checks the first each day: it runs only when every entry names an
// object and no object is named by two empires. The second holds by construction (a thread_local of the executable).
//
// What changes for the player: an AI empire's piece runs before the day's country loop instead of at its own turn in
// it, and draws its random numbers from its own stream. Its messages reach the game state in country order, after all
// the pieces ran.
namespace smt {
using CountryPiece=void(*)(void* first,void* second);

// Binds the pieces to the running image. `enabled` holds the Feature2 bits requested; `originals` is filled by the
// caller with each piece's MinHook trampoline before the hooks are enabled (piece_entry_for gives the detour).
bool configure_country_pieces(const unsigned char* base,const WeeklyAiLayout& weekly,const CountryWriteWatchLayout& watch,
                              const SplitEnablersLayout& enablers,std::uint64_t enabled) noexcept;
// The detour for piece `index` of SplitEnablersLayout::pieces, and the slot its trampoline goes into.
void* piece_entry_for(std::size_t index) noexcept;
CountryPiece* piece_original_slot(std::size_t index) noexcept;
// For a hook that serves this piece's routine beside another feature (research_split's daily-update hook): true when
// the call was made ahead today and must return at once. Runs today's pass on the first call of a day.
bool country_piece_call(std::size_t index,void* first,void* second);
// The piece index of a Feature2 bit, or SIZE_MAX.
std::size_t piece_index(const SplitEnablersLayout& enablers,std::uint64_t feature2) noexcept;

// `refused_days`: days whose pass did not run because two empires' lists name one owned object, or an entry names none
// (country_owned.hpp); every empire took the engine's own path those days.
struct PieceCounts { std::uint64_t passes=0, empires=0, skipped_calls=0, deferred_calls=0, refused_days=0; };
PieceCounts country_piece_counts(std::size_t index) noexcept;
}
