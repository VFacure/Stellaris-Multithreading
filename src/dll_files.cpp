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

void append_dll_log(const char* line) noexcept { append_dll_file_line(L"stellaris_mt.log", line); }

void append_dll_file_line(const wchar_t* file_name, const char* line) noexcept {
    wchar_t path[MAX_PATH];
    if (!line || !file_name || !beside_dll(file_name, path)) return;
    char text[512];
    const int n = std::snprintf(text, sizeof text, "%s\r\n", line);
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof text) return;
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(file);
}

bool read_dll_settings(std::string& text) noexcept {
    wchar_t path[MAX_PATH];
    if (!beside_dll(L"stellaris_mt.ini", path)) return false;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    constexpr DWORD limit = 65536;
    bool ok = false;
    try {
        text.assign(limit, '\0');
        DWORD got = 0;
        ok = ReadFile(file, text.data(), limit, &got, nullptr) && got < limit;
        text.resize(ok ? got : 0);
    } catch (...) {
        ok = false;
    }
    CloseHandle(file);
    return ok;
}
}
