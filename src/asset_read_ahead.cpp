#include "asset_read_ahead.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include "game_epoch.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <unordered_set>
#include "feature_activity.hpp"

namespace smt {
namespace {
constexpr const wchar_t* list_file = L"stellaris_mt_textures.log";
using TextureLoad = void* (*)(void*, void*, void*, void*, void*);

void* texture_load_original = nullptr;
AssetFileCalls engine_calls;
DWORD main_thread = 0;

// The list: the paths read at start (the read-ahead's work) and every path known this process (read or recorded).
SRWLOCK list_lock = SRWLOCK_INIT;
std::vector<std::string>* start_paths = nullptr;
std::unordered_set<std::string>* known = nullptr;
volatile long started = 0;
// The 30-day activity summary (feature_activity.hpp): files read ahead at start (none in the first session, which only
// records), paths recorded for the next start, and the files it could not read.
ActivityCounter activity{"asset_read_ahead", Feature2::asset_read_ahead,
                         {{activity_work, "texture files read ahead"}, {activity_work, "paths recorded for the next start"},
                          {activity_declined, "no longer found"}, {activity_declined, "too large"}}};
volatile long stop_requested = 0;

// Main-thread load times, summed per minute of wall clock.
LARGE_INTEGER frequency{};
std::int64_t window_start = 0, window_ticks = 0, worst_ticks = 0;
std::uint32_t window_loads = 0;
char worst_path[160]{};

std::int64_t now_ticks() noexcept { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
double ms(std::int64_t ticks) noexcept { return frequency.QuadPart ? 1000.0 * static_cast<double>(ticks) / static_cast<double>(frequency.QuadPart) : 0.0; }

void note_path(const char* path, std::size_t length) noexcept {
    if (!asset_path_acceptable(path, length)) return;
    AcquireSRWLockExclusive(&list_lock);
    try {
        if (known && known->size() < asset_list_limit && known->emplace(path, length).second) {
            activity.add(1);
            char line[300];
            std::memcpy(line, path, length);
            line[length] = 0;
            append_dll_file_line(list_file, line);
        }
    } catch (...) {
    }
    ReleaseSRWLockExclusive(&list_lock);
}

void log_window(std::int64_t now) noexcept {
    if (window_loads) {
        char line[400];
        std::snprintf(line, sizeof line, "asset loads on the main thread, last %.0f s: %u texture files in %.1f ms; slowest %.1f ms (%s)",
                      ms(now - window_start) / 1000.0, window_loads, ms(window_ticks), ms(worst_ticks), worst_path);
        append_dll_log(line);
    }
    window_start = now;
    window_ticks = worst_ticks = 0;
    window_loads = 0;
    worst_path[0] = 0;
}

DWORD WINAPI read_ahead_thread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    const std::int64_t t0 = now_ticks();
    std::vector<std::string> missing;
    AssetReadAheadResult r;
    try {
        r = read_ahead_paths(*start_paths, engine_calls, &stop_requested, &missing);
    } catch (...) {
    }
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    activity.add(0, r.files);
    activity.add(2, r.missing);
    activity.add(3, r.skipped);
    char line[300];
    std::snprintf(line, sizeof line, "asset read-ahead: %zu of %zu texture files, %.1f MB in %.1f s on a background thread; %zu no longer "
                  "found, %zu too large%s%s", r.files, start_paths->size(), static_cast<double>(r.bytes) / 1048576.0,
                  ms(now_ticks() - t0) / 1000.0, r.missing, r.skipped, stop_requested ? "; stopped early" : "",
                  r.limited ? "; stopped at the 2 GB limit" : "");
    append_dll_log(line);
    if (!missing.empty()) {
        // The list again without the paths that no longer open, with every path known now.
        AcquireSRWLockExclusive(&list_lock);
        try {
            for (const auto& m : missing) known->erase(m);
            std::string text;
            for (const auto& p : *start_paths)
                if (known->count(p)) { text += p; text += "\r\n"; }
            std::unordered_set<std::string> listed(start_paths->begin(), start_paths->end());
            for (const auto& p : *known)
                if (!listed.count(p)) { text += p; text += "\r\n"; }
            replace_dll_file(list_file, text);
        } catch (...) {
        }
        ReleaseSRWLockExclusive(&list_lock);
    }
    return 0;
}

void* texture_load_detour(void* handler, void* record, void* entry, void* options, void* sink) {
    if (!InterlockedCompareExchange(&started, 1, 0) && start_paths && !start_paths->empty()) {
        // The first texture load: the file system is mounted. The list is read on a thread of its own.
        HANDLE thread = CreateThread(nullptr, 0, read_ahead_thread, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    }
    const bool on_main = GetCurrentThreadId() == main_thread;
    const std::int64_t t0 = on_main ? now_ticks() : 0;
    void* texture = reinterpret_cast<TextureLoad>(texture_load_original)(handler, record, entry, options, sink);
    std::size_t length = 0;
    const char* path = engine_string_chars(static_cast<const unsigned char*>(entry) + 0x10, &length);
    if (game_epoch() > 1) {
        if (texture) note_path(path, length);
        if (on_main) {
            const std::int64_t now = now_ticks(), took = now - t0;
            if (!window_start) window_start = now;
            ++window_loads;
            window_ticks += took;
            if (took > worst_ticks) {
                worst_ticks = took;
                const std::size_t n = length < sizeof worst_path - 1 ? length : sizeof worst_path - 1;
                if (asset_path_acceptable(path, length)) { std::memcpy(worst_path, path, n); worst_path[n] = 0; }
            }
            if (ms(now - window_start) >= 60000.0) log_window(now);
        }
    }
    return texture;
}
}

const char* engine_string_chars(const void* string, std::size_t* length) noexcept {
    const auto* s = static_cast<const unsigned char*>(string);
    std::uint64_t size = 0, capacity = 0;
    std::memcpy(&size, s + 0x10, 8);
    std::memcpy(&capacity, s + 0x18, 8);
    const char* chars = reinterpret_cast<const char*>(s);
    if (capacity >= 16) std::memcpy(&chars, s, 8);
    *length = static_cast<std::size_t>(size);
    return chars;
}

bool asset_path_acceptable(const char* path, std::size_t length) noexcept {
    if (!path || length < 5 || length > 259) return false;
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(path[i]);
        if (c < 0x20 || c > 0x7e || c == '"' || c == '|' || c == '<' || c == '>' || c == '*' || c == '?') return false;
    }
    if (path[0] == '/' || path[0] == '\\' || std::memchr(path, ':', length)) return false;
    // A texture: the loader's own formats.
    const char* dot = nullptr;
    for (std::size_t i = 0; i < length; ++i) if (path[i] == '.') dot = path + i;
    if (!dot) return false;
    const std::size_t ext = length - static_cast<std::size_t>(dot - path);
    auto is = [&](const char* e) { return ext == std::strlen(e) && _strnicmp(dot, e, ext) == 0; };
    return is(".dds") || is(".tga") || is(".png");
}

std::vector<std::string> parse_asset_list(const std::string& text) {
    std::vector<std::string> paths;
    std::unordered_set<std::string> seen;
    std::size_t at = 0;
    while (at < text.size() && paths.size() < asset_list_limit) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::size_t stop = end;
        if (stop > at && text[stop - 1] == '\r') --stop;
        if (asset_path_acceptable(text.data() + at, stop - at)) {
            std::string p = text.substr(at, stop - at);
            if (seen.insert(p).second) paths.push_back(std::move(p));
        }
        at = end + 1;
    }
    return paths;
}

AssetReadAheadResult read_ahead_paths(const std::vector<std::string>& paths, const AssetFileCalls& calls,
                                      const volatile long* stop, std::vector<std::string>* missing_paths,
                                      std::uint64_t byte_limit) noexcept {
    AssetReadAheadResult result;
    if (!calls.open || !calls.read || !calls.close) return result;
    void* buffer = nullptr;
    std::uint64_t capacity = 0;
    for (const auto& path : paths) {
        if (stop && *stop) break;
        if (result.bytes >= byte_limit) { result.limited = true; break; }
        AssetFileHolder holder;
        holder.file = calls.open(path.c_str(), 0);
        if (!holder.file) {
            ++result.missing;
            if (missing_paths) { try { missing_paths->push_back(path); } catch (...) {} }
            continue;
        }
        // io = **holder; io->length(io): the PhysFS layout the engine's own load uses.
        void* file = *static_cast<void**>(holder.file);
        void* io = file ? *static_cast<void**>(file) : nullptr;
        std::int64_t size = -1;
        if (io) {
            auto length = *reinterpret_cast<std::int64_t (**)(void*)>(static_cast<unsigned char*>(io) + 0x30);
            if (length) size = length(io);
        }
        if (size <= 0 || static_cast<std::uint64_t>(size) > asset_file_limit) {
            ++result.skipped;
        } else {
            if (static_cast<std::uint64_t>(size) > capacity) {
                std::free(buffer);
                capacity = (static_cast<std::uint64_t>(size) + 0xffff) & ~std::uint64_t{0xffff};
                buffer = std::malloc(static_cast<std::size_t>(capacity));
                if (!buffer) capacity = 0;
            }
            if (buffer) {
                calls.read(file, buffer, static_cast<std::uint64_t>(size));
                ++result.files;
                result.bytes += static_cast<std::uint64_t>(size);
            }
        }
        calls.close(&holder);
    }
    std::free(buffer);
    return result;
}

bool asset_read_ahead_match(const unsigned char* base, const AssetReadAheadLayout& layout) noexcept {
    for (const Routine* r : {&layout.texture_load, &layout.file_open, &layout.file_read, &layout.file_close})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return true;
}

void configure_asset_read_ahead(const unsigned char* base, const AssetReadAheadLayout& layout) noexcept {
    QueryPerformanceFrequency(&frequency);
    main_thread = GetCurrentThreadId();
    engine_calls.open = reinterpret_cast<void* (*)(const char*, int)>(const_cast<unsigned char*>(base) + layout.file_open.rva);
    engine_calls.read = reinterpret_cast<std::int64_t (*)(void*, void*, std::uint64_t)>(const_cast<unsigned char*>(base) + layout.file_read.rva);
    engine_calls.close = reinterpret_cast<void (*)(void*)>(const_cast<unsigned char*>(base) + layout.file_close.rva);
    try {
        start_paths = new std::vector<std::string>;
        known = new std::unordered_set<std::string>;
        std::string text;
        if (read_dll_file(list_file, text, 8u << 20)) *start_paths = parse_asset_list(text);
        known->insert(start_paths->begin(), start_paths->end());
    } catch (...) {
    }
}

void* asset_texture_load_detour() noexcept { return reinterpret_cast<void*>(&texture_load_detour); }
void** asset_texture_load_original() noexcept { return &texture_load_original; }
void stop_asset_read_ahead() noexcept { InterlockedExchange(&stop_requested, 1); }
}
