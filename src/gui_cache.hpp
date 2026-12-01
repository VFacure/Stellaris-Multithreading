#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// What the GUI answer caches share (the second agent: fleet_power_cache.hpp, fleet_upgrade_cache.hpp). Each one hooks an engine
// function the in-game GUI calls every frame and answers from a short-lived cache only the calls that return into the
// build's reviewed GUI call sites, on the thread that runs the GUI. Every other caller gets the engine's computation.
namespace smt {
// The return addresses of a build's reviewed GUI call sites in the running image (each site is a 5-byte call).
class GuiSites {
public:
    static constexpr std::size_t capacity = 64;
    void bind(const unsigned char* base, const GuiCallSite* sites, std::size_t count) noexcept;
    bool contains(std::uintptr_t return_address) const noexcept;
private:
    std::uintptr_t returns_[capacity]{};
    std::size_t count_ = 0;
};

// True when every site lies inside its routine, the routine holds exactly its reviewed bytes, and the site is a call
// to `target`.
bool gui_sites_match(const unsigned char* base, const GuiCallSite* sites, std::size_t count, std::uintptr_t target) noexcept;

// The GUI runs on one thread. The first thread that calls from a GUI site owns every GUI cache; other threads are passed
// through, so the caches need no lock. reset_gui_thread is for tests.
bool on_gui_thread() noexcept;
void reset_gui_thread() noexcept;

// Presses and releases of keys and mouse buttons: what can change the game state from the GUI (moving the mouse cannot).
// `epoch` moves with each one; `changed_ms` is when the last one was seen (0 before the first).
struct GuiInput { std::uint64_t epoch; std::uint64_t changed_ms; };
using GuiInputSampler = GuiInput (*)(std::uint64_t now_ms);
// Samples the calling thread's keyboard state and the mouse buttons' "pressed since" bits, at most once a millisecond.
GuiInput sample_gui_input(std::uint64_t now_ms) noexcept;
}
