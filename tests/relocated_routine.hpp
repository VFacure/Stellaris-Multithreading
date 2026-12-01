#pragma once
// Runs a routine extracted from the game outside the game. The bytes are copied into executable memory and each
// external reference is pointed somewhere the test controls: a call or jump to a C++ stub (or to a trap that fails the
// test), a RIP-relative operand to a zeroed 256-byte stand-in for that global. Nothing else is changed, so the
// instructions that run are the engine's own. Used by code_patch_test (and open to any later fixture test).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "ported_addresses.generated.hpp"

namespace relocated {
// kind: 0 call, 1 jump, 2 rip, 3 gs. disp is the offset of the 32-bit displacement inside the routine.
struct External { std::uint32_t kind, offset, disp; std::uint64_t target; };

// The tests name engine addresses as 4.6.0 has them. On a later build (tools/test.ps1 sets SMT_TEST_BUILD to the build
// under test) each is the same routine or global at its place in that build (tests/ported_addresses.generated.hpp).
inline std::uint64_t ported(std::uint64_t base) {
    static const char* build = std::getenv("SMT_TEST_BUILD");
    return ported::address(build, base);
}

[[noreturn]] inline void unexpected_call(std::uint64_t target) {
    std::fprintf(stderr, "FAIL: the routine called an engine function the test did not provide: %#llx\n",
                 static_cast<unsigned long long>(target));
    std::exit(1);
}

class Routine {
public:
    static constexpr std::size_t code_space = 0x10000, thunk_space = 0x10000, data_space = 0x20000, data_slot = 0x100;
    Routine() {
        region_ = static_cast<unsigned char*>(VirtualAlloc(nullptr, code_space + thunk_space + data_space,
                                                           MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        if (!region_) { std::fprintf(stderr, "FAIL: allocate relocation region\n"); std::exit(1); }
    }
    ~Routine() { VirtualFree(region_, 0, MEM_RELEASE); }
    Routine(const Routine&) = delete;
    Routine& operator=(const Routine&) = delete;

    // Calls and jumps to `target` go to `function` (same arguments, Windows x64 ABI).
    void bind(std::uint64_t target, const void* function) { bound_[ported(target)] = function; }
    // The stand-in for the global at `target`.
    unsigned char* data(std::uint64_t target) { return slot(ported(target)); }

private:
    unsigned char* slot(std::uint64_t target) {
        auto found = data_.find(target);
        if (found != data_.end()) return found->second;
        if ((data_.size() + 1) * data_slot > data_space) { std::fprintf(stderr, "FAIL: data space\n"); std::exit(1); }
        unsigned char* slot = region_ + code_space + thunk_space + data_.size() * data_slot;
        data_[target] = slot;
        return slot;
    }

public:
    // Copies `code` (whose first byte was at `rva` in the game) and rewrites every external whose displacement does
    // not lie inside one of the `keep` ranges (routine offsets [first, second)). Returns the entry point.
    unsigned char* load(const unsigned char* code, std::size_t size, std::uint64_t rva, const std::vector<External>& externals,
                        const std::vector<std::pair<std::size_t, std::size_t>>& keep = {}) {
        if (size > code_space) { std::fprintf(stderr, "FAIL: routine too large\n"); std::exit(1); }
        std::memcpy(region_, code, size);
        thunks_ = 0;
        thunk_of_.clear();
        for (const auto& e : externals) {
            bool kept = false;
            for (const auto& range : keep) kept |= e.disp >= range.first && e.disp < range.second;
            if (kept || e.kind == 3) continue;
            std::int32_t old;
            std::memcpy(&old, region_ + e.disp, 4);
            const std::uint64_t end = e.target - static_cast<std::int64_t>(old) - rva;  // instruction end, as an offset
            const unsigned char* destination = e.kind == 2 ? slot(e.target) : thunk(e.target);
            const std::int64_t displacement = destination - (region_ + end);
            if (displacement != static_cast<std::int32_t>(displacement)) { std::fprintf(stderr, "FAIL: reach\n"); std::exit(1); }
            const auto value = static_cast<std::int32_t>(displacement);
            std::memcpy(region_ + e.disp, &value, 4);
        }
        FlushInstructionCache(GetCurrentProcess(), region_, code_space + thunk_space);
        return region_;
    }

private:
    // A thunk loads the target into rcx and calls unexpected_call when nothing is bound, else jumps to the stub.
    unsigned char* thunk(std::uint64_t target) {
        auto found = thunk_of_.find(target);
        if (found != thunk_of_.end()) return found->second;
        unsigned char* at = region_ + code_space + thunks_ * 32;
        if ((thunks_ + 1) * 32 > thunk_space) { std::fprintf(stderr, "FAIL: thunk space\n"); std::exit(1); }
        ++thunks_;
        auto bound = bound_.find(target);
        unsigned char* p = at;
        if (bound == bound_.end()) {
            *p++ = 0x48; *p++ = 0xb9; std::memcpy(p, &target, 8); p += 8;  // mov rcx, target
            const void* trap = reinterpret_cast<const void*>(&unexpected_call);
            *p++ = 0x48; *p++ = 0xb8; std::memcpy(p, &trap, 8); p += 8;    // mov rax, trap
        } else {
            *p++ = 0x48; *p++ = 0xb8; std::memcpy(p, &bound->second, 8); p += 8;  // mov rax, stub
        }
        *p++ = 0xff; *p++ = 0xe0;  // jmp rax
        thunk_of_[target] = at;
        return at;
    }
    unsigned char* region_ = nullptr;
    std::size_t thunks_ = 0;
    std::map<std::uint64_t, const void*> bound_;
    std::map<std::uint64_t, unsigned char*> thunk_of_;
    std::map<std::uint64_t, unsigned char*> data_;
};
}
