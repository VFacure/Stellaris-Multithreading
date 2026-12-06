#include "dll_files.hpp"
#include <windows.h>
#include <cstdio>
#include <cstring>

namespace smt {
namespace {
// The full path of `file_name` in this DLL's folder.
bool beside_dll(const wchar_t* file_name, wchar_t (&path)[MAX_PATH]) noexcept {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&beside_dll), &module))
        return false;
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    wchar_t* name = path;
    for (DWORD i = 0; i < length; ++i)
        if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
    const std::size_t needed = std::wcslen(file_name) + 1;
    if (static_cast<std::size_t>(name - path) + needed > MAX_PATH) return false;
    std::memcpy(name, file_name, needed * sizeof(wchar_t));
    return true;
}
}

static_assert(MAX_PATH == 260, "dll_file_path's buffer is MAX_PATH characters");
bool dll_file_path(const wchar_t* file_name, wchar_t (&path)[260]) noexcept { return file_name && beside_dll(file_name, path); }

void append_dll_log(const char* line) noexcept { append_dll_file_line(L"stellaris_mt.log", line); }

void append_dll_file_line(const wchar_t* file_name, const char* line) noexcept {
    wchar_t path[MAX_PATH];
    if (!line || !file_name || !beside_dll(file_name, path)) return;
    std::string text;
    try { (text = line) += "\r\n"; } catch (...) { return; }
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
}

namespace { bool settings_ignored = false; }
void ignore_dll_settings() noexcept { settings_ignored = true; }
bool read_dll_settings(std::string& text) noexcept {
    return !settings_ignored && read_dll_file(L"stellaris_mt.ini", text, 65536);
}

bool read_dll_file(const wchar_t* file_name, std::string& text, std::size_t limit) noexcept {
    wchar_t path[MAX_PATH];
    if (!file_name || !limit || limit > 0x40000000 || !beside_dll(file_name, path)) return false;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    bool ok = false;
    try {
        text.assign(limit, '\0');
        DWORD got = 0;
        ok = ReadFile(file, text.data(), static_cast<DWORD>(limit), &got, nullptr) && got < limit;
        text.resize(ok ? got : 0);
    } catch (...) {
        ok = false;
    }
    CloseHandle(file);
    return ok;
}

bool rotate_dll_file(const wchar_t* file_name, const wchar_t* previous, unsigned long long limit) noexcept {
    wchar_t path[MAX_PATH];
    if (!file_name || !previous || !limit || limit > 0x10000000ull || !beside_dll(file_name, path)) return false;
    HANDLE file = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    const bool sized = GetFileSizeEx(file, &size) != FALSE;
    CloseHandle(file);
    if (!sized || static_cast<unsigned long long>(size.QuadPart) < limit) return false;
    std::string text;
    const unsigned long long room = static_cast<unsigned long long>(size.QuadPart) + 65536;
    if (room > 0x10000000ull || !read_dll_file(file_name, text, static_cast<std::size_t>(room))) return false;
    return replace_dll_file(previous, text) && replace_dll_file(file_name, std::string());
}

bool replace_dll_file(const wchar_t* file_name, const std::string& text) noexcept {
    wchar_t path[MAX_PATH];
    if (!file_name || text.size() > 0x40000000 || !beside_dll(file_name, path)) return false;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
    CloseHandle(file);
    return ok;
}
}
