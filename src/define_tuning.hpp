#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature define_tuning: better values for a few engine defines, set in memory. No script file is shipped, so a mod's
// own defines still load. A value is tuned only while its global still holds the vanilla value: a define a mod
// changed is left as the mod set it.
//
// Two paths cover both ways the DLL can start:
// - tune_loaded_defines: the game already read its defines (the DLL was injected into a running game);
// - the reader hooks: the game reads its defines after the DLL started (a loader that starts it with the game), or
//   reads them again. Each hook calls the engine's reader, then tunes the global it just wrote.
namespace smt {
// The engine's typed define reader: (reader state, section, key, destination global).
using DefineReader = std::uintptr_t(*)(void* reader, const char* section, const char* key, void* destination);

// True when `thunk_code` is the define's 29-byte registration thunk and it names `define.global_rva` and the reader
// of `define.kind`. `thunk_rva` is where that code sits in the image; the hash check is done separately.
bool thunk_names_define(const unsigned char* thunk_code, std::uintptr_t thunk_rva, const DefineTuning& define,
                        const DefineReaders& readers) noexcept;

// True when the build lists defines and the image at `base` holds both readers and every thunk exactly as reviewed,
// each thunk naming its own global and reader. Nothing is written or hooked unless this holds.
bool defines_match(const unsigned char* base, const BuildAdapter& build) noexcept;

// Writes define.tuned into `global` if it holds define.vanilla, atomically. True when it wrote.
bool tune_define(const DefineTuning& define, void* global) noexcept;

// Binds the table to the running image. Call once, before the reader hooks are enabled.
void configure_define_tuning(unsigned char* base, const DefineTuning* defines, std::size_t count) noexcept;
// Tunes every define whose global holds its vanilla value now. Returns how many it wrote.
std::size_t tune_loaded_defines() noexcept;
// Puts the vanilla value back into every define that still holds its tuned value (the multiplayer latch, after the
// reader hooks are disabled). A value a mod set is left alone. Returns how many it wrote.
std::size_t restore_tuned_defines() noexcept;
// How many writes the DLL has made, at start-up and through the reader hooks.
std::size_t tuned_define_writes() noexcept;

// Reader hooks. They call the original reader, then tune the destination if it is one of ours.
std::uintptr_t int32_reader_entry(void* reader, const char* section, const char* key, void* destination);
std::uintptr_t fixed64_reader_entry(void* reader, const char* section, const char* key, void* destination);
// MinHook fills these with the trampolines to the engine's readers.
extern DefineReader original_int32_reader;
extern DefineReader original_fixed64_reader;
}
