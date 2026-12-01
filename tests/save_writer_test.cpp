// Feature save_fast_writer: the engine's memory-file and save-writer routines, extracted from the installed
// executable, write the same random save text twice: plain, and behind the production hooks (installed with MinHook
// on the relocated entries, as in the game). Every file must end with the same bytes, size, position and overflow
// flag, the files with their own text or data write must have seen the same calls, and the token table must have
// been rebuilt as often.
// Then the fast paths are shown to be taken (no engine routine runs for text that fits a plain memory file) and each
// case the hooks leave to the engine is shown to reach it. Usage: save_writer_test.exe <build-id> <save_writer.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
#include "save_writer.hpp"
#include "smt_api.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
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
    check(input, "open private save writer fixture");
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

// ---- what the routines call outside themselves (4.6.0 addresses) ------------------------------------------------------
const std::uint64_t rva_memcpy = P(0x21dcc30), rva_memchr = P(0x21dd580), rva_allocate = P(0x21da1b4), rva_release = P(0x21da1ac),
                        rva_release_string = P(0x1d1c5d0), rva_string_assign = P(0x173dd0), rva_string_replace = P(0x1ce23e0),
                        rva_growth_factor = P(0x278c3e0), rva_array_vtable = P(0x24d3be0), rva_quote = P(0x24d2b70),
                        rva_escaped_backslash = P(0x2766f44), rva_escaped_quote = P(0x25608d8);
static void* engine_memcpy(void* to, const void* from, std::size_t count) { return std::memcpy(to, from, count); }
static void* engine_memchr(const void* at, int value, std::size_t count) { return const_cast<void*>(std::memchr(at, value, count)); }
static void* engine_allocate(std::uint32_t count) { return std::malloc(count); }
static void engine_release(void* block) { std::free(block); }
// A grown array releases its old storage through its own virtual table (slot 3).
static void release_array_storage(void* array) { std::free(*reinterpret_cast<void**>(static_cast<unsigned char*>(array) + 8)); }
static void keep_inline_storage(void*) {}

// The engine's string class: a kind, then the standard string at +0x10 (16 inline bytes or a pointer, size, capacity).
struct EngineString { std::uint64_t kind = 0, unused = 0; union { char text[16]; char* heap; }; std::uint64_t size = 0, capacity = 15; };
static_assert(sizeof(EngineString) == 0x30 && offsetof(EngineString, text) == 0x10 && offsetof(EngineString, size) == 0x20);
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
constexpr int token_count = 0x170;
static EngineString tokens[token_count];
static unsigned char table[0x100];
static int rebuilds = 0;
static unsigned char* fake_lexer_table() { return table; }
template <class T> static T& field(void* object, std::size_t offset) { return *reinterpret_cast<T*>(static_cast<unsigned char*>(object) + offset); }
static smt::SaveWriterLayout layout;
static void fake_lexer_rebuild() { ++rebuilds; field<std::int32_t>(table, layout.lexer_built) = field<std::int32_t>(table, layout.lexer_wanted); }

// ---- files and writers ---------------------------------------------------------------------------------------------------
[[noreturn]] static void unexpected_virtual() { std::fprintf(stderr, "FAIL: an unexpected virtual call on a test file\n"); std::exit(1); }
static void* blob_vtable[4] = {nullptr, nullptr, nullptr, reinterpret_cast<void*>(&release_array_storage)};
struct Blob { void** vtable = blob_vtable; char* data = nullptr; std::int32_t capacity = 0, size = 0; };
struct File {
    void** vtable = nullptr;
    unsigned char body[0x98]{};
    Blob blob;
    std::vector<char> fixed;
    std::string foreign_log;
};
static_assert(offsetof(File, body) == 8);
static void* plain_vtable[20];
static void* other_size_vtable[20];
static void* foreign_vtable[20];
// Memory files of a subclass that replaces only the text write, or only the data write: each logs its call, then
// does what the memory file does.
static void* other_text_vtable[20];
static void* other_data_vtable[20];
static std::int32_t other_get_size(File* file) { return file->blob.size; }
static void foreign_write_text(File* file, const char* text) { file->foreign_log += 'T'; file->foreign_log += text; file->foreign_log += '|'; }
static void foreign_write_data(File* file, const void* data, std::int32_t count) {
    file->foreign_log += 'D';
    file->foreign_log.append(static_cast<const char*>(data), count > 0 ? count : 0);
    file->foreign_log += '|';
}
static void logging_write_text(File* file, const char* text) {
    file->foreign_log += 'T';
    reinterpret_cast<void (*)(File*, const char*)>(routines[write_text].entry)(file, text);
}
static void logging_write_data(File* file, const void* data, std::int32_t count) {
    file->foreign_log += 'D';
    reinterpret_cast<smt::WriteData>(routines[write_data].entry)(file, data, count);
}
enum Kind { blob_roomy, blob_tight, blob_other_size, blob_other_text, blob_other_data, fixed_buffer, foreign, kind_count };
static void make_file(File& f, Kind kind) {
    f.vtable = kind == foreign ? foreign_vtable : kind == blob_other_size ? other_size_vtable :
               kind == blob_other_text ? other_text_vtable : kind == blob_other_data ? other_data_vtable : plain_vtable;
    if (kind == fixed_buffer) {
        f.fixed.assign(600, 0);
        field<char*>(&f, 0x88) = f.fixed.data();
        field<std::int32_t>(&f, 0x98) = 600;
        return;
    }
    f.blob.capacity = kind == blob_tight ? 8 : 1 << 22;
    f.blob.data = static_cast<char*>(std::malloc(f.blob.capacity));
    field<Blob*>(&f, layout.file_blob) = &f.blob;
}
struct Writer { unsigned char bytes[0x20]{}; };
static Writer writer_for(File& f, bool binary = false) {
    Writer w;
    field<File*>(&w, layout.writer_file) = &f;
    field<std::uint8_t>(&w, layout.writer_binary) = binary;
    return w;
}

// What a reader of the file gets, and the state the next write depends on.
static std::string state_of(File& f, Kind kind) {
    std::string state;
    char line[96];
    if (kind == foreign) return f.foreign_log;
    if (kind == fixed_buffer) {
        std::snprintf(line, sizeof line, "size=%d position=%d overflow=%d:", field<std::int32_t>(&f, 0x90),
                      field<std::int32_t>(&f, layout.file_position), field<std::uint8_t>(&f, 0x9c));
        return line + std::string(f.fixed.data(), field<std::int32_t>(&f, 0x90));
    }
    std::snprintf(line, sizeof line, "size=%d position=%d:", f.blob.size, field<std::int32_t>(&f, layout.file_position));
    return line + std::string(f.blob.data, f.blob.size) + " calls=" + f.foreign_log;
}

// ---- the save text -------------------------------------------------------------------------------------------------------
static std::vector<std::string> keys, texts;
static EngineString key_objects[8];
static const int usable_tokens[] = {0x10, 0x11, 1, 2, 3, 4, 5, 0x20, 0x16f};
static smt::WriteToken call_token;
static smt::WriteIndent call_indent;
static smt::WriteKey call_key;
static smt::WriteString call_string;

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
    set_text(tokens[4], "", 0);
    set_text(tokens[5], "a_token_longer_than_the_inline_text", 35);
    set_text(tokens[0x20], "ab\0cd", 5);  // written up to the first NUL
    field<EngineString*>(table, layout.lexer_entries) = tokens;
    field<std::int32_t>(table, layout.lexer_built) = token_count;
    field<std::int32_t>(table, layout.lexer_wanted) = token_count;
}

static std::array<std::string, kind_count> run_save(std::uint32_t seed, int operations) {
    std::array<File, kind_count> files;
    std::array<Writer, kind_count> writers;
    for (int k = 0; k < kind_count; ++k) { make_file(files[k], static_cast<Kind>(k)); writers[k] = writer_for(files[k]); }
    build_tokens();
    rebuilds = 0;
    std::mt19937 random(seed);
    char block[64];
    for (int i = 0; i < operations; ++i) {
        const int k = random() % kind_count;
        File& file = files[k];
        Writer& w = writers[k];
        switch (random() % 12) {
        case 0: case 1: call_token(&w, usable_tokens[random() % (sizeof usable_tokens / sizeof *usable_tokens)]); break;
        case 2: case 3: field<std::int32_t>(&w, layout.writer_depth) = static_cast<int>(random() % 14) - 1; call_indent(&w); break;
        case 4: case 5: call_key(&w, &key_objects[random() % 8]); break;
        case 6: case 7: case 8: call_string(&w, texts[random() % texts.size()].c_str(), random() % 2, random() % 2); break;
        case 9: {  // a raw data write through the file's own slot, as every engine caller does
            const std::int32_t count = random() % 41;
            for (auto& c : block) c = static_cast<char>('A' + random() % 26);
            reinterpret_cast<smt::WriteData>(file.vtable[layout.slot_write_data / 8])(&file, block, count);
            break;
        }
        case 10:  // seek back inside what is written: the next write overwrites, then appends
            if (k != foreign) {
                const std::int32_t size = k == fixed_buffer ? field<std::int32_t>(&file, 0x90) : file.blob.size;
                field<std::int32_t>(&file, layout.file_position) = size ? static_cast<std::int32_t>(random() % (size + 1)) : 0;
            }
            break;
        default:  // the table's counts differ now and then: the engine rebuilds before the next token at or above `built`
            if (random() % 40 == 0) field<std::int32_t>(table, layout.lexer_built) = static_cast<std::int32_t>(random() % 0x12);
        }
        // Back to the end, so most writes are appends, as in a save.
        if (k != foreign && random() % 3) {
            field<std::int32_t>(&file, layout.file_position) = k == fixed_buffer ? field<std::int32_t>(&file, 0x90) : file.blob.size;
        }
    }
    std::array<std::string, kind_count> states;
    for (int k = 0; k < kind_count; ++k) {
        states[k] = state_of(files[k], static_cast<Kind>(k));
        if (files[k].blob.data) std::free(files[k].blob.data);
    }
    states[foreign] += " rebuilds=" + std::to_string(rebuilds);
    return states;
}

// ---- recorders standing in for the engine's routines -----------------------------------------------------------------
static int reached_engine = 0;
static void record_data(void*, const void*, std::int32_t) { ++reached_engine; }
static void record_token(void*, std::int32_t) { ++reached_engine; }
static void record_indent(void*) { ++reached_engine; }
static void record_key(void*, const void*) { ++reached_engine; }
static void record_string(void*, const char*, std::uint8_t, std::uint8_t) { ++reached_engine; }

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::save_fast_writer), "named build offers the fast save writer");
    layout = build->save_writer;
    read_fixture(argv[2]);
    const smt::Routine* reviewed[routine_count] = {
        &layout.write_data, &layout.get_size, &layout.write_text, &layout.blob_append, &layout.blob_grow, &layout.write_token,
        &layout.write_indent, &layout.write_key, &layout.write_string, &layout.write_token_value, &layout.write_many,
        &layout.write_raw, &layout.lexer_table, &layout.lexer_rebuild};
    for (int i = 0; i < routine_count; ++i)
        check(routines[i].rva == reviewed[i]->rva && routines[i].code.size() == reviewed[i]->size, "fixture routines are the build's");

    // Fingerprints through the production check, at base + rva in a fake image.
    constexpr std::size_t image_slot = 0x1000;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, routine_count * image_slot, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    smt::BuildAdapter local = *build;
    smt::Routine* placed[routine_count] = {
        &local.save_writer.write_data, &local.save_writer.get_size, &local.save_writer.write_text, &local.save_writer.blob_append,
        &local.save_writer.blob_grow, &local.save_writer.write_token, &local.save_writer.write_indent, &local.save_writer.write_key,
        &local.save_writer.write_string, &local.save_writer.write_token_value, &local.save_writer.write_many,
        &local.save_writer.write_raw, &local.save_writer.lexer_table, &local.save_writer.lexer_rebuild};
    for (int i = 0; i < routine_count; ++i) {
        std::memcpy(image + i * image_slot, routines[i].code.data(), routines[i].code.size());
        placed[i]->rva = i * image_slot;
    }
    check(!smt::save_writer_routines_match(image, local), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, routine_count * image_slot, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::save_writer_routines_match(image, local), "all fourteen routines match their reviewed bytes");
    int refused = 0;
    for (int i = 0; i < routine_count; ++i) {
        unsigned char& byte = image[i * image_slot + routines[i].code.size() / 2];
        byte ^= 0x01;
        check(!smt::save_writer_routines_match(image, local), "a modified routine is refused");
        byte ^= 0x01;
        const std::size_t size = placed[i]->size;
        placed[i]->size = 0;
        check(!smt::save_writer_routines_match(image, local), "a missing routine is refused");
        placed[i]->size = size;
        refused += 2;
    }
    check(smt::save_writer_routines_match(image, local), "the image matches again");
    VirtualFree(image, 0, MEM_RELEASE);

    // Relocate: first to learn each entry, then again with every call bound.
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
        // A temporary token's array keeps its inline storage when it grows.
        void* release = reinterpret_cast<void*>(&keep_inline_storage);
        std::memcpy(r.space.data(rva_array_vtable) + 0x18, &release, sizeof release);
    }
    const float growth = 2.0f;
    std::memcpy(routines[blob_grow].space.data(rva_growth_factor), &growth, sizeof growth);
    std::memcpy(routines[write_string].space.data(rva_quote), "\"", 2);
    std::memcpy(routines[write_string].space.data(rva_escaped_backslash), "\\\\", 3);
    std::memcpy(routines[write_string].space.data(rva_escaped_quote), "\\\"", 3);

    // The production code names the engine by base + rva; here the base is the lowest relocated entry.
    const unsigned char* base = routines[0].entry;
    for (auto& r : routines) if (r.entry < base) base = r.entry;
    smt::SaveWriterLayout bound = layout;
    const auto from_base = [base](const void* address) { return reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(base); };
    bound.write_data.rva = from_base(routines[write_data].entry);
    bound.write_text.rva = from_base(routines[write_text].entry);
    bound.get_size.rva = from_base(routines[get_size].entry);
    bound.lexer_table.rva = from_base(reinterpret_cast<const void*>(&fake_lexer_table));
    smt::configure_save_writer(base, bound);

    for (auto* vtable : {plain_vtable, other_size_vtable, foreign_vtable, other_text_vtable, other_data_vtable})
        for (int i = 0; i < 20; ++i) vtable[i] = reinterpret_cast<void*>(&unexpected_virtual);
    for (auto* vtable : {plain_vtable, other_size_vtable, other_text_vtable, other_data_vtable}) {
        vtable[layout.slot_write_text / 8] = routines[write_text].entry;
        vtable[layout.slot_write_data / 8] = routines[write_data].entry;
        vtable[layout.slot_get_size / 8] = routines[get_size].entry;
    }
    other_text_vtable[layout.slot_write_text / 8] = reinterpret_cast<void*>(&logging_write_text);
    other_data_vtable[layout.slot_write_data / 8] = reinterpret_cast<void*>(&logging_write_data);
    other_size_vtable[layout.slot_get_size / 8] = reinterpret_cast<void*>(&other_get_size);
    foreign_vtable[layout.slot_write_text / 8] = reinterpret_cast<void*>(&foreign_write_text);
    foreign_vtable[layout.slot_write_data / 8] = reinterpret_cast<void*>(&foreign_write_data);

    keys = {"", "k", "name", "a_key_longer_than_fifteen_bytes", std::string("nul\0inside", 10), "id", "flags", "x"};
    for (int i = 0; i < 8; ++i) set_text(key_objects[i], keys[i].data(), keys[i].size());
    texts = {"", "a", "Blorg Commonality", "with \"quotes\" inside", "back\\slash", "\\", "\"", "trailing\\",
             "a_text_longer_than_fifteen_bytes_without_escapes", std::string(3000, 'z'), "tab\tand\nnewline", "\"\\\"\\"};
    call_token = reinterpret_cast<smt::WriteToken>(routines[write_token].entry);
    call_indent = reinterpret_cast<smt::WriteIndent>(routines[write_indent].entry);
    call_key = reinterpret_cast<smt::WriteKey>(routines[write_key].entry);
    call_string = reinterpret_cast<smt::WriteString>(routines[write_string].entry);

    // 1. The same saves, plain and hooked.
    constexpr int saves = 24, operations = 6000;
    std::vector<std::array<std::string, kind_count>> plain;
    for (int s = 0; s < saves; ++s) plain.push_back(run_save(1000 + s, operations));
    std::size_t bytes = 0;
    for (const auto& save : plain) for (const auto& state : save) bytes += state.size();
    check(plain[0][blob_roomy].size() > 20000 && plain[0][fixed_buffer].find("overflow=1") != std::string::npos &&
          plain[0][foreign].find("rebuilds=0") == std::string::npos, "the saves write text, overflow the fixed buffer and rebuild the table");

    std::vector<unsigned char> before[5];
    const Name hooked[5] = {write_data, write_token, write_indent, write_key, write_string};
    for (int i = 0; i < 5; ++i) before[i].assign(routines[hooked[i]].entry, routines[hooked[i]].entry + routines[hooked[i]].code.size());
    check(MH_Initialize() == MH_OK, "MinHook");
    check(MH_CreateHook(routines[write_data].entry, reinterpret_cast<void*>(&smt::write_data_entry), reinterpret_cast<void**>(&smt::original_write_data)) == MH_OK &&
          MH_CreateHook(routines[write_token].entry, reinterpret_cast<void*>(&smt::write_token_entry), reinterpret_cast<void**>(&smt::original_write_token)) == MH_OK &&
          MH_CreateHook(routines[write_indent].entry, reinterpret_cast<void*>(&smt::write_indent_entry), reinterpret_cast<void**>(&smt::original_write_indent)) == MH_OK &&
          MH_CreateHook(routines[write_key].entry, reinterpret_cast<void*>(&smt::write_key_entry), reinterpret_cast<void**>(&smt::original_write_key)) == MH_OK &&
          MH_CreateHook(routines[write_string].entry, reinterpret_cast<void*>(&smt::write_string_entry), reinterpret_cast<void**>(&smt::original_write_string)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on the five entries");
    for (int s = 0; s < saves; ++s) {
        const auto hooked_save = run_save(1000 + s, operations);
        for (int k = 0; k < kind_count; ++k)
            if (hooked_save[k] != plain[s][k]) {
                std::fprintf(stderr, "FAIL: save %d, file kind %d differs behind the hooks\n", s, k);
                return 1;
            }
    }

    // 2. Text that fits a plain memory file never reaches an engine routine, and reads as expected.
    const smt::WriteData engine_data = smt::original_write_data;
    const smt::WriteToken engine_token = smt::original_write_token;
    const smt::WriteIndent engine_indent = smt::original_write_indent;
    const smt::WriteKey engine_key = smt::original_write_key;
    const smt::WriteString engine_string = smt::original_write_string;
    smt::original_write_data = &record_data; smt::original_write_token = &record_token; smt::original_write_indent = &record_indent;
    smt::original_write_key = &record_key; smt::original_write_string = &record_string;
    build_tokens();
    {
        File file; make_file(file, blob_roomy);
        Writer w = writer_for(file);
        field<std::int32_t>(&w, layout.writer_depth) = 2;
        call_indent(&w); call_key(&w, &key_objects[2]); call_token(&w, 1); call_string(&w, "Blorg", 0, 0);
        call_indent(&w); call_key(&w, &key_objects[5]); call_token(&w, 1); call_string(&w, "42", 1, 1); call_token(&w, 0x10);
        call_string(&w, "", 0, 0);
        reinterpret_cast<smt::WriteData>(file.vtable[layout.slot_write_data / 8])(&file, "raw", 3);
        check(reached_engine == 0, "text that fits a plain memory file is written without any engine routine");
        check(state_of(file, blob_roomy) == "size=29 position=29:\t\tname=\"Blorg\"\n\t\tid=42\n\"\"\nraw calls=", "the fast paths write the expected save text");
        const std::int32_t end = file.blob.size;

        // 3. Every case the hooks leave to the engine reaches it, with the file untouched.
        int expected = 0;
        const auto engine_only = [&](const char* why) { ++expected; check(reached_engine == expected && file.blob.size == end, why); };
        call_token(&w, static_cast<std::int32_t>(layout.token_fixed_point)); engine_only("the fixed-point token is the engine's");
        call_token(&w, 4); engine_only("an empty token is the engine's");
        call_token(&w, -1); engine_only("a negative token id is the engine's");
        call_token(&w, token_count); engine_only("a token id past the table is the engine's");
        call_string(&w, "a \"quoted\" word", 0, 0); engine_only("a string with a quote is the engine's");
        call_string(&w, "back\\slash", 0, 0); engine_only("a string with a backslash is the engine's");
        call_string(&w, nullptr, 0, 0); engine_only("a null string is the engine's");
        call_string(&w, "", 1, 1); engine_only("nothing to write is the engine's");
        call_key(&w, &key_objects[0]); engine_only("an empty key is the engine's");
        field<std::int32_t>(&w, layout.writer_depth) = 0; call_indent(&w); engine_only("depth zero is the engine's");
        field<std::int32_t>(&w, layout.writer_depth) = 3;
        field<std::int32_t>(table, layout.lexer_built) = 0x10;  // the engine rebuilds before reading token 0x10 or 0x11
        call_indent(&w); engine_only("an indent the table must be rebuilt for is the engine's");
        call_token(&w, 0x10); engine_only("a token the table must be rebuilt for is the engine's");
        call_string(&w, "x", 0, 1); engine_only("an end of line the table must be rebuilt for is the engine's");
        field<std::int32_t>(table, layout.lexer_built) = token_count;
        Writer binary = writer_for(file, true);
        field<std::int32_t>(&binary, layout.writer_depth) = 2;
        call_token(&binary, 1); engine_only("a binary writer's token is the engine's");
        call_indent(&binary); engine_only("a binary writer's indent is the engine's");
        call_key(&binary, &key_objects[2]); engine_only("a binary writer's key is the engine's");
        call_string(&binary, "x", 0, 0); engine_only("a binary writer's string is the engine's");
        const auto data_write = reinterpret_cast<smt::WriteData>(file.vtable[layout.slot_write_data / 8]);
        data_write(&file, "x", 0); engine_only("an empty data write is the engine's");
        data_write(&file, "x", -1); engine_only("a negative data write is the engine's");
        field<std::int32_t>(&file, layout.file_position) = end - 1;
        data_write(&file, "x", 1); engine_only("a write before the end is the engine's");
        call_token(&w, 1); engine_only("a token before the end is the engine's");
        field<std::int32_t>(&file, layout.file_position) = end;
        file.blob.capacity = end + 2;
        call_string(&w, "x", 0, 0); engine_only("a string the blob must grow for is the engine's");
        data_write(&file, "abc", 3); engine_only("a data write the blob must grow for is the engine's");
        field<std::int32_t>(&w, layout.writer_depth) = 3; call_indent(&w); engine_only("an indent the blob must grow for is the engine's");
        call_token(&w, 5); engine_only("a token the blob must grow for is the engine's");
        call_key(&w, &key_objects[3]); engine_only("a key the blob must grow for is the engine's");
        file.blob.capacity = 1 << 22;
        File other; make_file(other, blob_other_size);
        Writer other_writer = writer_for(other);
        call_token(&other_writer, 1); ++expected;
        reinterpret_cast<smt::WriteData>(other.vtable[layout.slot_write_data / 8])(&other, "x", 1); ++expected;
        check(reached_engine == expected && other.blob.size == 0, "a file with another size query is the engine's");
        for (Kind kind : {blob_other_text, blob_other_data}) {
            File subclass; make_file(subclass, kind);
            Writer subclass_writer = writer_for(subclass);
            field<std::int32_t>(&subclass_writer, layout.writer_depth) = 1;
            call_token(&subclass_writer, 1); call_indent(&subclass_writer); call_key(&subclass_writer, &key_objects[2]);
            call_string(&subclass_writer, "x", 0, 0);
            expected += 4;
            check(reached_engine == expected && subclass.blob.size == 0, "a memory file with its own text or data write is the engine's");
            std::free(subclass.blob.data);
        }
        File strange; make_file(strange, foreign);
        Writer strange_writer = writer_for(strange);
        field<std::int32_t>(&strange_writer, layout.writer_depth) = 1;
        call_token(&strange_writer, 1); call_indent(&strange_writer); call_key(&strange_writer, &key_objects[2]); call_string(&strange_writer, "x", 0, 0);
        expected += 4;
        check(reached_engine == expected && strange.foreign_log.empty(), "a file of another class is the engine's");
        File fixed; make_file(fixed, fixed_buffer);
        Writer fixed_writer = writer_for(fixed);
        call_token(&fixed_writer, 1); ++expected;
        reinterpret_cast<smt::WriteData>(fixed.vtable[layout.slot_write_data / 8])(&fixed, "x", 1); ++expected;
        check(reached_engine == expected && field<std::int32_t>(&fixed, layout.file_position) == 0, "a file over a fixed buffer is the engine's");
        std::free(file.blob.data); std::free(other.blob.data);
        std::printf("save_writer_test: %d saves x %d operations x %d file kinds equal plain and hooked (%zu bytes of state); "
                    "fast paths reach no engine routine; %d engine-only cases; %d fingerprint refusals\n",
                    saves, operations, static_cast<int>(kind_count), bytes, expected, refused);
    }
    smt::original_write_data = engine_data; smt::original_write_token = engine_token; smt::original_write_indent = engine_indent;
    smt::original_write_key = engine_key; smt::original_write_string = engine_string;

    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    for (int i = 0; i < 5; ++i)
        check(!std::memcmp(before[i].data(), routines[hooked[i]].entry, before[i].size()), "each hooked entry is restored byte for byte");
    return 0;
}
