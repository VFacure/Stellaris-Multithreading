#include "gui_cache.hpp"
#include "build_guard.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cstring>
#include <initializer_list>

namespace smt {
namespace {
std::atomic<DWORD> owner{0};
}

void GuiSites::bind(const unsigned char* base, const GuiCallSite* sites, std::size_t count) noexcept {
    count_ = count < capacity ? count : capacity;
    for (std::size_t i = 0; i < count_; ++i) returns_[i] = reinterpret_cast<std::uintptr_t>(base) + sites[i].site + 5;
}

bool GuiSites::contains(std::uintptr_t return_address) const noexcept {
    for (std::size_t i = 0; i < count_; ++i) if (returns_[i] == return_address) return true;
    return false;
}

bool gui_sites_match(const unsigned char* base, const GuiCallSite* sites, std::size_t count, std::uintptr_t target) noexcept {
    if (!count || count > GuiSites::capacity) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& site = sites[i];
        if (site.site < site.routine.rva || site.site + 5 > site.routine.rva + site.routine.size ||
            !expected_code(base + site.routine.rva, site.routine.size, site.routine.sha256))
            return false;
        std::int32_t displacement;
        std::memcpy(&displacement, base + site.site + 1, 4);
        // The routine's hash already fixes the opcode; this ties the reviewed site offset to the hooked function.
        if (site.site + 5 + static_cast<std::intptr_t>(displacement) != target) return false;
    }
    return true;
}

bool on_gui_thread() noexcept {
    const DWORD me = GetCurrentThreadId();
    DWORD current = owner.load(std::memory_order_relaxed);
    if (current == 0 && owner.compare_exchange_strong(current, me)) return true;
    return current == me;
}

void reset_gui_thread() noexcept { owner = 0; }

GuiInput sample_gui_input(std::uint64_t now_ms) noexcept {
    // Per thread: only the GUI thread asks, and its message queue is the one whose keyboard state this reads.
    thread_local std::uint64_t epoch = 1, changed = 0, sampled = 0, keys = 0;
    if (now_ms != sampled) {
        sampled = now_ms;
        BYTE state[256];
        if (GetKeyboardState(state)) {
            std::uint64_t down = 1469598103934665603ull;
            for (const BYTE k : state) down = (down ^ static_cast<std::uint64_t>(k & 0x80)) * 1099511628211ull;
            bool pressed = false;
            for (const int button : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON}) pressed |= (GetAsyncKeyState(button) & 1) != 0;
            if (keys == 0) {
                keys = down;          // the first sample is the starting point, not a change
            } else if (down != keys || pressed) {
                keys = down;
                ++epoch;
                changed = now_ms;
            }
        }
    }
    return {epoch, changed};
}
}
