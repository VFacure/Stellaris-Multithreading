#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature save_fast_writer (Caspar; adopted from stellaris-perf by Yidhar, MIT: save_fast_writer). A save is written
// as text by one thread while the game waits. Every piece of it (indentation, key, "=", value, newline) is copied
// into a temporary token, measured with strlen, sent through two virtual calls and a size query, and lands in the
// blob append routine, usually for one to a few bytes. This feature writes the same bytes straight into the memory
// file's blob.
//
// One rule decides every fast path: the whole operation is taken only when each write the engine would make is an
// append inside the capacity of a plain memory file over a blob, by a text writer. Then the engine's result is those
// bytes at the end of the blob with the size and the position advanced, and that is what the hook does. Anything
// else runs the engine's routine untouched: a binary writer, a file of another class, a file over a fixed buffer, a
// position that is not the end, a blob that has to grow, a string that needs escaping, the fixed-point token, a
// token table the engine is about to rebuild.
//
// The hooks hold no state of their own, so writers on different threads do not meet here.
namespace smt {
// True when every routine the feature hooks, calls or relies on holds its reviewed bytes.
bool save_writer_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the hooks to the running image. Call once, before any of them is enabled.
void configure_save_writer(const unsigned char* base, const SaveWriterLayout& layout) noexcept;

using WriteData = void (*)(void* file, const void* data, std::int32_t count);
using WriteToken = void (*)(void* writer, std::int32_t id);
using WriteIndent = void (*)(void* writer);
using WriteKey = void (*)(void* writer, const void* string);
// The two flags are bytes the engine tests against zero; they travel on unchanged.
using WriteString = void (*)(void* writer, const char* text, std::uint8_t no_end_of_line, std::uint8_t unquoted);
extern WriteData original_write_data;
extern WriteToken original_write_token;
extern WriteIndent original_write_indent;
extern WriteKey original_write_key;
extern WriteString original_write_string;
void write_data_entry(void* file, const void* data, std::int32_t count);
void write_token_entry(void* writer, std::int32_t id);
void write_indent_entry(void* writer);
void write_key_entry(void* writer, const void* string);
void write_string_entry(void* writer, const char* text, std::uint8_t no_end_of_line, std::uint8_t unquoted);
}
