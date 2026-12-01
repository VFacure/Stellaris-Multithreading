#pragma once
// P(address): an engine address the test names as 4.6.0 has it, at its place in the build under test (tools/test.ps1 sets
// SMT_TEST_BUILD; tests/ported_addresses.generated.hpp holds each later build's places). The address itself on 4.6.0.
#include "ported_addresses.generated.hpp"
#include <cstdint>
#include <cstdlib>

inline std::uint64_t P(std::uint64_t address) {
    static const char* build = std::getenv("SMT_TEST_BUILD");
    return ported::address(build, address);
}
