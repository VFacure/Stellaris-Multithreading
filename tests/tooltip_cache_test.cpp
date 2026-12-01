// Feature tooltip_cache (bit 2^26): CTooltipManager::Update, the engine's CString assign and its tooltip reset,
// extracted from the installed executable. The fingerprints are checked at the routines' own RVAs in a fake image.
// Update itself (5 KB of GUI code) is not run: a stand-in driver makes its two provider calls with the very
// instructions Update uses (`call qword ptr [rax + 0x230]` for the hovered object's handler getter, then the handler's
// GetToolTip through `call qword ptr [rax]`, else `call qword ptr [rax + 0x100]`, the idler's BuildToolTip), and the
// production code redirects those two instructions. The engine's own reset clears the tooltip every frame and the
// engine's own assign writes every text, the providers' and the cache's. The policy is checked case by case, then by a
// differential run in which every frame (texts, state, result) must equal the unredirected driver's frame.
// Usage: tooltip_cache_test.exe <build-id> <tooltip_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include "tooltip_cache.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// The stand-in for Update's provider calls: (object or null, idler, tip) -> 1 when a provider returned true.
extern "C" int tip_driver(void* object, void* idler, void* tip);
extern "C" unsigned char tip_driver_handler_site[], tip_driver_idler_site[];
asm(R"(
    .text
    .intel_syntax noprefix
    .globl tip_driver
    .globl tip_driver_handler_site
    .globl tip_driver_idler_site
    .p2align 4
tip_driver:
    push rbx
    push rsi
    push rdi
    sub rsp, 0x20
    mov rbx, rcx
    mov rsi, rdx
    mov rdi, r8
    test rbx, rbx
    je 2f
    mov rax, qword ptr [rbx]
    mov rcx, rbx
tip_driver_handler_site:
    call qword ptr [rax + 0x230]
    test rax, rax
    je 2f
    mov rcx, rax
    mov rax, qword ptr [rcx]
    mov r8, rdi
    mov rdx, rbx
    call qword ptr [rax]
    test al, al
    jne 3f
2:
    mov rcx, rsi
    mov rax, qword ptr [rcx]
    mov r8, rdi
    mov rdx, rbx
tip_driver_idler_site:
    call qword ptr [rax + 0x100]
    test al, al
    jne 3f
    xor eax, eax
    jmp 4f
3:
    mov eax, 1
4:
    add rsp, 0x20
    pop rdi
    pop rsi
    pop rbx
    ret
    .att_syntax prefix
)");

const std::uint64_t rva_memcpy = P(0x21dcc30), rva_allocate = P(0x1cdf750), rva_free = P(0x1d1c5d0);

// ---- the engine's string routines, relocated; the allocator is the test's ----------------------------------------------
using Assign = void* (*)(void*, const char*, std::size_t);
using Reset = void (*)(void*);
static Assign engine_assign = nullptr;
static Reset engine_reset = nullptr;
static int allocations = 0, frees = 0;
static void* test_allocate(void*, std::size_t size) { ++allocations; return std::malloc(size); }
static void test_free(void* p) { ++frees; std::free(p); }

// The static tooltip: four CStrings 0x30 apart (the MSVC string at +0x10), then 16 bytes of state.
alignas(16) static unsigned char tip[0xd0];
static std::string text_of(const unsigned char* t, int i) {
    const unsigned char* s = t + i * 0x30 + 0x10;
    std::size_t size, capacity;
    std::memcpy(&size, s + 0x10, 8);
    std::memcpy(&capacity, s + 0x18, 8);
    const char* data;
    if (capacity >= 16) std::memcpy(&data, s, 8); else data = reinterpret_cast<const char*>(s);
    return std::string(data, size);
}
static void init_tip() {
    std::memset(tip, 0, sizeof tip);
    for (int i = 0; i < 4; ++i) { const std::size_t capacity = 15; std::memcpy(tip + i * 0x30 + 0x28, &capacity, 8); }
}
struct Frame {
    std::string text[4]; unsigned char state[16]; int result;
    bool operator==(const Frame& o) const {
        for (int i = 0; i < 4; ++i) if (text[i] != o.text[i]) return false;
        return result == o.result && !std::memcmp(state, o.state, 16);
    }
};
static Frame read_frame(int result) {
    Frame f;
    for (int i = 0; i < 4; ++i) f.text[i] = text_of(tip, i);
    std::memcpy(f.state, tip + 0xc0, 16);
    f.result = result;
    return f;
}

// ---- the GUI world the providers describe ------------------------------------------------------------------------------
static int world = 0;              // what the providers describe; moves only with an input, a day change or on purpose
static std::int32_t day = 0, cursor_x = 0, cursor_y = 0;
static int handler_calls = 0, idler_calls = 0;
static const void* expected_handler = nullptr;
static bool handler_saw_wrong_self = false;

struct GuiObject { const void* const* table; int id; void* handler; };
struct Handler { const void* const* table; int id; };
struct Idler { const void* const* table; };

static void write_text(int i, const std::string& s) { engine_assign(tip + i * 0x30, s.data(), s.size()); }

static const void* object_with_table[71] = {};
static const void* object_other_class_table[71] = {};
static bool handler_get_tooltip(void* self, void* object, void* t) {
    ++handler_calls;
    if (self != expected_handler) handler_saw_wrong_self = true;
    check(t == tip, "the handler gets the tooltip");
    const auto* o = static_cast<GuiObject*>(object);
    const auto* h = static_cast<Handler*>(self);
    // Long texts on purpose: past 15 bytes the engine's assign allocates.
    write_text(0, "Handler " + std::to_string(h->id) + " on object " + std::to_string(o->id) + " world " + std::to_string(world) +
                  (o->table == object_other_class_table ? " of another class" : ""));
    if (o->id % 3 == 0) return false;                                    // nothing to show, text 0 left behind
    write_text(1, std::string(static_cast<std::size_t>(20 + o->id % 40), 'a' + o->id % 26) + " day " + std::to_string(day));
    write_text(3, o->id % 2 ? "x" : "");
    const std::int32_t values[2] = {o->id * 7, world};
    std::memcpy(tip + 0xc0, values, 8);
    tip[0xc8] = static_cast<unsigned char>(o->id & 1);
    return true;
}
static bool idler_build(void*, void* object, void* t) {
    ++idler_calls;
    check(t == tip, "the idler gets the tooltip");
    const int id = object ? static_cast<GuiObject*>(object)->id : -1;
    if ((cursor_x + cursor_y + world) % 5 == 0) return false;            // nothing under the cursor
    write_text(2, "Map at " + std::to_string(cursor_x) + "," + std::to_string(cursor_y) + " object " + std::to_string(id) +
                  " previous " + std::to_string(text_of(tip, 0).size()) + " world " + std::to_string(world));
    const std::int32_t value = cursor_x * 31 + world;
    std::memcpy(tip + 0xc4, &value, 4);
    tip[0xc9] = static_cast<unsigned char>(day & 1);
    return true;
}
// A second GetToolTip: the same handler object asked through another virtual after its class changed.
static bool other_get_tooltip(void* self, void* object, void* t) {
    ++handler_calls;
    if (self != expected_handler) handler_saw_wrong_self = true;
    check(t == tip, "the other handler gets the tooltip");
    write_text(0, "Other handler on object " + std::to_string(static_cast<GuiObject*>(object)->id));
    return true;
}
static void* getter_with(void* object) { return static_cast<GuiObject*>(object)->handler; }
static void* getter_without(void*) { return nullptr; }

static const void* handler_table[1] = {reinterpret_cast<const void*>(&handler_get_tooltip)};
static const void* other_handler_table[1] = {reinterpret_cast<const void*>(&other_get_tooltip)};
static const void* idler_table[33] = {};
static const void* object_without_table[71] = {};

static std::uint64_t now_ms = 0;
static std::uint64_t fake_clock() { return now_ms; }
static smt::GuiInput input{1, 0};
static smt::GuiInput fake_input(std::uint64_t) { return input; }
static void press() { ++input.epoch; input.changed_ms = now_ms; }

// The engine's mouse, as Update reads it: the idler global, its input device at +0xf8, the device's slot +0xc8.
struct Device { const void* const* table; };
static std::int32_t* mouse_position(void*, std::int32_t* point) { point[0] = cursor_x; point[1] = cursor_y; return point; }
static const void* device_table[26] = {};
static Device device{device_table};
alignas(16) static unsigned char engine_idler[0x100];

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::tooltip_cache) && (build->features & smt::weekly_ai), "named build offers the tooltip cache");
    const auto& layout = build->tooltip_cache;
    check(layout.handler_slot_offset == 0x230 && layout.build_slot_offset == 0x100 && layout.mouse_slot_offset == 0xc8 &&
          layout.input_offset == 0xf8 && layout.strings == 4 && layout.string_size == 0x30 && layout.text_offset == 0x10 &&
          layout.state_offset == 0xc0 && layout.state_size == 0x10 && layout.max_age_ms == 250 && layout.settle_ms == 100,
          "reviewed policy and layout (the driver's instructions use these slots)");

    FILE* file = std::fopen(argv[2], "rb");
    check(file, "open private tooltip cache fixture");
    char magic[8];
    std::uint32_t size = 0, count = 0;
    check(std::fread(magic, 1, 8, file) == 8 && !std::memcmp(magic, "SMTTIP01", 8), "fixture header");
    check(std::fread(&size, 4, 1, file) == 1 && std::fread(&count, 4, 1, file) == 1 && size == layout.assign.size, "assign header");
    std::vector<unsigned char> assign(size);
    check(std::fread(assign.data(), 1, size, file) == size, "assign bytes");
    std::vector<relocated::External> externals;
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, file) == 1 && std::fread(&e.offset, 4, 1, file) == 1 &&
              std::fread(&e.disp, 4, 1, file) == 1 && std::fread(&e.target, 8, 1, file) == 1 && e.disp + 4 <= size, "external");
        externals.push_back(e);
    }
    check(std::fread(&size, 4, 1, file) == 1 && size == layout.reset.size, "reset header");
    std::vector<unsigned char> reset(size);
    check(std::fread(reset.data(), 1, size, file) == size, "reset bytes");
    check(std::fread(&size, 4, 1, file) == 1 && size == layout.update.size, "update header");
    std::vector<unsigned char> update(size);
    check(std::fread(update.data(), 1, size, file) == size && std::fgetc(file) == EOF, "update bytes and end");
    std::fclose(file);

    // Fingerprints through the production check, every routine at its own RVA in a fake image.
    std::uint64_t top = 0;
    for (const auto* r : {&layout.update, &layout.assign, &layout.reset}) if (r->rva + r->size > top) top = r->rva + r->size;
    const std::size_t image_size = (top + 0xfff) & ~std::uint64_t{0xfff};
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image + layout.update.rva, update.data(), update.size());
    std::memcpy(image + layout.assign.rva, assign.data(), assign.size());
    std::memcpy(image + layout.reset.rva, reset.data(), reset.size());
    check(!smt::tooltip_cache_routines_match(image, *build), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::tooltip_cache_routines_match(image, *build), "Update, the assign and the reset match");
    int mutations = 0;
    for (std::uint64_t at : {layout.update.rva + 0x200, layout.handler_site + 2, layout.idler_site + 3, layout.mouse_site + 2,
                             layout.assign.rva + 0x20, layout.reset.rva + 0x10}) {
        image[at] ^= 0x01;
        check(!smt::tooltip_cache_routines_match(image, *build), "a modified routine or site is refused");
        image[at] ^= 0x01;
        ++mutations;
    }
    {
        auto refused = [&](void (*change)(smt::TooltipCacheLayout&), const char* what) {
            smt::BuildAdapter off = *build;
            change(off.tooltip_cache);
            check(!smt::tooltip_cache_routines_match(image, off), what);
            ++mutations;
        };
        refused([](smt::TooltipCacheLayout& t) { t.handler_slot_offset += 8; }, "a wrong handler slot is refused");
        refused([](smt::TooltipCacheLayout& t) { t.build_slot_offset += 8; }, "a wrong BuildToolTip slot is refused");
        refused([](smt::TooltipCacheLayout& t) { t.mouse_slot_offset += 8; }, "a wrong mouse slot is refused");
        refused([](smt::TooltipCacheLayout& t) { t.idler_site += 1; }, "a site off its instruction is refused");
        refused([](smt::TooltipCacheLayout& t) { t.handler_site = t.update.rva + t.update.size - 2; }, "a site past Update is refused");
        refused([](smt::TooltipCacheLayout& t) { t.max_age_ms = 0; }, "a layout without an age limit is refused");
        refused([](smt::TooltipCacheLayout& t) { t.state_offset += 0x10; }, "state that does not follow the strings is refused");
        refused([](smt::TooltipCacheLayout& t) { t.strings = 9; }, "more strings than the cache holds is refused");
        refused([](smt::TooltipCacheLayout& t) { t.reset.size = 0; }, "a layout without the reset is refused");
    }
    check(smt::tooltip_cache_routines_match(image, *build), "the unmodified image still matches");

    // The engine's assign and reset, relocated. The assign's only calls are memcpy, the allocator and the free.
    relocated::Routine assign_run, reset_run;
    assign_run.bind(rva_memcpy, reinterpret_cast<const void*>(&std::memcpy));
    assign_run.bind(rva_allocate, reinterpret_cast<const void*>(&test_allocate));
    assign_run.bind(rva_free, reinterpret_cast<const void*>(&test_free));
    engine_assign = reinterpret_cast<Assign>(assign_run.load(assign.data(), assign.size(), layout.assign.rva, externals));
    engine_reset = reinterpret_cast<Reset>(reset_run.load(reset.data(), reset.size(), layout.reset.rva, {}));
    init_tip();
    write_text(0, "short");
    check(text_of(tip, 0) == "short" && allocations == 0, "the engine's assign writes inline text");
    write_text(0, std::string(40, 'q'));
    check(text_of(tip, 0) == std::string(40, 'q') && allocations == 1, "the engine's assign allocates for long text");
    write_text(0, "ab");
    check(text_of(tip, 0) == "ab" && allocations == 1, "a shorter text reuses the buffer");
    tip[0xc0] = 9; tip[0xc8] = 0;
    engine_reset(tip);
    check(text_of(tip, 0).empty() && tip[0xc0] == 0 && tip[0xc8] == 1, "the engine's reset clears texts and state");

    // The world: two object classes (with a handler, without one), the idler, the engine's mouse.
    object_with_table[0x230 / 8] = reinterpret_cast<const void*>(&getter_with);
    object_without_table[0x230 / 8] = reinterpret_cast<const void*>(&getter_without);
    object_other_class_table[0x230 / 8] = reinterpret_cast<const void*>(&getter_with);
    idler_table[0x100 / 8] = reinterpret_cast<const void*>(&idler_build);
    device_table[0xc8 / 8] = reinterpret_cast<const void*>(&mouse_position);
    static Handler handlers[3] = {{handler_table, 100}, {handler_table, 101}, {handler_table, 102}};
    static GuiObject objects[24];
    for (int i = 0; i < 24; ++i)
        objects[i] = {i % 4 == 3 ? object_without_table : object_with_table, i, &handlers[i % 3]};
    static Idler idler{idler_table};
    auto frame = [&](GuiObject* object) {
        engine_reset(tip);
        if (object && object->table != object_without_table) expected_handler = object->handler;
        const int result = tip_driver(object, &idler, tip);
        return read_frame(result);
    };

    // The date the cache keys on, and a base that maps the layout's RVAs onto this test's objects.
    const auto& weekly = build->weekly_ai;
    static unsigned char state[0x400];
    static unsigned char* state_slot = state;
    auto set_day = [&](std::int32_t d) {
        day = d;
        const std::int32_t hours = weekly.date_epoch + d * weekly.hours_per_day;
        std::memcpy(state + weekly.date_offset, &hours, 4);
    };
    const auto base_address = reinterpret_cast<std::uintptr_t>(&state_slot) - weekly.game_state_global_rva;
    const auto* base = reinterpret_cast<const unsigned char*>(base_address);
    static void* idler_slot = engine_idler;
    void* device_pointer = &device;
    std::memcpy(engine_idler + 0xf8, &device_pointer, 8);
    smt::TooltipCacheLayout test_layout = layout;
    test_layout.assign.rva = reinterpret_cast<std::uintptr_t>(engine_assign) - base_address;
    test_layout.idler_global_rva = reinterpret_cast<std::uintptr_t>(&idler_slot) - base_address;

    // The plain driver: every frame asks the providers.
    set_day(400);
    std::mt19937 random(0x7007);
    struct Step { int object; std::int32_t x, y; int advance; bool press, day_change, world_with_press; int effect_delay; };
    std::vector<Step> steps;
    {
        int object = 0;
        std::int32_t x = 10, y = 10;
        for (int i = 0; i < 6000; ++i) {
            Step s{};
            if (random() % 9 == 0) object = static_cast<int>(random() % 25) - 1;      // -1: the map, no GUI object
            if (random() % 7 == 0) { x += static_cast<std::int32_t>(random() % 5) - 2; y += static_cast<std::int32_t>(random() % 3) - 1; }
            s.object = object; s.x = x; s.y = y;
            s.advance = 5 + static_cast<int>(random() % 35);
            s.press = random() % 40 == 0;
            s.world_with_press = s.press && random() % 2;
            s.effect_delay = static_cast<int>(random() % 91);       // the input's effect lands up to 90 ms later
            s.day_change = random() % 150 == 0;
            steps.push_back(s);
        }
    }
    auto run = [&](std::vector<Frame>& out) {
        set_day(400); world = 0; now_ms = 10000; input = {1, 0};
        std::uint64_t effect_at = 0;
        for (const Step& s : steps) {
            now_ms += static_cast<std::uint64_t>(s.advance);
            if (effect_at && now_ms >= effect_at) { ++world; effect_at = 0; }
            if (s.press) { press(); if (s.world_with_press) effect_at = now_ms + static_cast<std::uint64_t>(s.effect_delay); }
            if (s.day_change) { set_day(day + 1); ++world; }
            cursor_x = s.x; cursor_y = s.y;
            out.push_back(frame(s.object < 0 ? nullptr : &objects[s.object]));
        }
    };
    std::vector<Frame> plain, cached;
    handler_calls = idler_calls = 0;
    run(plain);
    const int plain_calls = handler_calls + idler_calls;
    check(!handler_saw_wrong_self, "the plain handler is asked as itself");

    // The production redirect over the driver's two call instructions.
    smt::reset_gui_thread();
    smt::configure_tooltip_cache(base, weekly, test_layout, &fake_clock, &fake_input, nullptr);
    smt::CallRedirect redirects[2];
    unsigned char original_handler[6], original_idler[6];
    std::memcpy(original_handler, tip_driver_handler_site, 6);
    std::memcpy(original_idler, tip_driver_idler_site, 6);
    check(smt::is_indirect_call(tip_driver_handler_site, 0x230) && smt::is_indirect_call(tip_driver_idler_site, 0x100),
          "the driver holds Update's two instructions");
    check(!smt::prepare_tooltip_redirects(tip_driver_idler_site, tip_driver_handler_site, layout, redirects),
          "sites that hold another slot's call are refused");
    check(smt::prepare_tooltip_redirects(tip_driver_handler_site, tip_driver_idler_site, layout, redirects), "relays near the sites");
    for (int i = 0; i < 2; ++i) {
        const auto& r = redirects[i];
        std::int32_t rel;
        std::memcpy(&rel, r.patched + 1, 4);
        const unsigned char* relay = r.site + 5 + rel;
        void* target;
        std::memcpy(&target, relay + 6, 8);
        check(r.patched[0] == 0xe8 && r.patched[5] == 0x90 && relay[0] == 0xff && relay[1] == 0x25 &&
              !std::memcmp(relay + 2, "\0\0\0\0", 4) &&
              target == (i ? reinterpret_cast<void*>(&smt::tooltip_idler_site) : reinterpret_cast<void*>(&smt::tooltip_handler_site)),
              "each site becomes call rel32 ; nop to a relay that jumps to its entry");
    }
    check(smt::apply_call_redirects(redirects, 2), "the redirects are written");
    check(tip_driver_handler_site[0] == 0xe8 && tip_driver_idler_site[0] == 0xe8, "both sites redirected");

    handler_calls = idler_calls = 0;
    run(cached);
    const int cached_calls = handler_calls + idler_calls;
    check(!handler_saw_wrong_self, "the handler is asked as itself, never as the stand-in");
    std::size_t differing = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) differing += !(plain[i] == cached[i]);
    std::printf("differential: %zu frames, %zu differ; providers asked %d times plain, %d with the cache; kept %llu, "
                "computed %llu, passed %llu\n", plain.size(), differing, plain_calls, cached_calls,
                static_cast<unsigned long long>(smt::tooltip_cache_kept()), static_cast<unsigned long long>(smt::tooltip_cache_computed()),
                static_cast<unsigned long long>(smt::tooltip_cache_passed()));
    check(differing == 0, "every frame equals the plain driver's frame");
    check(smt::tooltip_cache_kept() > plain.size() / 2 && cached_calls < plain_calls / 2, "most frames are kept");
    check(smt::tooltip_cache_passed() == 0, "no frame bypassed the cache in a loaded game on the GUI thread");

    // Case by case, from a known state.
    int calls = 0;
    auto reconfigure = [&] {
        smt::reset_gui_thread();
        smt::configure_tooltip_cache(base, weekly, test_layout, &fake_clock, &fake_input, nullptr);
        set_day(500); world = 0; now_ms = 100000; input = {1, 0}; cursor_x = 3; cursor_y = 4;
    };
    reconfigure();
    GuiObject* shown = &objects[1];
    handler_calls = idler_calls = 0;
    const Frame first = frame(shown);
    check(handler_calls == 1 && idler_calls == 0 && first.result == 1, "a handler tooltip is built once");
    now_ms += 30;
    check(frame(shown) == first && handler_calls == 1, "then kept");
    // The world changes with no input: the tooltip is stale for less than max_age_ms, then rebuilt.
    ++world;
    std::uint64_t built_at = now_ms - 30;
    int stale = 0;
    while (now_ms - built_at < 250) { check(frame(shown) == first, "stale within the age limit"); ++stale; now_ms += 20; }
    const Frame fresh = frame(shown);
    check(!(fresh == first) && handler_calls == 2 && stale > 5, "rebuilt once the age limit passed");
    // An input: rebuilt, and nothing kept within settle_ms after it.
    now_ms += 10;
    press();
    ++world;
    const int before_press = handler_calls;
    for (int i = 0; i < 4; ++i) { frame(shown); now_ms += 20; }
    check(handler_calls - before_press == 4, "every frame within 100 ms of an input asks the provider");
    now_ms += 50;
    frame(shown);
    const int settled = handler_calls;
    now_ms += 20;
    frame(shown);
    check(handler_calls == settled, "kept again once the input settled");
    // An input with no frame in between: the next frame, long after it, rebuilds.
    reconfigure();
    frame(shown);
    calls = handler_calls;
    press();
    ++world;
    now_ms += 150;
    check(!(frame(shown) == first) && handler_calls == calls + 1, "an input seen by no frame still rebuilds");
    // An input whose effect lands 50 ms later: what was built in between is not kept.
    reconfigure();
    frame(shown);
    now_ms += 20;
    press();
    frame(shown);
    now_ms += 50;
    ++world;
    const Frame after_effect = frame(shown);
    check(after_effect.text[0].find("world 1") != std::string::npos, "the input's late effect is shown");
    // The mouse moves: the map tooltip is rebuilt.
    reconfigure();
    frame(nullptr);
    const int idler_before = idler_calls;
    now_ms += 20; frame(nullptr);
    check(idler_calls == idler_before, "a map tooltip is kept while the mouse rests");
    cursor_x += 1;
    now_ms += 20; frame(nullptr);
    check(idler_calls == idler_before + 1, "a moved mouse rebuilds it");
    // Another object, the same class: rebuilt.
    reconfigure();
    frame(&objects[1]);
    calls = handler_calls;
    now_ms += 20; frame(&objects[5]);
    check(handler_calls == calls + 1, "another object rebuilds");
    // A new day: rebuilt.
    calls = handler_calls;
    now_ms += 20; set_day(501); frame(&objects[5]);
    check(handler_calls == calls + 1, "a new game day rebuilds");
    // The same object pointer, now of another class (freed and reused): rebuilt.
    reconfigure();
    const Frame of_class = frame(&objects[1]);
    calls = handler_calls;
    objects[1].table = object_other_class_table;
    now_ms += 20;
    const Frame of_other_class = frame(&objects[1]);
    check(handler_calls == calls + 1 && !(of_class == of_other_class), "an object of another class rebuilds");
    objects[1].table = object_with_table;
    // The same handler asked through another virtual (its class changed): rebuilt.
    reconfigure();
    frame(&objects[1]);
    calls = handler_calls;
    const void* const* own_table = objects[1].handler ? static_cast<Handler*>(objects[1].handler)->table : nullptr;
    static_cast<Handler*>(objects[1].handler)->table = other_handler_table;
    now_ms += 20;
    const Frame other = frame(&objects[1]);
    check(handler_calls == calls + 1 && other.text[0].find("Other handler") == 0, "a handler's other virtual rebuilds");
    static_cast<Handler*>(objects[1].handler)->table = own_table;
    // Another handler on the same object, through the same virtual: rebuilt (the provider is part of the key).
    static Handler longer{handler_table, 1000};
    reconfigure();
    frame(&objects[1]);
    calls = handler_calls;
    void* own_handler = objects[1].handler;
    objects[1].handler = &longer;
    now_ms += 20;
    check(frame(&objects[1]).text[0].find("Handler 1000") == 0 && handler_calls == calls + 1, "another handler rebuilds");
    objects[1].handler = own_handler;
    // Object 6's handler has no tooltip and leaves text 0 behind; the idler is asked next. Another handler leaves a
    // longer text 0, so the idler's answer (which reads it) is rebuilt too, though its own key did not change.
    reconfigure();
    frame(&objects[6]);
    calls = idler_calls;
    own_handler = objects[6].handler;
    objects[6].handler = &longer;
    now_ms += 20;
    frame(&objects[6]);
    check(idler_calls == calls + 1, "the idler is asked again when the handler left another text");
    objects[6].handler = own_handler;
    // The handler had nothing (object 3 has a handler with no tooltip): the idler is asked after it, each kept apart.
    reconfigure();
    const Frame partial = frame(&objects[6]);
    calls = handler_calls + idler_calls;
    now_ms += 20;
    check(frame(&objects[6]) == partial && handler_calls + idler_calls == calls, "a handler miss and the idler's answer are both kept");
    // Outside a loaded game, or from another thread, or without an input device: always asked.
    reconfigure();
    const std::uint64_t passed_before = smt::tooltip_cache_passed();
    std::memset(state + weekly.date_offset, 0, 4);
    std::int32_t early = weekly.date_epoch - 100;
    std::memcpy(state + weekly.date_offset, &early, 4);
    calls = handler_calls;
    frame(&objects[1]); now_ms += 20; frame(&objects[1]);
    check(handler_calls == calls + 2 && smt::tooltip_cache_passed() == passed_before + 2, "no game day: always asked");
    set_day(500);
    {
        smt::reset_gui_thread();
        frame(&objects[1]);                                      // this thread owns the GUI caches
        frame(nullptr);                                          // and has a map tooltip kept
        int other_calls_before = handler_calls, other_idler_before = idler_calls;
        const std::uint64_t passed_before_thread = smt::tooltip_cache_passed();
        HANDLE thread = CreateThread(nullptr, 0, [](void* p) -> DWORD {
            auto* object = static_cast<GuiObject*>(p);
            for (int i = 0; i < 3; ++i) { engine_reset(tip); expected_handler = object->handler; tip_driver(object, &idler, tip); }
            for (int i = 0; i < 3; ++i) { engine_reset(tip); tip_driver(nullptr, &idler, tip); }
            return 0;
        }, &objects[1], 0, nullptr);
        check(thread && WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0, "other thread");
        CloseHandle(thread);
        check(handler_calls == other_calls_before + 3 && idler_calls == other_idler_before + 3 &&
              smt::tooltip_cache_passed() == passed_before_thread + 3,
              "another thread is always asked: the real handler directly, the idler past the cache");
    }
    {
        reconfigure();
        device_pointer = nullptr;
        std::memcpy(engine_idler + 0xf8, &device_pointer, 8);
        calls = handler_calls;
        frame(&objects[1]); now_ms += 20; frame(&objects[1]);
        check(handler_calls == calls + 2, "no input device: always asked");
        device_pointer = &device;
        std::memcpy(engine_idler + 0xf8, &device_pointer, 8);
    }
    check(!handler_saw_wrong_self, "the handler is never asked as the stand-in");

    // Restored byte for byte.
    check(smt::apply_call_redirects(redirects, 2, true), "the redirects are removed");
    check(!std::memcmp(tip_driver_handler_site, original_handler, 6) && !std::memcmp(tip_driver_idler_site, original_idler, 6),
          "both sites hold their original instructions again");
    handler_calls = idler_calls = 0;
    std::vector<Frame> after;
    run(after);
    for (std::size_t i = 0; i < plain.size(); ++i) check(after[i] == plain[i], "the restored driver is the plain driver");
    check(handler_calls + idler_calls == plain_calls, "the restored driver asks every frame");
    std::printf("tooltip cache: engine assign (%d allocations, %d frees) and reset; %d fingerprint and layout mutations "
                "refused; game not launched\n", allocations, frees, mutations);
    return 0;
}
