// The save's sections (save_split.hpp): the save split and the write watch's `save` windows.
//
//   save_sections_test <build-id> <save_writer.bin>           splice, mid-routine path, split, then itself with `watch`
//   save_sections_test <build-id> <save_writer.bin> watch     the save watch alone (a process binds the watch once)
//
// The engine's own memory-file and writer routines run here, relocated out of the executable (the save writer
// fixture), behind the fast save writer's production hooks, as in the game. A model gamestate writer writes a header
// and model sections through them: each section is an object whose slot-1 Write writes its own entries (keys, tokens,
// quoted and escaped strings, long texts that make the blob grow, nested depth). Checked:
//
//   1. splice_sections puts every text where it belongs, against a naive build, for random texts and places;
//   2. a reviewed run (`mov rdx, rdi ; lea rcx, [rbx+X] ; call [rax+8]`, the 4.6.0 shape) inside a model routine,
//      mid-hooked: the handler replays the run, makes the call with the same object and writer, and the routine gets
//      the call's result; the routine's bytes are back after the hooks are removed;
//   3. the split: over random saves and random parallel sets, the first save (verifying) and every later save (split)
//      are byte for byte the serial save, size and position included, and the totals count the sections; a dirty
//      section marked parallel (its text depends on what an earlier section wrote) is caught by the verifying save,
//      which turns the split off, and the saves after it stay serial and equal; a binary writer, an unbuilt token
//      table, a position before the end, and a writer that points into itself each run the save as without the split;
//   4. `watch`: each section runs in its own window; a section's store into a watched global is logged under the
//      candidate "save" with the section's key and site, and lands; the section's own output is not logged; the start
//      line says `save`; the injector's word `save` alone is a valid choice. The rest of the process is stopped for each
// window (world_stop.hpp): another thread stands still inside a section and runs again after the save, and
//      the save's line in stellaris_mt_save_watch.jsonl counts four watched sections, four stops, none refused or
//      resumed early.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "country_write_watch.hpp"
#include "parallel_pool.hpp"
#include "relocated_routine.hpp"
#include "save_split.hpp"
#include "save_writer.hpp"
#include "smt_api.hpp"
#include "watch_choice.hpp"
#include "weekly_ai.hpp"
#include "world_stop.hpp"
#include <algorithm>
#include <atomic>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const std::string& why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why.c_str()); std::exit(1); }
}

// ---- the fixture: the fourteen routines in the order of tools/save_writer.py -----------------------------------------
enum Name { write_data, get_size, write_text, blob_append, blob_grow, write_token, write_indent, write_key, write_string,
            write_token_value, write_many, write_raw, lexer_table, lexer_rebuild, routine_count };
struct Extracted {
    std::uint64_t rva = 0;
    std::vector<unsigned char> code;
    std::vector<relocated::External> externals;
    relocated::Routine space;
    unsigned char* entry = nullptr;
};
static std::array<Extracted, routine_count> routines;

static void read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input != nullptr, "open private save writer fixture");
    char magic[8]; std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTSVW01", 8) && std::fread(&count, 4, 1, input) == 1 &&
          count == routine_count, "fixture header");
    for (auto& r : routines) {
        std::uint32_t size = 0, externals = 0;
        check(std::fread(&r.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              std::fread(&externals, 4, 1, input) == 1 && size > 0 && size < 0x10000, "routine header");
        r.code.resize(size);
        check(std::fread(r.code.data(), 1, size, input) == size, "routine bytes");
        for (std::uint32_t i = 0; i < externals; ++i) {
            relocated::External e{};
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
            r.externals.push_back(e);
        }
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
}

// ---- what the routines call outside themselves (4.6.0 addresses, as in save_writer_test) ------------------------------
const std::uint64_t rva_memcpy = P(0x21dcc30), rva_memchr = P(0x21dd580), rva_allocate = P(0x21da1b4), rva_release = P(0x21da1ac),
                        rva_release_string = P(0x1d1c5d0), rva_string_assign = P(0x173dd0), rva_string_replace = P(0x1ce23e0),
                        rva_growth_factor = P(0x278c3e0), rva_array_vtable = P(0x24d3be0), rva_quote = P(0x24d2b70),
                        rva_escaped_backslash = P(0x2766f44), rva_escaped_quote = P(0x25608d8);
static void* engine_memcpy(void* to, const void* from, std::size_t count) { return std::memcpy(to, from, count); }
static void* engine_memchr(const void* at, int value, std::size_t count) { return const_cast<void*>(std::memchr(at, value, count)); }
static void* engine_allocate(std::uint32_t count) { return std::malloc(count); }
static void engine_release(void* block) { std::free(block); }
static std::atomic<long> live_storages{0};  // blob storages allocated and not yet released (workers allocate too)
static void release_array_storage(void* array) {
    void*& storage = *reinterpret_cast<void**>(static_cast<unsigned char*>(array) + 8);
    if (storage) --live_storages;
    std::free(storage);
}
static void* counting_allocate(std::uint32_t count) { ++live_storages; return std::malloc(count); }
static void keep_inline_storage(void*) {}

struct EngineString { std::uint64_t kind = 0, unused = 0; union { char text[16]; char* heap; }; std::uint64_t size = 0, capacity = 15; };
static_assert(sizeof(EngineString) == 0x30);
static char* text_of(EngineString& s) { return s.capacity >= 0x10 ? s.heap : s.text; }
static void set_text(EngineString& s, const char* from, std::size_t count) {
    if (count > s.capacity) {
        char* storage = static_cast<char*>(std::malloc(count + 1));
        if (s.capacity >= 0x10) std::free(s.heap);
        s.heap = storage;
        s.capacity = count;
    }
    std::memmove(text_of(s), from, count);
    text_of(s)[count] = 0;
    s.size = count;
}
static void string_assign(EngineString* s, const char* from, std::size_t count) { set_text(*s, from, count); }
static void string_replace(EngineString* s, std::size_t at, std::size_t count, const char* with, std::size_t with_count) {
    std::string value(text_of(*s), s->size);
    value.replace(at, count, with, with_count);
    set_text(*s, value.data(), value.size());
}

// ---- the token table ---------------------------------------------------------------------------------------------------
constexpr int token_count = 0x40;
static EngineString tokens[token_count];
static unsigned char table[0x100];
template <class T> static T& field(void* object, std::size_t offset) { return *reinterpret_cast<T*>(static_cast<unsigned char*>(object) + offset); }
static smt::SaveWriterLayout layout;
static unsigned char* fake_lexer_table() { return table; }
static void fake_lexer_rebuild() { field<std::int32_t>(table, layout.lexer_built) = field<std::int32_t>(table, layout.lexer_wanted); }
static void build_tokens() {
    std::memset(table, 0, sizeof table);
    for (int i = 0; i < token_count; ++i) {
        char name[24];
        std::snprintf(name, sizeof name, "t%d", i);
        set_text(tokens[i], name, std::strlen(name));
    }
    set_text(tokens[0x10], "\n", 1);
    set_text(tokens[0x11], "\t", 1);
    set_text(tokens[1], "=", 1);
    set_text(tokens[2], "{", 1);
    set_text(tokens[3], "}", 1);
    field<EngineString*>(table, layout.lexer_entries) = tokens;
    field<std::int32_t>(table, layout.lexer_built) = token_count;
    field<std::int32_t>(table, layout.lexer_wanted) = token_count;
}

// ---- files and writers ---------------------------------------------------------------------------------------------------
[[noreturn]] static void unexpected_virtual() { std::fprintf(stderr, "FAIL: an unexpected virtual call on a test file\n"); std::exit(1); }
static void* blob_vtable[4] = {nullptr, nullptr, nullptr, reinterpret_cast<void*>(&release_array_storage)};
struct Blob { void** vtable = blob_vtable; char* data = nullptr; std::int32_t capacity = 0, size = 0; };
struct File { void** vtable = nullptr; unsigned char body[0x98]{}; Blob blob; };
static_assert(offsetof(File, blob) == 0xa0);
static void* plain_vtable[20];
struct Writer { unsigned char bytes[0x20]{}; };
static void make_file(File& f, std::int32_t capacity) {
    f.vtable = plain_vtable;
    f.blob.capacity = capacity;
    f.blob.data = static_cast<char*>(std::malloc(capacity));
    ++live_storages;
    field<Blob*>(&f, layout.file_blob) = &f.blob;
}
static Writer writer_for(File& f, bool binary = false) {
    Writer w;
    field<File*>(&w, layout.writer_file) = &f;
    field<std::uint8_t>(&w, layout.writer_binary) = binary;
    return w;
}
static std::string state_of(File& f) {
    char line[64];
    std::snprintf(line, sizeof line, "size=%d position=%d:", f.blob.size, field<std::int32_t>(&f, layout.file_position));
    return line + std::string(f.blob.data, f.blob.size);
}

static smt::WriteToken call_token;
static smt::WriteIndent call_indent;
static smt::WriteKey call_key;
static smt::WriteString call_string;

// ---- the model save ------------------------------------------------------------------------------------------------------
// A section: an object whose slot 1 writes `{`, its entries one level deeper, then `}`. A dirty section also reads the
// shared counter that the section marked to bump it writes: its text depends on whether that one ran first.
static int shared_counter = 0;
struct Section {
    void** vtable;
    std::vector<EngineString> keys;
    std::vector<std::string> values;
    bool bumps = false, reads_shared = false;
};
static void entry_line(void* w, EngineString& key, const std::string& value, int kind) {
    call_indent(w);
    call_key(w, &key);
    call_token(w, 1);
    switch (kind) {
    case 0: call_string(w, value.c_str(), 0, 0); break;       // quoted, escaped by the engine when it must
    case 1: call_string(w, value.c_str(), 0, 1); break;       // unquoted
    default: call_token(w, 5 + static_cast<int>(value.size() % 20)); call_token(w, 0x10);
    }
}
static std::uintptr_t write_section(Section* s, void* w) {
    call_token(w, 2);
    call_token(w, 0x10);
    ++field<std::int32_t>(w, layout.writer_depth);
    for (std::size_t i = 0; i < s->keys.size(); ++i) entry_line(w, s->keys[i], s->values[i], static_cast<int>(i % 3));
    if (s->reads_shared) {
        const std::string seen = std::to_string(shared_counter);
        call_indent(w); call_string(w, seen.c_str(), 0, 1);
    }
    if (s->bumps) ++shared_counter;
    --field<std::int32_t>(w, layout.writer_depth);
    call_indent(w);
    call_token(w, 3);
    call_token(w, 0x10);
    return 0x5ec;
}
static void* section_vtable[2] = {reinterpret_cast<void*>(&unexpected_virtual), reinterpret_cast<void*>(&write_section)};
struct Save {
    std::vector<Section> sections;
    std::vector<EngineString> section_keys;
    EngineString header_key;
};
// The gamestate writer's shape: a header, then per section a key token and the section's slot-1 Write through the
// production call, as the section hooks make it.
static std::uintptr_t model_gamestate_writer(void* state, void* w) {
    auto* save = static_cast<Save*>(state);
    call_key(w, &save->header_key);
    call_token(w, 1);
    call_string(w, "4.6.0", 0, 0);
    for (std::size_t i = 0; i < save->sections.size(); ++i) {
        // Every third section sits one level deeper: its text depends on the writer's state at its site.
        const bool deeper = i % 3 == 1;
        if (deeper) ++field<std::int32_t>(w, layout.writer_depth);
        call_indent(w);
        call_key(w, &save->section_keys[i]);
        call_token(w, 1);
        Section& s = save->sections[i];
        smt::save_section_call(i, &s, w, reinterpret_cast<smt::SectionWrite>(s.vtable[1]));
        if (deeper) --field<std::int32_t>(w, layout.writer_depth);
    }
    call_string(w, "end", 0, 1);
    return 0x77;
}

static Save make_save(std::uint32_t seed, std::size_t count) {
    std::mt19937 random(seed);
    static const char* pieces[] = {"Blorg", "with \"quotes\"", "back\\slash", "", "x", "Commonality of the Nine", "\\\"", "tab\tin"};
    Save save;
    set_text(save.header_key, "version", 7);
    save.sections.resize(count);
    save.section_keys.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::string name = "section_" + std::to_string(i);
        set_text(save.section_keys[i], name.data(), name.size());
        Section& s = save.sections[i];
        s.vtable = section_vtable;
        const std::size_t entries = random() % 60;
        s.keys.resize(entries);
        for (std::size_t k = 0; k < entries; ++k) {
            const std::string key = "k" + std::to_string(random() % 1000);
            set_text(s.keys[k], key.data(), key.size());
            std::string value = pieces[random() % 8];
            if (random() % 9 == 0) value = std::string(400 + random() % 3000, static_cast<char>('a' + random() % 26));
            s.values.push_back(value);
        }
    }
    return save;
}
// Saves the split must leave alone: a writer copy that would point into the writer, and a file written before its end.
static bool self_pointing = false, start_behind = false;
static std::string run_save(Save& save, bool through_entry, std::int32_t capacity = 64, bool binary = false) {
    File file;
    make_file(file, capacity);
    Writer w = writer_for(file, binary);
    if (self_pointing) field<void*>(&w, 0) = &w;
    if (start_behind) {
        std::memcpy(file.blob.data, "ab", 2);
        file.blob.size = 2;
        field<std::int32_t>(&file, layout.file_position) = 1;
    }
    shared_counter = 0;
    if (through_entry) smt::gamestate_writer_entry(&save, &w);
    else model_gamestate_writer(&save, &w);
    const std::string state = state_of(file);
    release_array_storage(&file.blob);
    return state;
}

// ---- part 1: the splice --------------------------------------------------------------------------------------------------
static int splice_cases() {
    std::mt19937 random(7);
    int cases = 0;
    for (int round = 0; round < 2000; ++round) {
        const std::size_t size = random() % 200, count = random() % 9;
        std::string original(size, 0);
        for (auto& c : original) c = static_cast<char>('a' + random() % 26);
        std::vector<std::size_t> at(count);
        for (auto& a : at) a = size ? random() % (size + 1) : 0;
        std::sort(at.begin(), at.end());
        std::vector<std::string> texts(count);
        std::vector<smt::SpliceInsert> inserts(count);
        std::size_t total = 0;
        for (std::size_t i = 0; i < count; ++i) {
            texts[i] = std::string(random() % 30, static_cast<char>('A' + i));
            inserts[i] = {at[i], texts[i].data(), texts[i].size()};
            total += texts[i].size();
        }
        std::string expected;
        std::size_t from = 0;
        for (std::size_t i = 0; i < count; ++i) { expected += original.substr(from, at[i] - from) + texts[i]; from = at[i]; }
        expected += original.substr(from);
        std::vector<char> data(size + total + 1, '?');
        std::memcpy(data.data(), original.data(), size);
        smt::splice_sections(data.data(), size, inserts.data(), count);
        check(std::string(data.data(), size + total) == expected && data[size + total] == '?',
              "splice: round " + std::to_string(round) + " puts every text where it belongs and nothing past the end");
        ++cases;
    }
    return cases;
}

// ---- part 2: the mid-routine path on the 4.6.0 run shape ------------------------------------------------------------------
extern "C" std::uintptr_t ss_routine(void* container, void* writer);
extern "C" unsigned char ss_site[], ss_routine_end[];
asm(R"(
.intel_syntax noprefix
.text
.globl ss_routine
.globl ss_site
.globl ss_routine_end
.p2align 4
.seh_proc ss_routine
ss_routine:
    push rbx
    .seh_pushreg rbx
    push rdi
    .seh_pushreg rdi
    sub rsp, 0x28
    .seh_stackalloc 0x28
    .seh_endprologue
    mov rbx, rcx
    mov rdi, rdx
    mov rax, qword ptr [rbx + 0x40]
ss_site:
    .byte 0x48, 0x8b, 0xd7
    .byte 0x48, 0x8d, 0x4b, 0x40
    .byte 0xff, 0x50, 0x08
    add rsp, 0x28
    pop rdi
    pop rbx
    ret
ss_routine_end:
.seh_endproc
.att_syntax prefix
)");
static void* seen_object = nullptr;
static void* seen_writer = nullptr;
static std::uintptr_t recording_write(void* object, void* writer) { seen_object = object; seen_writer = writer; return 0xabcdef; }
static void* recording_vtable[2] = {nullptr, reinterpret_cast<void*>(&recording_write)};

// The split's own log lines (the verifying save's outcome, each reason a save cannot be split), captured.
static std::vector<std::string> split_lines;
static void capture_split_line(const char* line) noexcept { split_lines.emplace_back(line); }
static int split_lines_with(const char* a, const char* b = "") {
    int n = 0;
    for (const auto& line : split_lines) n += line.find(a) != std::string::npos && line.find(b) != std::string::npos;
    return n;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3 && argc != 4) return 2;
    const bool watch_mode = argc == 4;
    if (watch_mode) check(std::string(argv[3]) == "watch", "the only mode is `watch`");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::save_fast_writer) && build->save_sections.section_count, "named build offers the save sections");
    layout = build->save_writer;
    read_fixture(argv[2]);

    // Relocate the engine's routines, every call bound (save_writer_test's setup).
    for (auto& r : routines) r.entry = r.space.load(r.code.data(), r.code.size(), r.rva, r.externals);
    for (auto& r : routines) {
        for (int i = 0; i < routine_count; ++i) r.space.bind(routines[i].rva, routines[i].entry);
        r.space.bind(routines[lexer_table].rva, reinterpret_cast<const void*>(&fake_lexer_table));
        r.space.bind(routines[lexer_rebuild].rva, reinterpret_cast<const void*>(&fake_lexer_rebuild));
        r.space.bind(rva_memcpy, reinterpret_cast<const void*>(&engine_memcpy));
        r.space.bind(rva_memchr, reinterpret_cast<const void*>(&engine_memchr));
        r.space.bind(rva_allocate, reinterpret_cast<const void*>(&engine_allocate));
        r.space.bind(rva_release, reinterpret_cast<const void*>(&engine_release));
        r.space.bind(rva_release_string, reinterpret_cast<const void*>(&engine_release));
        r.space.bind(rva_string_assign, reinterpret_cast<const void*>(&string_assign));
        r.space.bind(rva_string_replace, reinterpret_cast<const void*>(&string_replace));
        r.entry = r.space.load(r.code.data(), r.code.size(), r.rva, r.externals);
        void* release = reinterpret_cast<void*>(&keep_inline_storage);
        std::memcpy(r.space.data(rva_array_vtable) + 0x18, &release, sizeof release);
    }
    // The blob grow check allocates through a counting allocator, so every storage the split makes is seen released.
    routines[blob_grow].space.bind(rva_allocate, reinterpret_cast<const void*>(&counting_allocate));
    routines[blob_grow].entry = routines[blob_grow].space.load(routines[blob_grow].code.data(), routines[blob_grow].code.size(),
                                                               routines[blob_grow].rva, routines[blob_grow].externals);
    for (int i = 0; i < routine_count; ++i) routines[blob_append].space.bind(routines[i].rva, routines[i].entry);
    routines[blob_append].entry = routines[blob_append].space.load(routines[blob_append].code.data(), routines[blob_append].code.size(),
                                                                   routines[blob_append].rva, routines[blob_append].externals);
    for (auto& r : routines) {
        r.space.bind(routines[blob_grow].rva, routines[blob_grow].entry);
        r.space.bind(routines[blob_append].rva, routines[blob_append].entry);
    }
    for (auto& r : routines) {
        if (&r == &routines[blob_grow]) continue;
        r.entry = r.space.load(r.code.data(), r.code.size(), r.rva, r.externals);
        void* release = reinterpret_cast<void*>(&keep_inline_storage);
        std::memcpy(r.space.data(rva_array_vtable) + 0x18, &release, sizeof release);
    }
    const float growth = 2.0f;
    std::memcpy(routines[blob_grow].space.data(rva_growth_factor), &growth, sizeof growth);
    std::memcpy(routines[write_string].space.data(rva_quote), "\"", 2);
    std::memcpy(routines[write_string].space.data(rva_escaped_backslash), "\\\\", 3);
    std::memcpy(routines[write_string].space.data(rva_escaped_quote), "\\\"", 3);
    for (int i = 0; i < 20; ++i) plain_vtable[i] = reinterpret_cast<void*>(&unexpected_virtual);
    plain_vtable[layout.slot_write_text / 8] = routines[write_text].entry;
    plain_vtable[layout.slot_write_data / 8] = routines[write_data].entry;
    plain_vtable[layout.slot_get_size / 8] = routines[get_size].entry;
    call_token = reinterpret_cast<smt::WriteToken>(routines[write_token].entry);
    call_indent = reinterpret_cast<smt::WriteIndent>(routines[write_indent].entry);
    call_key = reinterpret_cast<smt::WriteKey>(routines[write_key].entry);
    call_string = reinterpret_cast<smt::WriteString>(routines[write_string].entry);
    build_tokens();

    // The fast save writer's production hooks, as in the game.
    check(MH_Initialize() == MH_OK, "MinHook");
    check(MH_CreateHook(routines[write_data].entry, reinterpret_cast<void*>(&smt::write_data_entry), reinterpret_cast<void**>(&smt::original_write_data)) == MH_OK &&
          MH_CreateHook(routines[write_token].entry, reinterpret_cast<void*>(&smt::write_token_entry), reinterpret_cast<void**>(&smt::original_write_token)) == MH_OK &&
          MH_CreateHook(routines[write_indent].entry, reinterpret_cast<void*>(&smt::write_indent_entry), reinterpret_cast<void**>(&smt::original_write_indent)) == MH_OK &&
          MH_CreateHook(routines[write_key].entry, reinterpret_cast<void*>(&smt::write_key_entry), reinterpret_cast<void**>(&smt::original_write_key)) == MH_OK &&
          MH_CreateHook(routines[write_string].entry, reinterpret_cast<void*>(&smt::write_string_entry), reinterpret_cast<void**>(&smt::original_write_string)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "the fast save writer's detours");

    // The production code names the engine by base + rva. The base is below every address the layouts name.
    unsigned char* base = routines[0].entry;
    for (auto& r : routines) if (r.entry < base) base = r.entry;
    const auto lowest = [&](const void* at) { if (static_cast<const unsigned char*>(at) < base) base = const_cast<unsigned char*>(static_cast<const unsigned char*>(at)); };
    lowest(reinterpret_cast<const void*>(&fake_lexer_table));
    lowest(ss_site);
    // The model sites the split's hooks are prepared on (never written in part 3): one copy of a reviewed run each.
    constexpr std::size_t model_sections = 24;
    auto* runs = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(runs != nullptr, "model sites");
    lowest(runs);
    const auto rva = [&](const void* at) { return static_cast<std::uintptr_t>(static_cast<const unsigned char*>(at) - base); };
    smt::BuildAdapter local = *build;
    smt::SaveWriterLayout& bound = local.save_writer;
    bound.write_data.rva = rva(routines[write_data].entry);
    bound.write_text.rva = rva(routines[write_text].entry);
    bound.get_size.rva = rva(routines[get_size].entry);
    bound.blob_grow.rva = rva(routines[blob_grow].entry);
    bound.lexer_table.rva = rva(reinterpret_cast<const void*>(&fake_lexer_table));
    smt::configure_save_writer(base, bound);
    smt::allow_parallel_without_guard_for_tests(true);
    check(smt::start_parallel_pool(4) == 4, "four workers beside the calling thread");

    if (watch_mode) {
        // ---- part 4: the save watch ----
        // A model image: the country registry global (null: no countries) and one watched global of 64 bytes.
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x3000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        check(image != nullptr, "model image");
        smt::WeeklyAiLayout weekly = build->weekly_ai;
        weekly.country_registry_global_rva = 0x100;
        static const smt::WatchedGlobal globals[] = {{"shared_block", 0x2000, 64, false}};
        smt::CountryWriteWatchLayout watch = build->country_write_watch;
        watch.globals = globals;
        watch.global_count = 1;
        std::uint32_t choice = 0;
        check(smt::parse_watch_choice(L"save", watch, choice) && choice == smt::watch_save, "`save` alone is a valid choice");
        check(!smt::parse_watch_choice(L"save,save", watch, choice) && choice == 0, "`save` twice is refused");
        wchar_t log_path[MAX_PATH];
        GetTempPathW(MAX_PATH, log_path);
        std::wstring log = std::wstring(log_path) + L"save_sections_test_" + std::to_wstring(GetCurrentProcessId()) + L".jsonl";
        DeleteFileW(log.c_str());
        check(smt::configure_country_write_watch(image, 0x3000, weekly, watch, smt::watch_save, log.c_str()), "the watch binds with `save` alone");
        // The model sections: four, one of which stores into the watched global.
        smt::SaveSection sections[4];
        for (std::size_t i = 0; i < 4; ++i) {
            static const char* keys[] = {"species_db", "country", "ships", "fleet"};
            unsigned char* site = runs + i * 16;
            static const std::uint8_t run[] = {0x48, 0x8b, 0xd7, 0x48, 0x8d, 0x4b, 0x40, 0xff, 0x50, 0x08};
            std::memcpy(site, run, sizeof run);
            sections[i] = smt::SaveSection{keys[i], rva(site), sizeof run, {}, {{1, 2, 7, 0}, {2, 1, 3, 0x40}}, false};
            std::memcpy(sections[i].original, run, sizeof run);
        }
        local.save_sections.sections = sections;
        local.save_sections.section_count = 4;
        check(smt::configure_save_sections(base, local, smt::SaveSectionsMode::watch), "the save watch's hooks are prepared");
        smt::configure_save_watch(sections, 4);
        smt::original_gamestate_writer = &model_gamestate_writer;
        Save save = make_save(99, 4);
        // Section 2 ("ships") stores into the shared block: a model of a section writing outside its output.
        struct Storing { static std::uintptr_t write(Section* s, void* w) {
            *reinterpret_cast<volatile std::uint32_t*>(static_cast<unsigned char*>(static_cast<void*>(s->vtable[0])) + 8) = 0x5a5a;
            return write_section(s, w); } };
        static void* storing_vtable[2] = {image + 0x2000, reinterpret_cast<void*>(&Storing::write)};
        save.sections[2].vtable = storing_vtable;
        const std::string plain = run_save(save, false);
        save.sections[2].vtable = storing_vtable;
        *reinterpret_cast<std::uint32_t*>(image + 0x2008) = 0;
        // Section 3 ("fleet") samples another thread inside its window: with the world stopped it stands still.
        static std::atomic<long long> ticks{0};
        static std::atomic<bool> ticking{true};
        static bool stopped_inside = false, still_inside = false;
        struct Sampling { static std::uintptr_t write(Section* s, void* w) {
            stopped_inside = smt::world_stopped();
            const long long before = ticks;
            Sleep(20);
            still_inside = ticks == before;
            return write_section(s, w); } };
        static void* sampling_vtable[2] = {nullptr, reinterpret_cast<void*>(&Sampling::write)};
        save.sections[3].vtable = sampling_vtable;
        HANDLE ticker = CreateThread(nullptr, 0, [](void*) -> DWORD { while (ticking) ++ticks; return 0; }, nullptr, 0, nullptr);
        check(ticker != nullptr, "the ticking thread");
        while (ticks < 1000) Sleep(1);
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring watch_line = self;
        watch_line = watch_line.substr(0, watch_line.find_last_of(L"\\/") + 1) + L"stellaris_mt_save_watch.jsonl";
        DeleteFileW(watch_line.c_str());
        const std::string watched = run_save(save, true);
        const long long after_save = ticks;
        Sleep(20);
        check(stopped_inside && still_inside, "inside a section's window the world is stopped: another thread stands still");
        check(ticks > after_save && !smt::world_stopped(), "after the save the other thread runs again");
        ticking = false;
        WaitForSingleObject(ticker, 5000);
        CloseHandle(ticker);
        save.sections[3].vtable = section_vtable;
        check(watched == plain, "the save is the same text inside the windows");
        check(*reinterpret_cast<std::uint32_t*>(image + 0x2008) == 0x5a5a, "the store into the watched global lands");
        smt::flush_country_write_watch();
        const auto totals = smt::save_split_totals();
        check(totals.watched == 4, "every section ran in its own window (" + std::to_string(totals.watched) + ")");
        const auto stop = smt::world_stop_totals();
        check(stop.stops == 4 && stop.refused == 0 && stop.resumed_early == 0 && stop.most_threads >= 5,
              "one stop per section, none refused or resumed early, the pool's workers and the ticker suspended (" +
                  std::to_string(stop.stops) + " stops, " + std::to_string(stop.most_threads) + " threads)");
        {
            std::ifstream watch_in(watch_line.c_str());
            std::stringstream watch_text;
            watch_text << watch_in.rdbuf();
            const std::string line = watch_text.str();
            check(line.find("{\"type\":\"save_watch\",\"saves\":") == 0 && line.find("\"watched\":4,") != std::string::npos &&
                      line.find("\"stops\":4,\"refused\":0,") != std::string::npos && line.find("\"resumed_early\":0,") != std::string::npos &&
                      std::count(line.begin(), line.end(), '\n') == 1,
                  "the save's one line beside the module counts the windows and the stops (" + line + ")");
        }
        DeleteFileW(watch_line.c_str());
        std::ifstream in(log.c_str());
        std::stringstream text;
        text << in.rdbuf();
        const std::string lines = text.str();
        check(lines.find("\"type\":\"start\"") != std::string::npos && lines.find("\"save\":true") != std::string::npos, "the start line says `save`");
        char site[32];
        std::snprintf(site, sizeof site, "\"site\":\"0x%llx\"", static_cast<unsigned long long>(sections[2].site));
        // The trip lines, one by one: exactly the store of "ships", under `save`, with its site and the global it hit.
        std::vector<std::string> trips;
        for (std::size_t from = 0; from < lines.size();) {
            const std::size_t end = lines.find('\n', from);
            const std::string one = lines.substr(from, end == std::string::npos ? std::string::npos : end - from);
            if (one.find("\"type\":\"trip\"") != std::string::npos) trips.push_back(one);
            from = end == std::string::npos ? lines.size() : end + 1;
        }
        check(!trips.empty(), "the store is logged");
        for (const auto& one : trips)
            check(one.find("\"candidate\":\"save\"") != std::string::npos && one.find("\"section\":\"ships\"") != std::string::npos &&
                  one.find(site) != std::string::npos && one.find("\"global\":\"shared_block\"") != std::string::npos,
                  "every trip is the store of `ships`, under `save`, with its site and the global: sections that wrote only "
                  "their output are not logged (" + one + ")");
        for (const char* key : {"species_db", "country", "ships", "fleet"})
            check(lines.find(std::string("{\"type\":\"save_section\",\"section\":\"") + key + "\"") != std::string::npos,
                  std::string("a save_section line proves the window of ") + key);
        DeleteFileW(log.c_str());
        std::printf("save_sections_test watch: 4 sections in their own windows, one store outside its output logged under its section\n");
        return 0;
    }

    // ---- part 1 ----
    const int splices = splice_cases();

    // ---- part 2: the mid-routine path ----
    {
        smt::SaveSection one{"date", rva(ss_site), 10, {0x48, 0x8b, 0xd7, 0x48, 0x8d, 0x4b, 0x40, 0xff, 0x50, 0x08},
                             {{1, 2, 7, 0}, {2, 1, 3, 0x40}}, false};
        local.save_sections.sections = &one;
        local.save_sections.section_count = 1;
        local.save_sections.writer = {rva(reinterpret_cast<const void*>(&ss_routine)),
                                      static_cast<std::uint32_t>(ss_routine_end - reinterpret_cast<const unsigned char*>(&ss_routine)), ""};
        std::vector<unsigned char> before(ss_site, ss_site + 10);
        check(smt::configure_save_sections(base, local, smt::SaveSectionsMode::split), "one section's hook is prepared");
        check(smt::apply_save_sections(), "the site is written");
        check(std::memcmp(ss_site, before.data(), 10) != 0, "the site holds the jump");
        alignas(16) unsigned char container[0x80]{};
        void* recording = recording_vtable;
        std::memcpy(container + 0x40, &recording, sizeof recording);
        int writer_stand_in = 0;
        const std::uintptr_t result = ss_routine(container, &writer_stand_in);
        check(result == 0xabcdef && seen_object == container + 0x40 && seen_writer == &writer_stand_in,
              "the handler makes the run's call with its object and writer, and the routine gets its result");
        check(smt::apply_save_sections(true) && !std::memcmp(ss_site, before.data(), 10), "the site's bytes are back");
        seen_object = seen_writer = nullptr;
        check(ss_routine(container, &writer_stand_in) == 0xabcdef && seen_object == container + 0x40, "the restored routine runs as before");
    }

    // ---- part 3: the split ----
    smt::SaveSection sections[model_sections];
    for (std::size_t i = 0; i < model_sections; ++i) {
        static const std::uint8_t run[] = {0x48, 0x8b, 0xd7, 0x48, 0x8d, 0x4b, 0x40, 0xff, 0x50, 0x08};
        unsigned char* site = runs + i * 16;
        std::memcpy(site, run, sizeof run);
        sections[i] = smt::SaveSection{"section", rva(site), sizeof run, {}, {{1, 2, 7, 0}, {2, 1, 3, 0x40}}, false};
        std::memcpy(sections[i].original, run, sizeof run);
    }
    local.save_sections.sections = sections;
    local.save_sections.section_count = model_sections;
    check(smt::configure_save_sections(base, local, smt::SaveSectionsMode::split), "the split's hooks are prepared");
    smt::capture_save_split_log_for_tests(&capture_split_line);
    smt::original_gamestate_writer = &model_gamestate_writer;
    std::mt19937 random(2026);
    int saves = 0;
    std::size_t bytes = 0;
    for (int round = 0; round < 40; ++round) {
        smt::reset_save_split_for_tests();
        std::size_t parallel = 0;
        for (auto& s : sections) { s.parallel = random() % 2; parallel += s.parallel; }
        Save save = make_save(500 + round, model_sections);
        const std::int32_t capacity = round % 2 ? 64 : 1 << 22;
        const std::string serial = run_save(save, false, capacity);
        const std::string verifying = run_save(save, true, capacity);
        auto totals = smt::save_split_totals();
        check(verifying == serial, "round " + std::to_string(round) + ": the verifying save is the serial save");
        check(totals.state == (parallel ? smt::SaveSplitState::verified : smt::SaveSplitState::unverified) &&
              totals.verified == parallel && totals.mismatches == 0, "round " + std::to_string(round) + ": the verifying save proves its sections");
        for (int again = 0; again < 3; ++again) {
            const std::string split = run_save(save, true, capacity);
            check(split == serial, "round " + std::to_string(round) + ": the split save is the serial save, byte for byte");
            bytes += split.size();
            ++saves;
        }
        totals = smt::save_split_totals();
        check(totals.deferred == (parallel ? 3 * parallel : 0), "round " + std::to_string(round) + ": every parallel section was spliced");
        check(totals.split_saves == (parallel ? 3u : 0u), "round " + std::to_string(round) + ": every split save is counted");
        check(live_storages == 0, "round " + std::to_string(round) + ": every private storage is released");
    }

    check(split_lines_with("save_split: verified: the first save wrote ", "all matched") > 0 &&
          split_lines_with("save_split: OFF") == 0, "a verifying save that matches is logged, and nothing turns the split off");

    // A parallel section whose text depends on what a later section writes: written late, it reads the later value. The
    // verifying save writes the serial text, sees the difference and turns the split off; the next saves stay serial.
    // (A parallel section that writes what another reads changes the other's text, not its own: that is the save watch's
    // to show, and why no section is parallel before its verdict.)
    {
        smt::reset_save_split_for_tests();
        split_lines.clear();
        for (auto& s : sections) s.parallel = false;
        Save save = make_save(4242, model_sections);
        save.sections[12].bumps = true;
        save.sections[9].reads_shared = true;
        sections[9].parallel = true;
        sections[2].parallel = true;
        const std::string serial = run_save(save, false);
        check(run_save(save, true) == serial, "a dirty section: the verifying save still writes the serial text");
        auto totals = smt::save_split_totals();
        check(totals.state == smt::SaveSplitState::refused && totals.mismatches == 1 && totals.verified == 2,
              "a dirty section: the verifying save finds exactly its difference and turns the split off");
        for (int again = 0; again < 2; ++again) check(run_save(save, true) == serial, "a dirty section: later saves are serial and equal");
        totals = smt::save_split_totals();
        check(totals.deferred == 0 && totals.refused_sessions == 2 && totals.off_saves == 2 && totals.unsplittable == 0,
              "a dirty section: nothing is spliced after the refusal");
        // The split turning itself off is loud: one line, with the count and the first section that differed.
        check(split_lines.size() == 1 && split_lines_with("save_split: OFF until the game restarts", "and 1 differed (first: section)") == 1,
              "a dirty section: the split turning itself off is logged once, with its reason");
        check(live_storages == 0, "a dirty section: every private storage is released");
    }

    // Saves the split must leave alone run as without it, verified or not.
    int refusals = 0;
    const auto alone = [&](const char* what, auto prepare, auto undo, bool binary = false) {
        for (const smt::SaveSplitState start : {smt::SaveSplitState::unverified, smt::SaveSplitState::verified}) {
            smt::reset_save_split_for_tests();
            for (auto& s : sections) s.parallel = true;
            Save save = make_save(77, model_sections);
            if (start == smt::SaveSplitState::verified) {
                check(run_save(save, true) == run_save(save, false), std::string(what) + ": a verifying save first");
                check(smt::save_split_totals().state == smt::SaveSplitState::verified, std::string(what) + ": verified first");
            }
            prepare();
            const auto before = smt::save_split_totals();
            const std::string seen = run_save(save, true, 64, binary);
            const std::string plain = run_save(save, false, 64, binary);
            undo();
            const auto after = smt::save_split_totals();
            check(seen == plain && after.deferred == before.deferred && after.verified == before.verified &&
                  after.refused_sessions == before.refused_sessions + 1, std::string(what) + ": the save runs as without the split");
            ++refusals;
        }
    };
    split_lines.clear();
    alone("a binary writer", [] {}, [] {}, true);
    alone("an unbuilt token table", [] { field<std::int32_t>(table, layout.lexer_built) = 0x10; }, [] { build_tokens(); });
    alone("a writer that points into itself", [] { self_pointing = true; }, [] { self_pointing = false; });
    alone("a file position before the end", [] { start_behind = true; }, [] { start_behind = false; });
    // Each reason a save is turned away is logged (once per process; each `alone` case is two fresh processes).
    for (const char* reason : {"(a binary writer)", "(the save token table not yet built)", "(a writer that points into itself)",
                               "(a file position before the end of its buffer)"})
        check(split_lines_with("save_split: a save it cannot take ", reason) == 2, std::string("the refusal is logged: ") + reason);
    smt::capture_save_split_log_for_tests(nullptr);

    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    // The save watch, in a process of its own: the watch is bound once per process.
    {
        char self[MAX_PATH];
        check(GetModuleFileNameA(nullptr, self, MAX_PATH) < MAX_PATH, "find the test's own path");
        std::string command = "\"" + std::string(self) + "\" " + argv[1] + " \"" + argv[2] + "\" watch";
        STARTUPINFOA startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        std::fflush(stdout);
        check(CreateProcessA(self, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child), "start the save watch run");
        WaitForSingleObject(child.hProcess, INFINITE);
        DWORD exit_code = 1;
        GetExitCodeProcess(child.hProcess, &exit_code);
        CloseHandle(child.hThread); CloseHandle(child.hProcess);
        check(exit_code == 0, "the save watch run passes");
    }
    std::printf("save_sections_test: %d splices equal a naive build; the mid-routine path makes the run's call and is restored; "
                "%d split saves (%zu bytes) equal the serial save after their verifying save; a dirty section is refused; "
                "%d saves the split leaves alone\n", splices, saves, bytes, refusals);
    return 0;
}
