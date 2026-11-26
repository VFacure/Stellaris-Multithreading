#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature save_fast_format (Caspar; adopted from stellaris-perf by Yidhar, MIT: save_fast_format). Every number of a
// save file is formatted by the C runtime's printf machinery, reached through two small engine thunks: one sprintf
// and one snprintf. This feature hooks both thunks and writes the few number formats the save uses with plain
// integer-to-decimal code. Every other format, and every case the plain code does not cover, goes to the runtime
// exactly as the thunk sends it.
//
// The text must be identical. When the feature starts, each fast format is compared with the engine's own runtime,
// byte for byte and return value for return value, over a battery of values; a format that differs anywhere is left
// to the runtime for the whole session.
namespace smt {
// The formats written without the runtime, in the order of save_format_text.
constexpr int save_format_count = 7;
const char* save_format_text(int format) noexcept;

// True when both thunks, the routines they call and the runtime's entry hold their reviewed bytes.
bool save_format_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the hooks to the running image and runs the comparison with the runtime. Call once, before the hooks are
// enabled. Returns how many formats matched the runtime and are in use.
int configure_save_format(const unsigned char* base, const SaveFormatLayout& layout) noexcept;
// Whether a format matched the runtime at configuration (tests and diagnostics).
bool save_format_in_use(int format) noexcept;

int sprintf_entry(char* buffer, const char* format, ...);
int snprintf_entry(char* buffer, std::size_t count, const char* format, ...);
}
