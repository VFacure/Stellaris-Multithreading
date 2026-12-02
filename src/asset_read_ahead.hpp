#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Feature asset_read_ahead (second mask word, bit 34; research/Stutter Fixes.md): the texture files the engine loads on
// demand are read again, ahead of need, at the next start, on a background thread at low I/O priority; and every texture
// load on the main thread is timed and logged.
//
// Why it is exact. The engine's texture file load (texturehandler.cpp) opens the file through its virtual file system
// (PhysFS underneath), reads it whole, decodes it and creates the device texture. The read-ahead does only the first
// two steps, through the engine's own open, length, read and close, into a buffer it throws away: what it leaves behind
// is the operating system's cache of those files, so the engine's own read of the same file later comes from memory
// instead of the disk. Nothing the engine keeps is touched; the decode, the device texture and the draw are the engine's,
// unchanged. The load's detour only times the engine's routine and notes the path it was given.
//
// The list. stellaris_mt_textures.log beside the DLL holds the paths of the textures loaded after a game state existed
// (the on-demand loads: ships, planets, portraits, effects), one per line. A new path is appended as it is first loaded;
// at the end of a read-ahead the file is written again without the paths that no longer open (a mod removed).
namespace smt {
// True when the four routines hold their reviewed bytes.
bool asset_read_ahead_match(const unsigned char* base, const AssetReadAheadLayout& layout) noexcept;
// Binds the engine routines and reads the list. Call before the detour is enabled.
void configure_asset_read_ahead(const unsigned char* base, const AssetReadAheadLayout& layout) noexcept;
// The texture load's detour (five arguments, returns the device texture or null) and the slot for MinHook's trampoline.
void* asset_texture_load_detour() noexcept;
void** asset_texture_load_original() noexcept;
// Stops a read-ahead still running between files (the multiplayer latch turns the features off).
void stop_asset_read_ahead() noexcept;

// Exposed for the tests.
struct AssetFileCalls {
    void* (*open)(const char* path, int mode) = nullptr;
    std::int64_t (*read)(void* file, void* buffer, std::uint64_t size) = nullptr;
    void (*close)(void* holder) = nullptr;
};
// The holder the engine's close takes: the open's result, then an empty engine string (kind 0, capacity 15).
struct alignas(8) AssetFileHolder {
    void* file = nullptr;
    std::uint32_t kind = 0, pad = 0;
    std::uint64_t reserved = 0;
    char buffer[16]{};
    std::uint64_t size = 0, capacity = 15;
};
static_assert(sizeof(AssetFileHolder) == 0x38, "the engine's file holder");
// The largest file the engine's texture load reads (0x2c00000); a larger one is not read ahead either.
inline constexpr std::uint64_t asset_file_limit = 0x2c00000;
// At most this many paths are kept.
inline constexpr std::size_t asset_list_limit = 50000;
// At most this many bytes are read ahead per start (the list's first paths first): the system's file cache is not
// flooded on a playset with tens of gigabytes of textures.
inline constexpr std::uint64_t asset_read_limit = 2ull << 30;
struct AssetReadAheadResult { std::size_t files = 0, missing = 0, skipped = 0; std::uint64_t bytes = 0; bool limited = false; };
// Reads each path through `calls` until `byte_limit` bytes are read; a path that does not open is reported in
// `missing_paths`.
AssetReadAheadResult read_ahead_paths(const std::vector<std::string>& paths, const AssetFileCalls& calls,
                                      const volatile long* stop, std::vector<std::string>* missing_paths,
                                      std::uint64_t byte_limit = asset_read_limit) noexcept;
// One line of the list: printable, no separators, a relative path with a texture's extension.
bool asset_path_acceptable(const char* path, std::size_t length) noexcept;
// Splits the list file's text into its acceptable, distinct paths, in order, at most asset_list_limit.
std::vector<std::string> parse_asset_list(const std::string& text);
// The characters of an MSVC std::string at `string` (its buffer or its pointer by capacity), and its length.
const char* engine_string_chars(const void* string, std::size_t* length) noexcept;
}
