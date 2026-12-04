#include "save_writer.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <cstring>
#include <initializer_list>

namespace smt {
WriteData original_write_data = nullptr;
WriteToken original_write_token = nullptr;
WriteIndent original_write_indent = nullptr;
WriteKey original_write_key = nullptr;
WriteString original_write_string = nullptr;

namespace {
// Written by configure_save_writer before any hook is enabled; read-only afterwards.
SaveWriterLayout layout{};
const void* plain_write_data = nullptr;
const void* plain_write_text = nullptr;
const void* plain_get_size = nullptr;
using LexerTable = unsigned char* (*)();
LexerTable lexer_table = nullptr;

template <class T> T read(const void* object, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(object) + offset, sizeof(value));
    return value;
}
template <class T> void write(void* object, std::size_t offset, T value) noexcept {
    std::memcpy(static_cast<unsigned char*>(object) + offset, &value, sizeof(value));
}
const void* slot(const void* object, std::size_t slot_offset) noexcept {
    return read<const void*>(read<const void*>(object, 0), slot_offset);
}

// The end of a memory file's blob, when `total` more bytes fit there and the file's size query is the plain one.
// Null otherwise. The caller writes `total` bytes at the result, then calls advance.
char* room_at_end(void* file, std::uint64_t total) noexcept {
    if (slot(file, layout.slot_get_size) != plain_get_size) return nullptr;
    void* blob = read<void*>(file, layout.file_blob);
    if (!blob) return nullptr;
    const auto position = read<std::int32_t>(file, layout.file_position);
    const auto size = read<std::int32_t>(blob, layout.blob_size);
    const auto capacity = read<std::int32_t>(blob, layout.blob_capacity);
    if (size < 0 || position != size || capacity < size || total == 0 ||
        total > static_cast<std::uint64_t>(capacity - size))
        return nullptr;
    return read<char*>(blob, layout.blob_data) + size;
}
void advance(void* file, std::uint64_t total) noexcept {
    void* blob = read<void*>(file, layout.file_blob);
    const auto end = read<std::int32_t>(blob, layout.blob_size) + static_cast<std::int32_t>(total);
    write(blob, layout.blob_size, end);
    write(file, layout.file_position, end);
}

// A text writer over a file whose text write is the plain one (strlen, then the file's data write) and whose data
// write is the memory file's. Only then is "the engine writes this C string" the same as appending its bytes.
void* plain_text_file(const void* writer) noexcept {
    if (read<std::uint8_t>(writer, layout.writer_binary)) return nullptr;
    void* file = read<void*>(writer, layout.writer_file);
    if (!file || slot(file, layout.slot_write_text) != plain_write_text ||
        slot(file, layout.slot_write_data) != plain_write_data)
        return nullptr;
    return file;
}

struct Text { const char* data = nullptr; std::uint64_t length = 0; };
// The C string the engine writes for an engine string object (the token table's entries and the keys are the same
// class): it copies the first `size` bytes, as a 32-bit count, and writes them up to the first NUL.
Text engine_string(const void* string) noexcept {
    // The text field is the standard library's string: 16 bytes of inline text or a pointer, the size, the capacity.
    const auto* body = static_cast<const unsigned char*>(string) + layout.string_text;
    const char* data = read<std::uint64_t>(body, 0x18) >= 0x10 ? read<const char*>(body, 0) : reinterpret_cast<const char*>(body);
    return {data, strnlen(data, static_cast<std::uint32_t>(read<std::uint64_t>(body, 0x10)))};
}
// The table's string for a token, or nothing when the engine would rebuild the table before reading it (the engine's
// own routine then does both) or the id lies outside the strings the table was built for.
bool token_text(std::int32_t id, Text& text) noexcept {
    const unsigned char* table = lexer_table();
    const auto built = read<std::int32_t>(table, layout.lexer_built);
    if (id < 0 || id >= built) return false;
    text = engine_string(read<const unsigned char*>(table, layout.lexer_entries) + static_cast<std::size_t>(id) * layout.lexer_entry_size);
    return true;
}
}

bool save_writer_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& w = build.save_writer;
    for (const Routine* routine : {&w.write_data, &w.get_size, &w.write_text, &w.blob_append, &w.blob_grow, &w.write_token,
                                   &w.write_indent, &w.write_key, &w.write_string, &w.write_token_value, &w.write_many,
                                   &w.write_raw, &w.lexer_table, &w.lexer_rebuild})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    return true;
}

void configure_save_writer(const unsigned char* base, const SaveWriterLayout& reviewed) noexcept {
    layout = reviewed;
    plain_write_data = base + reviewed.write_data.rva;
    plain_write_text = base + reviewed.write_text.rva;
    plain_get_size = base + reviewed.get_size.rva;
    lexer_table = reinterpret_cast<LexerTable>(const_cast<unsigned char*>(base) + reviewed.lexer_table.rva);
}

namespace {
// The activity summary (feature_activity.hpp): writes appended straight into the memory file, and writes left to the
// engine's own routine (no room, an escape, a binary file).
ActivityCounter save_writer_activity{"save_fast_writer", save_fast_writer,
                                     {{activity_work, "save writes appended in place"},
                                      {activity_declined, "left to the engine"}}};
}

void write_data_entry(void* file, const void* data, std::int32_t count) {
    if (count > 0) {
        if (char* at = room_at_end(file, static_cast<std::uint64_t>(count))) {
            std::memcpy(at, data, static_cast<std::size_t>(count));
            advance(file, static_cast<std::uint64_t>(count));
            save_writer_activity.add(0);
            return;
        }
    }
    save_writer_activity.add(1);
    original_write_data(file, data, count);
}

void write_token_entry(void* writer, std::int32_t id) {
    Text text;
    if (id != static_cast<std::int32_t>(layout.token_fixed_point))
        if (void* file = plain_text_file(writer); file && token_text(id, text))
            if (char* at = room_at_end(file, text.length)) {
                std::memcpy(at, text.data, text.length);
                advance(file, text.length);
                save_writer_activity.add(0);
                return;
            }
    save_writer_activity.add(1);
    original_write_token(writer, id);
}

void write_indent_entry(void* writer) {
    Text tab;
    const auto depth = read<std::int32_t>(writer, layout.writer_depth);
    if (depth > 0)
        if (void* file = plain_text_file(writer); file && token_text(static_cast<std::int32_t>(layout.token_indent), tab)) {
            const std::uint64_t total = tab.length * static_cast<std::uint64_t>(depth);
            if (char* at = room_at_end(file, total)) {
                if (tab.length == 1) std::memset(at, tab.data[0], total);
                else for (std::int32_t i = 0; i < depth; ++i) std::memcpy(at + i * tab.length, tab.data, tab.length);
                advance(file, total);
                save_writer_activity.add(0);
                return;
            }
        }
    save_writer_activity.add(1);
    original_write_indent(writer);
}

void write_key_entry(void* writer, const void* string) {
    if (void* file = plain_text_file(writer)) {
        const Text key = engine_string(string);
        if (char* at = room_at_end(file, key.length)) {
            std::memcpy(at, key.data, key.length);
            advance(file, key.length);
            save_writer_activity.add(0);
            return;
        }
    }
    save_writer_activity.add(1);
    original_write_key(writer, string);
}

void write_string_entry(void* writer, const char* text, std::uint8_t no_end_of_line, std::uint8_t unquoted) {
    void* file = text ? plain_text_file(writer) : nullptr;
    if (file) {
        std::uint64_t length = 0;
        bool plain = true;
        if (unquoted) {
            length = std::strlen(text);
        } else {
            // A quote or a backslash is escaped by the engine's own routine.
            while (text[length] && text[length] != '"' && text[length] != '\\') ++length;
            plain = !text[length];
        }
        Text end;
        if (plain && (no_end_of_line || token_text(static_cast<std::int32_t>(layout.token_end_of_line), end))) {
            const std::uint64_t quotes = unquoted ? 0 : 2;
            const std::uint64_t total = length + quotes + end.length;
            if (char* at = room_at_end(file, total)) {
                if (!unquoted) *at++ = '"';
                std::memcpy(at, text, length);
                at += length;
                if (!unquoted) *at++ = '"';
                if (end.length) std::memcpy(at, end.data, end.length);
                advance(file, total);
                save_writer_activity.add(0);
                return;
            }
        }
    }
    save_writer_activity.add(1);
    original_write_string(writer, text, no_end_of_line, unquoted);
}
}
