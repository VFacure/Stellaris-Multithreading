#pragma once
#include <cstddef>
#include <cstdint>

namespace smt {
// Only the fields used by the recovered equality routine are modeled.
// The first 16 bytes remain opaque; this type does not own engine memory.
struct EngineString {
    std::byte opaque[16];
    union { char small[16]; const char* pointer; } storage;
    std::uint64_t length;
    std::uint64_t capacity;
    const char* data() const noexcept { return capacity < 16 ? storage.small : storage.pointer; }
};
static_assert(sizeof(EngineString) == 48);
static_assert(offsetof(EngineString, storage) == 16);
static_assert(offsetof(EngineString, length) == 32);
static_assert(offsetof(EngineString, capacity) == 40);

// Same sign-normalized {-1,0,1} return contract as the recovered engine routine.
int compare_bytes(const void* left, const void* right, std::size_t count) noexcept;
bool equal_strings(const EngineString* left, const EngineString* right) noexcept;
}
