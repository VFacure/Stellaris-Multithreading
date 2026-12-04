#include "tooltip_cache.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include "weekly_ai.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cstring>
#include <string>

namespace smt {
namespace {
// The most strings a tooltip of any reviewed build has; the generator enforces it.
constexpr std::uint32_t max_strings = 8;
constexpr std::size_t max_state = 64;

std::uint64_t tick_ms() { return GetTickCount64(); }

using Getter = void* (*)(void* object);
using Provide = bool (*)(void* provider, void* object, void* tip);
using Assign = void* (*)(void* cstring, const char* chars, std::size_t length);
using MousePosition = std::int32_t* (*)(void* input, std::int32_t* point);

// Written by configure_tooltip_cache before the sites are redirected; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout date{};
TooltipCacheLayout bound{};
Assign assign = nullptr;
TooltipClock clock_ms = &tick_ms;
GuiInputSampler input_now = &sample_gui_input;

bool engine_cursor(std::int32_t* x, std::int32_t* y) {
    void* idler = *reinterpret_cast<void* const volatile*>(image + bound.idler_global_rva);
    void* device = idler ? *reinterpret_cast<void* const volatile*>(static_cast<const unsigned char*>(idler) + bound.input_offset) : nullptr;
    if (!device) return false;
    std::int32_t point[2] = {};
    const auto* table = *reinterpret_cast<const unsigned char* const*>(device);
    (*reinterpret_cast<const MousePosition*>(table + bound.mouse_slot_offset))(device, point);
    *x = point[0];
    *y = point[1];
    return true;
}
TooltipCursor cursor_now = &engine_cursor;

// What a provider left in the tooltip, and what it returned, and what it was an answer to. Only the GUI thread
// touches an entry.
struct Entry {
    bool valid = false;
    const void* provider = nullptr;
    const void* function = nullptr;
    const void* object = nullptr;
    const void* object_class = nullptr;
    std::size_t before[max_strings] = {};
    std::int32_t day = 0, x = 0, y = 0;
    std::uint64_t epoch = 0, built = 0;
    std::string text[max_strings];
    unsigned char state[max_state] = {};
    bool result = false;
};
Entry handler_entry, idler_entry;
std::atomic<std::uint64_t> kept{0}, computed{0}, passed{0};

template<class T> T load(const void* at) noexcept { return *static_cast<const volatile T*>(at); }

// An engine CString keeps an MSVC string at `text_offset`: 16 bytes of inline text or a pointer, then the size and
// the capacity. The text is inline while the capacity is below 16.
unsigned char* string_at(void* tip, std::uint32_t i) noexcept {
    return static_cast<unsigned char*>(tip) + i * bound.string_size;
}
std::size_t text_size(void* tip, std::uint32_t i) noexcept { return load<std::size_t>(string_at(tip, i) + bound.text_offset + 0x10); }
const char* text_data(void* tip, std::uint32_t i) noexcept {
    const unsigned char* text = string_at(tip, i) + bound.text_offset;
    return load<std::size_t>(text + 0x18) >= 16 ? load<const char*>(text) : reinterpret_cast<const char*>(text);
}

bool capture(Entry& e, void* tip, bool result) noexcept {
    try {
        for (std::uint32_t i = 0; i < bound.strings; ++i) e.text[i].assign(text_data(tip, i), text_size(tip, i));
    } catch (...) {
        return false;
    }
    std::memcpy(e.state, static_cast<const unsigned char*>(tip) + bound.state_offset, bound.state_size);
    e.result = result;
    return true;
}

void restore(const Entry& e, void* tip) noexcept {
    for (std::uint32_t i = 0; i < bound.strings; ++i) assign(string_at(tip, i), e.text[i].data(), e.text[i].size());
    std::memcpy(static_cast<unsigned char*>(tip) + bound.state_offset, e.state, bound.state_size);
}

const void* provider_function(const void* provider, std::size_t slot_offset) noexcept {
    const auto* table = *static_cast<const unsigned char* const*>(provider);
    return *reinterpret_cast<const void* const*>(table + slot_offset);
}

__attribute__((noinline)) bool answer(Entry& e, void* provider, std::size_t slot_offset, void* object, void* tip) {
    const auto function = reinterpret_cast<Provide>(const_cast<void*>(provider_function(provider, slot_offset)));
    std::int32_t day = -1, x = 0, y = 0;
    if (!tip || (day = engine_day(image, date)) < 0 || !on_gui_thread() || !cursor_now(&x, &y)) {
        passed.fetch_add(1, std::memory_order_relaxed);
        return function(provider, object, tip);
    }
    const std::uint64_t now = clock_ms();
    const GuiInput input = input_now(now);
    const bool settled = input.changed_ms == 0 || now - input.changed_ms >= bound.settle_ms;
    const void* object_class = object ? *static_cast<void* const*>(object) : nullptr;
    std::size_t before[max_strings] = {};
    for (std::uint32_t i = 0; i < bound.strings; ++i) before[i] = text_size(tip, i);
    // Nothing is stored while unsettled, and an entry from before the last input carries an older epoch, so a kept
    // entry is always one built at least settle_ms after the last input.
    if (e.valid && e.provider == provider && e.function == reinterpret_cast<const void*>(function) &&
        e.object == object && e.object_class == object_class && e.day == day && e.epoch == input.epoch &&
        e.x == x && e.y == y && !std::memcmp(e.before, before, sizeof before) && now >= e.built &&
        now - e.built < bound.max_age_ms) {
        restore(e, tip);
        kept.fetch_add(1, std::memory_order_relaxed);
        return e.result;
    }
    const bool result = function(provider, object, tip);
    computed.fetch_add(1, std::memory_order_relaxed);
    e.valid = settled && capture(e, tip, result);
    if (!e.valid) return result;
    e.provider = provider; e.function = reinterpret_cast<const void*>(function); e.object = object;
    e.object_class = object_class; std::memcpy(e.before, before, sizeof before);
    e.day = day; e.x = x; e.y = y; e.epoch = input.epoch; e.built = now;
    return result;
}

// The stand-in handler: Update calls its slot 0 (GetToolTip) right after the getter returned it, on the same thread.
bool stand_in_get_tooltip(void* self, void* object, void* tip);
const void* const stand_in_table[1] = {reinterpret_cast<const void*>(&stand_in_get_tooltip)};
struct StandIn { const void* const* table; } stand_in{stand_in_table};
void* current_handler = nullptr;   // the hovered object's own handler, from the getter to that one call

bool stand_in_get_tooltip(void*, void* object, void* tip) {
    return answer(handler_entry, current_handler, 0, object, tip);
}

bool site_is(const unsigned char* base, std::uintptr_t site, std::uint32_t slot, const Routine& routine) noexcept {
    return site >= routine.rva && site + call_redirect_length <= routine.rva + routine.size && is_indirect_call(base + site, slot);
}
}

bool tooltip_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& t = build.tooltip_cache;
    if (!t.update.size || !t.assign.size || !t.reset.size || !t.max_age_ms || !t.strings || t.strings > max_strings ||
        t.state_size > max_state || t.state_offset != t.strings * t.string_size)
        return false;
    return expected_code(base + t.update.rva, t.update.size, t.update.sha256) &&
           expected_code(base + t.assign.rva, t.assign.size, t.assign.sha256) &&
           expected_code(base + t.reset.rva, t.reset.size, t.reset.sha256) &&
           site_is(base, t.handler_site, t.handler_slot_offset, t.update) &&
           site_is(base, t.idler_site, t.build_slot_offset, t.update) &&
           site_is(base, t.mouse_site, t.mouse_slot_offset, t.update);
}

void configure_tooltip_cache(const unsigned char* base, const WeeklyAiLayout& date_layout, const TooltipCacheLayout& layout,
                             TooltipClock clock, GuiInputSampler input, TooltipCursor cursor) noexcept {
    image = base;
    date = date_layout;
    bound = layout;
    assign = reinterpret_cast<Assign>(const_cast<unsigned char*>(base) + layout.assign.rva);
    clock_ms = clock ? clock : &tick_ms;
    input_now = input ? input : &sample_gui_input;
    cursor_now = cursor ? cursor : &engine_cursor;
    handler_entry.valid = idler_entry.valid = false;
    current_handler = nullptr;
    kept = 0; computed = 0; passed = 0;
}

void* tooltip_handler_site(void* object) {
    const auto getter = reinterpret_cast<Getter>(const_cast<void*>(provider_function(object, bound.handler_slot_offset)));
    void* handler = getter(object);
    if (!handler || !on_gui_thread()) return handler;
    current_handler = handler;
    return &stand_in;
}

bool tooltip_idler_site(void* idler, void* object, void* tip) {
    return answer(idler_entry, idler, bound.build_slot_offset, object, tip);
}

bool prepare_tooltip_redirects(unsigned char* handler_site, unsigned char* idler_site, const TooltipCacheLayout& layout,
                               CallRedirect out[2]) noexcept {
    const CallSiteTarget targets[2] = {
        {handler_site, layout.handler_slot_offset, reinterpret_cast<const void*>(&tooltip_handler_site)},
        {idler_site, layout.build_slot_offset, reinterpret_cast<const void*>(&tooltip_idler_site)}};
    return prepare_call_redirects(targets, 2, out);
}

std::uint64_t tooltip_cache_kept() noexcept { return kept.load(std::memory_order_relaxed); }
std::uint64_t tooltip_cache_computed() noexcept { return computed.load(std::memory_order_relaxed); }
std::uint64_t tooltip_cache_passed() noexcept { return passed.load(std::memory_order_relaxed); }
}

// The activity summary's view of the counts above (feature_activity.hpp). A GUI answer: in a run without a player at
// the mouse it has few chances.
namespace {
void read_tooltip_cache_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    t[0] = smt::tooltip_cache_kept();
    t[1] = smt::tooltip_cache_computed();
    t[2] = smt::tooltip_cache_passed();
}
smt::ActivityCounter tooltip_cache_activity{"tooltip_cache", smt::tooltip_cache,
                                    {{smt::activity_work, "tooltips kept"},
                                     {smt::activity_other, "built and kept"},
                                     {smt::activity_declined, "left to the engine (input moved, or not cacheable)"}},
                                    &read_tooltip_cache_activity};
}
