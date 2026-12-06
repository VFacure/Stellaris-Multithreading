#pragma once
#include <string>

// The DLL's own files beside it: the one place where the running DLL reads its settings and appends its log lines
// (tools/i3_audit.py allows these calls here only).
namespace smt {
// Appends `line` and a line break to stellaris_mt.log beside this DLL: the loader's start-up log. The loader holds it,
// shared and append-only, until SMT_Initialize returns, so the start-up lines land between its own; it has closed it
// by the time the game runs. Opened, written and closed per line; a line that cannot be written is dropped.
void append_dll_log(const char* line) noexcept;
// The same for another log file beside this DLL (the script watch's stellaris_mt_script.log).
void append_dll_file_line(const wchar_t* file_name, const char* line) noexcept;

// The full path of `file_name` in this DLL's folder (260 characters at most). False when it does not fit.
bool dll_file_path(const wchar_t* file_name, wchar_t (&path)[260]) noexcept;

// Reads stellaris_mt.ini beside this DLL into `text`. False when it is missing, unreadable or larger than 64 KB, and
// always after ignore_dll_settings: the stable start reads no settings file, so every section keeps its defaults.
bool read_dll_settings(std::string& text) noexcept;
void ignore_dll_settings() noexcept;
// Reads another file beside this DLL (the texture read-ahead's list). False when it is missing, unreadable or `limit`
// bytes or larger.
bool read_dll_file(const wchar_t* file_name, std::string& text, std::size_t limit) noexcept;
// Writes a file beside this DLL whole, replacing it (the texture read-ahead's list, without the paths gone).
bool replace_dll_file(const wchar_t* file_name, const std::string& text) noexcept;
// Keeps a log beside this DLL under `limit` bytes: once it has reached `limit`, its text replaces `previous` (one older
// file is kept) and the log starts empty. True when it rotated.
bool rotate_dll_file(const wchar_t* file_name, const wchar_t* previous, unsigned long long limit) noexcept;
}
