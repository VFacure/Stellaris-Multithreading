#pragma once
#include "build_adapter.hpp"
#include "country_rng.hpp"
#include <cstdint>

// The split enablers (Caspar, A7 option 1): what engine code needs before a whole piece of the country daily update can
// run on a worker. Each hook behaves exactly as the engine's routine on a thread outside a split. Inside a split (a
// thread running a country of country_split.hpp or country_safety_net.hpp) it does this:
//
// Messages (research/Country Daily Split.md, *A7*).
//   - Build `build(system, country, key, title, days)`: for a country that receives no messages the engine returns the
//     one shared null message, which the caller then fills. Two workers filling it at once corrupt the heap. Inside a
//     split the hook returns a null message of the worker's own instead: a new 0xd00-byte object from the engine's
//     operator new, run through the null message's default constructor, with a copy of the null message's two vtables.
//     The copies differ in their destructor slots, which call the ordinary message's: the null message's own destructor
//     clears the shared pointer. So a caller that destroys it (as callers do with any message whose post failed) frees
//     exactly what was allocated, and the shared one is never touched.
//   - Post `post(message, check_duplicates)`: the engine asks the message's slot 7, checks duplicates against the game
//     state's list, then numbers the message with the game state's counter and appends it. Inside a split: a null
//     message (the shared one or a worker's own) answers false at once, as its slot 7 does; any other message is
//     recorded with defer() and the hook answers true. The replay, on the calling thread in country order, makes the
//     engine's post, and when that refuses the message it destroys it: every caller that tests the result destroys a
//     refused message that is not the shared one, so ownership ends where it ends serially.
//   - Post-or-destroy `post_or_destroy(message, check_duplicates)` (the wrapper most builders use): inside a split, the
//     shared null message answers false, a worker's own is destroyed and answers false (the wrapper destroys every
//     message it does not post, except the shared one), and any other message is recorded and replayed through the
//     engine's wrapper, which posts or destroys it.
//
// Random numbers (country_rng.hpp). The generator and its batch form draw from the thread's bound stream. The
// scoped-seed routine (a script evaluation that zeroes the generator's words, runs and puts them back) runs with a
// temporary stream that starts where the zeroed words do, so it draws the values it draws serially. In a plain split it
// runs under one lock, so two workers never interleave its saves and restores of the generator's words. In a guarded
// run of the safety net it takes no lock: the generator's words are fenced there, so its first write discards the run.
namespace smt {
using MessageBuild=void*(*)(void* system,void* country,void* key,void* title,std::uint64_t days);
using MessagePost=bool(*)(void* message,std::uint8_t check_duplicates);
using RandomBatch=void(*)(const void* position,std::uint32_t line,std::uint32_t* out,std::uint32_t count);
using ScopedSeed=std::uintptr_t(*)(void* out,void* b,void* c,void* d);
extern MessageBuild original_message_build;
extern MessagePost original_message_post;
extern MessagePost original_message_post_or_destroy;
extern RandomEntry original_random_generator;
extern RandomBatch original_random_batch;
extern ScopedSeed original_scoped_seed;
void* message_build_entry(void* system,void* country,void* key,void* title,std::uint64_t days);
bool message_post_entry(void* message,std::uint8_t check_duplicates);
bool message_post_or_destroy_entry(void* message,std::uint8_t check_duplicates);
std::uint32_t random_generator_entry(const void* position,std::uint32_t line);
void random_batch_entry(const void* position,std::uint32_t line,std::uint32_t* out,std::uint32_t count);
std::uintptr_t scoped_seed_entry(void* out,void* b,void* c,void* d);

// Binds the hooks to the running image: copies the null message's vtables with the ordinary message's destructor
// slots. False when a vtable is longer than the hooks can copy. Call once, before the hooks are enabled.
bool configure_split_enablers(const unsigned char* base,const SplitEnablersLayout& layout) noexcept;

struct SplitEnablerCounts {
    std::uint64_t own_null_messages=0;    // null messages made for workers
    std::uint64_t deferred_posts=0;       // posts and posts-or-destroys recorded inside a split
    std::uint64_t refused_replays=0;      // replayed posts the engine refused (the message was then destroyed)
    std::uint64_t scoped_seeds=0;         // scoped-seed calls inside a split
};
SplitEnablerCounts split_enabler_counts() noexcept;
// True when `message` is a null message a worker made (split_enablers.cpp's vtable copy).
bool own_null_message(const void* message) noexcept;
}
