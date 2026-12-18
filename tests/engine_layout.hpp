#pragma once
// The engine's layouts as the build under test has them, for the stand-in objects the fixture tests build. The tests
// are written with 4.6.0's field offsets, virtual slots and type ids, which 4.6.1 kept. A later build that moved some of
// them lists each move here, as the diffs of its reviewed routines show it (research/builds/<build>/RECOVERY.md).
// tools/test.ps1 sets SMT_TEST_BUILD, as for P() (ported.hpp). Only the tests' stand-ins read this: the DLL takes every
// layout it uses from the build's adapter.
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace engine_layout {
// Values from `first` to `last` (both seen moved in the build's routine diffs) move by `by`.
struct Move { std::uint64_t first = 0, last = 0; std::int64_t by = 0; };
struct Build { const char* id; Move country, country_ai, object_slot, type_id; };
inline constexpr Build builds[] = {
    // 4.6.2: the country grew 0x40 bytes at 0x28f0 (its size 0x3c48 to 0x3c88); the country AI's fields from 0x478 to
    // 0x560 moved +0x20; the game objects' vtable lost two slots before 0x1d0; one engine type id was inserted before
    // 0x2a39.
    {"4_6_2_acacab22", {0x28f0, 0x3c48, 0x40}, {0x478, 0x560, 0x20}, {0x1d0, 0x370, -0x10}, {0x2a39, 0x468a, 1}},
};

inline const Build* current() {
    static const char* id = std::getenv("SMT_TEST_BUILD");
    if (!id) return nullptr;
    for (const auto& b : builds) if (!std::strcmp(b.id, id)) return &b;
    return nullptr;
}
inline std::uint64_t moved(std::uint64_t value, Move Build::*which) {
    const Build* b = current();
    if (!b) return value;
    const Move& m = b->*which;
    return value >= m.first && value <= m.last ? static_cast<std::uint64_t>(static_cast<std::int64_t>(value) + m.by) : value;
}
}

// A country field, a country AI field, a game object's virtual slot (its byte offset in the vtable) and an engine type
// id, each as 4.6.0 has it, as the build under test has it.
inline std::uint32_t country_field(std::uint64_t offset) { return static_cast<std::uint32_t>(engine_layout::moved(offset, &engine_layout::Build::country)); }
inline std::uint32_t country_ai_field(std::uint64_t offset) { return static_cast<std::uint32_t>(engine_layout::moved(offset, &engine_layout::Build::country_ai)); }
inline std::uint32_t object_slot(std::uint64_t offset) { return static_cast<std::uint32_t>(engine_layout::moved(offset, &engine_layout::Build::object_slot)); }
inline std::uint32_t type_id(std::uint64_t id) { return static_cast<std::uint32_t>(engine_layout::moved(id, &engine_layout::Build::type_id)); }
