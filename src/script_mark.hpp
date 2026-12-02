#pragma once
#include <atomic>
#include <cstdint>

// The script watch's sampled attribution (script_sampler.hpp): which script object the game's main thread is inside.
//
// Each hooked script entry (an event's trigger or run, a scripted trigger, a scripted effect, an on_action) marks the
// calling thread for the length of the engine's call: the object's address and its kind, packed in one 64-bit word
// so a reader never sees half of a change. The previous mark is restored on the way out, so a nested object marks the
// time it runs and its caller gets the rest back. Marking costs two plain stores and no clock.
//
// Only the main thread's mark is read: the sampler thread reads it every millisecond. Every other thread marks its own
// slot, which nothing reads.
namespace smt {
enum class ScriptKind : std::uint8_t { none = 0, event_trigger, event_run, scripted_trigger, scripted_effect, on_action, count };

// The object's address in the low 56 bits (user-space addresses fit in 47), the kind in the top byte.
inline std::uint64_t script_mark_word(const void* object, ScriptKind kind) noexcept {
    return (static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object)) & 0x00ffffffffffffffull) |
           (static_cast<std::uint64_t>(kind) << 56);
}
inline const void* script_mark_object(std::uint64_t word) noexcept {
    return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(word & 0x00ffffffffffffffull));
}
constexpr ScriptKind script_mark_kind(std::uint64_t word) noexcept { return static_cast<ScriptKind>(word >> 56); }

// The calling thread's mark. Each thread's slot is its own; the main thread's address is published once.
std::atomic<std::uint64_t>& script_mark_slot() noexcept;
// True while the sampler runs: the hooks mark only then.
extern std::atomic<bool> script_marks_on;

class ScriptMarkScope {
public:
    ScriptMarkScope(const void* object, ScriptKind kind) noexcept {
        if (!script_marks_on.load(std::memory_order_relaxed)) return;
        slot_ = &script_mark_slot();
        saved_ = slot_->load(std::memory_order_relaxed);
        slot_->store(script_mark_word(object, kind), std::memory_order_relaxed);
    }
    ~ScriptMarkScope() {
        if (slot_) slot_->store(saved_, std::memory_order_relaxed);
    }
    ScriptMarkScope(const ScriptMarkScope&) = delete;
    ScriptMarkScope& operator=(const ScriptMarkScope&) = delete;

private:
    std::atomic<std::uint64_t>* slot_ = nullptr;
    std::uint64_t saved_ = 0;
};
}
