#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <string>
#include <vector>

// The installer's work on one game folder: install, uninstall, rollback and status. installer_main.cpp is the
// command line around it; tests/installer_test.cpp drives it on fake game folders.
//
// What it installs, beside stellaris.exe: winmm.dll (the loader), stellaris_mt.dll (the extension) and
// stellaris_mt.ini (the feature choices), plus its own bookkeeping, stellaris_mt_install.txt (the record of what it
// wrote, with hashes) and the stellaris_mt_backup folder. The loader writes stellaris_mt.log there at each game start.
// Nothing else in the folder, and nothing outside it, is touched.
//
// Backups. A file of another program that the install would replace (a foreign winmm.dll, say) is moved to
// stellaris_mt_backup\original and put back by uninstall; the install refuses such a file unless asked to replace it.
// An upgrade moves the installed version to stellaris_mt_backup\previous, which rollback restores. Only one previous
// version is kept.
//
// Every operation is all or nothing: it records each move it makes and, on any failure, undoes them in reverse order
// and reports the failure. Nothing is written until every check has passed.
namespace smt::install {
struct PayloadFile { std::wstring name; const unsigned char* data; std::size_t size; };
struct Payload {
    std::string version;
    PayloadFile loader;      // installed as winmm.dll
    PayloadFile extension;   // installed as stellaris_mt.dll
};

struct Environment {
    std::wstring game;                                        // the folder that holds stellaris.exe
    const BuildAdapter* (*identify)(const char* sha256);      // find_build in the installer
    std::wstring system_folder;                               // GetSystemDirectoryW in the installer
    bool (*game_running)(const std::wstring& executable);     // true while that executable runs
    // Where each supported game build's executable is kept (Documents\Paradox Interactive\Stellaris\
    // stellaris_mt_exe_archive in the installer); empty: none is kept.
    std::wstring archive_folder{};
};

// The loader forwards winmm to this folder by absolute path (tools/winmm_def.py).
inline constexpr wchar_t forwarded_system_folder[]=L"C:\\Windows\\System32";

enum Exit : int {
    done=0, usage=2, game_not_found=3, unsupported_build=4, game_running=5, foreign_files=6, not_installed=7,
    io_failure=8, unsupported_system=9, damaged_record=10
};
struct Result {
    int exit=done;
    std::vector<std::wstring> lines;   // what happened, one fact per line, for the player
};

Result install(const Environment& environment, const Payload& payload, bool replace_foreign);
Result uninstall(const Environment& environment);
Result rollback(const Environment& environment);
Result status(const Environment& environment, const Payload& payload);

// Steam's libraryfolders.vdf: every library "path" it lists, in file order, with escaped backslashes undone.
std::vector<std::wstring> steam_library_paths(const std::string& vdf);
}
