#pragma once
#include <windows.h>
#include <cstddef>
#include "build_adapter.hpp"

namespace smt {
bool sha256_memory(const void* data, std::size_t size, char (&hex)[65]) noexcept;
bool sha256_file(const wchar_t* path, char (&hex)[65]) noexcept;
// The adapter for the running executable when its hash and PE identity match one exactly, else nullptr.
const BuildAdapter* supported_host() noexcept;
bool expected_code(const void* address, std::size_t size, const char* digest) noexcept;
// True when [address, address + size) lies in one committed, executable, readable region (what expected_code reads).
bool executable_range(const void* address, std::size_t size) noexcept;
}
