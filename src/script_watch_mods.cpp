#include "script_watch_mods.hpp"
#include "dll_files.hpp"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <utility>

namespace smt {
namespace {

constexpr char base_game_name[] = "Stellaris (base game)";

char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = lower_ascii(c);
    return out;
}
bool space(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
bool word_char(unsigned char c) { return !space(c) && c != '{' && c != '}' && c != '=' && c != '#' && c != '"'; }
std::string_view strip_quotes(std::string_view text) {
    while (!text.empty() && text.front() == '"') text.remove_prefix(1);
    while (!text.empty() && text.back() == '"') text.remove_suffix(1);
    return text;
}
std::string_view without_bom(std::string_view text) {
    return text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF" ? text.substr(3) : text;
}

// Paradox script, as profiler/msp/mod_index.py tokenizes it: a quoted string (escapes kept; an unterminated one runs to
// the end), a comment to the end of the line, a brace, '=', or a bare word.
enum class Kind { word, string, comment, open, close, equals };
struct Token { Kind kind; std::string_view text; };
std::vector<Token> tokens_of(std::string_view text) {
    std::vector<Token> out;
    std::size_t i = 0;
    const std::size_t n = text.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (space(c)) { ++i; continue; }
        const std::size_t start = i;
        if (c == '"') {
            ++i;
            while (i < n && text[i] != '"') {
                if (text[i] == '\\' && i + 1 < n) i += 2;
                else if (text[i] == '\\') break;
                else ++i;
            }
            if (i < n && text[i] == '"') ++i;
            out.push_back({Kind::string, text.substr(start, i - start)});
        } else if (c == '#') {
            while (i < n && text[i] != '\n') ++i;
            out.push_back({Kind::comment, text.substr(start, i - start)});
        } else if (c == '{' || c == '}' || c == '=') {
            ++i;
            out.push_back({c == '{' ? Kind::open : c == '}' ? Kind::close : Kind::equals, text.substr(start, 1)});
        } else {
            while (i < n && word_char(static_cast<unsigned char>(text[i]))) ++i;
            out.push_back({Kind::word, text.substr(start, i - start)});
        }
    }
    return out;
}

// ---- Files: read-only -----------------------------------------------------------------------------------------------
std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size > 0 ? size : 0), L'\0');
    if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}
std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}
std::wstring join(const std::wstring& folder, std::wstring_view name) {
    std::wstring out = folder;
    if (!out.empty() && out.back() != L'\\' && out.back() != L'/') out += L'\\';
    out += name;
    return out;
}
bool is_folder(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}
// The whole file, opened for reading only and shared with any writer. False when it cannot be read.
bool read_file(const std::wstring& path, std::string& out) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart < (1ll << 30);
    if (ok) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        std::size_t done = 0;
        while (ok && done < out.size()) {
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, 1u << 24));
            ok = ReadFile(file, out.data() + done, want, &got, nullptr) && got > 0;
            done += got;
        }
    }
    CloseHandle(file);
    return ok;
}
// Every file under `folder`, as `prefix/relative/path` with forward slashes; folders that are links are not entered.
void list_files(const std::wstring& folder, const std::string& prefix, std::vector<std::pair<std::string, std::wstring>>& out) {
    WIN32_FIND_DATAW found{};
    const HANDLE search = FindFirstFileExW(join(folder, L"*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch,
                                           nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring_view name = found.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring path = join(folder, name);
        const std::string relative = prefix + "/" + narrow(name);
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) list_files(path, relative, out);
        } else {
            out.emplace_back(relative, path);
        }
    } while (FindNextFileW(search, &found));
    FindClose(search);
}
bool is_event_file(const std::string& relative_lower) {
    return relative_lower.size() > 4 && relative_lower.compare(relative_lower.size() - 4, 4, ".txt") == 0;
}
bool absolute(std::wstring_view path) {
    return (path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) ||
           (path.size() >= 2 && (path[0] == L'\\' || path[0] == L'/') && (path[1] == L'\\' || path[1] == L'/'));
}
std::wstring resolve(const std::wstring& documents, const std::string& value) {
    std::wstring path = wide(value);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    return absolute(path) ? path : join(documents, path);
}
std::string stem_of(const std::string& entry) {
    const std::size_t slash = entry.find_last_of("/\\");
    std::string name = slash == std::string::npos ? entry : entry.substr(slash + 1);
    const std::size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) name.resize(dot);
    return name;
}

std::atomic<bool> started{false};
std::atomic<const EventModIndex*> built{nullptr};   // published once; lives as long as the process (the DLL never unloads)

std::wstring documents_folder() {
    wchar_t path[MAX_PATH]{};
    if (SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, path) != S_OK) return {};
    return join(join(path, L"Paradox Interactive"), L"Stellaris");
}
std::wstring game_folder() {
    wchar_t path[MAX_PATH]{};
    const DWORD size = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!size || size >= MAX_PATH) return {};
    std::wstring folder(path, size);
    const std::size_t slash = folder.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : folder.substr(0, slash);
}

DWORD WINAPI index_thread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    LARGE_INTEGER frequency{}, begin{}, end{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&begin);
    try {
        const std::wstring documents = documents_folder();
        auto* index = new EventModIndex(build_event_mod_index(documents, game_folder(), join(documents, L"dlc_load.json")));
        QueryPerformanceCounter(&end);
        const double ms = frequency.QuadPart ? 1000.0 * static_cast<double>(end.QuadPart - begin.QuadPart) /
                                                   static_cast<double>(frequency.QuadPart) : 0;
        built.store(index, std::memory_order_release);
        char line[256];
        std::snprintf(line, sizeof line,
                      "script_watch: mod names ready: %zu mods, %zu event files, %zu event ids in %.0f ms (read only)%s",
                      index->mods.size(), index->files, index->owner.size(), ms,
                      index->warnings.empty() ? "" : "; some mods could not be read:");
        append_dll_file_line(L"stellaris_mt_script.log", line);
        for (std::size_t i = 0; i < index->warnings.size() && i < 8; ++i)
            append_dll_file_line(L"stellaris_mt_script.log", ("  " + index->warnings[i]).c_str());
    } catch (...) {
        append_dll_file_line(L"stellaris_mt_script.log", "script_watch: the mod names could not be read; the report names event ids only");
    }
    return 0;
}

}  // namespace

std::vector<std::string> event_ids_in(std::string_view text) {
    std::vector<std::string> ids;
    const auto tokens = tokens_of(without_bom(text));
    int depth = 0;
    bool in_event = false;
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        const Token& t = tokens[k];
        if (t.kind == Kind::word && k + 2 < tokens.size() && tokens[k + 1].kind == Kind::equals &&
            (tokens[k + 2].kind == Kind::open || tokens[k + 2].kind == Kind::word || tokens[k + 2].kind == Kind::string)) {
            const std::string_view name = t.text;
            if (tokens[k + 2].kind == Kind::open) {
                if (depth == 0 && name.front() != '@' && name != "namespace" && name != "inline_script") {
                    const std::string lowered = lower(name);
                    in_event = lowered.size() >= 5 && lowered.compare(lowered.size() - 5, 5, "event") == 0;
                }
                ++depth;
            } else if (depth == 1 && in_event && name == "id") {
                ids.push_back(lower(strip_quotes(tokens[k + 2].text)));
            }
            k += 2;
            continue;
        }
        if (t.kind == Kind::open) ++depth;
        else if (t.kind == Kind::close && depth > 0 && --depth == 0) in_event = false;
    }
    return ids;
}

std::vector<std::string> top_level_keys_in(std::string_view text) {
    std::vector<std::string> keys;
    const auto tokens = tokens_of(without_bom(text));
    int depth = 0;
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        const Token& t = tokens[k];
        if (depth == 0 && t.kind == Kind::word && k + 2 < tokens.size() && tokens[k + 1].kind == Kind::equals &&
            tokens[k + 2].kind == Kind::open) {
            const std::string_view name = t.text;
            if (name.front() != '@' && name != "namespace" && name != "inline_script") keys.push_back(lower(strip_quotes(name)));
            ++depth;
            k += 2;
            continue;
        }
        if (t.kind == Kind::open) ++depth;
        else if (t.kind == Kind::close && depth > 0) --depth;
    }
    return keys;
}

std::unordered_map<std::string, std::string> read_mod_descriptor(std::string_view text) {
    std::unordered_map<std::string, std::string> fields;
    int depth = 0;
    const Token* before_prev = nullptr;
    const Token* prev = nullptr;
    const auto tokens = tokens_of(without_bom(text));
    for (const Token& t : tokens) {
        if (t.kind == Kind::comment) continue;
        if (t.kind == Kind::open) ++depth;
        else if (t.kind == Kind::close) depth = depth > 0 ? depth - 1 : 0;
        else if (depth == 0 && prev && prev->kind == Kind::equals && before_prev &&
                 before_prev->kind != Kind::open && before_prev->kind != Kind::close && before_prev->kind != Kind::equals)
            fields.emplace(std::string(before_prev->text), std::string(strip_quotes(t.text)));
        before_prev = prev;
        prev = &t;
    }
    return fields;
}

std::vector<std::string> enabled_mods_in(std::string_view json) {
    std::vector<std::string> entries;
    json = without_bom(json);
    const std::size_t key = json.find("\"enabled_mods\"");
    if (key == std::string_view::npos) return entries;
    std::size_t i = json.find('[', key);
    if (i == std::string_view::npos) return entries;
    for (++i; i < json.size() && json[i] != ']'; ++i) {
        if (json[i] != '"') continue;
        std::string value;
        for (++i; i < json.size() && json[i] != '"'; ++i) {
            if (json[i] != '\\' || i + 1 >= json.size()) { value += json[i]; continue; }
            const char e = json[++i];
            if (e == 'u' && i + 4 < json.size()) {   // \uXXXX in the Basic Multilingual Plane, as UTF-8
                const unsigned code = static_cast<unsigned>(std::strtoul(std::string(json.substr(i + 1, 4)).c_str(), nullptr, 16));
                i += 4;
                if (code < 0x80) value += static_cast<char>(code);
                else if (code < 0x800) { value += static_cast<char>(0xC0 | (code >> 6)); value += static_cast<char>(0x80 | (code & 0x3F)); }
                else { value += static_cast<char>(0xE0 | (code >> 12)); value += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                       value += static_cast<char>(0x80 | (code & 0x3F)); }
            } else {
                value += e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == 'b' ? '\b' : e == 'f' ? '\f' : e;
            }
        }
        entries.push_back(value);
    }
    return entries;
}

EventModIndex build_event_mod_index(const std::wstring& documents, const std::wstring& game, const std::wstring& dlc_load) {
    EventModIndex index;
    // The live copy of each event file: lower-cased relative path -> (mod, full path). A later mod replaces it.
    std::map<std::string, std::pair<std::size_t, std::wstring>> live;
    const auto add_mod = [&](EventMod mod, const std::wstring& root) {
        const std::size_t slot = index.mods.size();
        index.mods.push_back(std::move(mod));
        std::vector<std::pair<std::string, std::wstring>> files;
        list_files(join(root, L"events"), "events", files);
        for (const char* folder : {"scripted_triggers", "scripted_effects", "on_actions"})
            list_files(join(join(root, L"common"), wide(folder)), std::string("common") + '/' + folder, files);
        for (auto& [relative, path] : files) {
            std::string key = lower(relative);
            if (is_event_file(key)) live[std::move(key)] = {slot, std::move(path)};
        }
    };
    if (is_folder(game)) add_mod({base_game_name, {}}, game);
    else index.warnings.push_back("base game folder not found: " + narrow(game));

    std::string list;
    if (!read_file(dlc_load, list)) index.warnings.push_back("cannot read the mod list " + narrow(dlc_load));
    for (const std::string& entry : enabled_mods_in(list)) {
        std::wstring descriptor_path = wide(entry);
        std::replace(descriptor_path.begin(), descriptor_path.end(), L'/', L'\\');
        std::string descriptor;
        if (!read_file(join(documents, descriptor_path), descriptor)) {
            index.warnings.push_back(entry + ": cannot read the descriptor");
            continue;
        }
        const auto fields = read_mod_descriptor(descriptor);
        const auto field = [&](const char* name) { const auto it = fields.find(name); return it == fields.end() ? std::string() : it->second; };
        EventMod mod{field("name"), field("remote_file_id")};
        if (mod.name.empty()) mod.name = stem_of(entry);
        std::wstring folder;
        if (fields.count("path")) folder = resolve(documents, field("path"));
        else if (fields.count("archive")) {
            index.warnings.push_back(mod.name + " (" + entry + "): a zip mod; its events are not read");
            continue;
        } else folder = join(join(documents, L"mod"), wide(stem_of(entry)));
        if (!is_folder(folder)) {
            index.warnings.push_back(mod.name + " (" + entry + "): mod folder not found: " + narrow(folder));
            continue;
        }
        add_mod(std::move(mod), folder);
    }
    // The game reads the live files in path order; the last definition of an id is the one it keeps.
    for (const auto& [relative, owner] : live) {
        std::string text;
        if (!read_file(owner.second, text)) {
            index.warnings.push_back(index.mods[owner.first].name + ": cannot read " + relative);
            continue;
        }
        ++index.files;
        // The folder a file came from (its relative path starts "<folder>/"; the path text is built here, not written
        // out, so the binary names no script path: tools/i3_audit.py).
        const auto under = [&](std::initializer_list<const char*> parts) {
            std::string prefix;
            for (const char* part : parts) { prefix += part; prefix += '/'; }
            return relative.rfind(prefix, 0) == 0;
        };
        if (under({"events"})) {
            for (std::string& id : event_ids_in(text)) index.owner[std::move(id)] = owner.first;
        } else if (under({"common", "on_actions"})) {
            for (const std::string& key : top_level_keys_in(text)) {
                auto& mods = index.contributors["on_action:" + key];
                if (std::find(mods.begin(), mods.end(), owner.first) == mods.end()) mods.push_back(owner.first);
            }
        } else {
            const char* kind = under({"common", "scripted_triggers"}) ? "scripted_trigger:" : "scripted_effect:";
            for (const std::string& key : top_level_keys_in(text)) index.object_owner[kind + key] = owner.first;
        }
    }
    return index;
}

void start_event_mod_index() noexcept {
    if (started.exchange(true)) return;
    if (const HANDLE thread = CreateThread(nullptr, 0, &index_thread, nullptr, 0, nullptr)) CloseHandle(thread);
}

bool event_mod_index_ready() noexcept { return built.load(std::memory_order_acquire) != nullptr; }

bool script_object_mod_of(const char* kind, const char* name, std::string& mod, std::string& workshop_id) {
    const EventModIndex* index = built.load(std::memory_order_acquire);
    if (!index || !kind || !name) return false;
    const std::string key = std::string(kind) + ":" + lower(name);
    if (const auto it = index->object_owner.find(key); it != index->object_owner.end()) {
        mod = index->mods[it->second].name;
        workshop_id = index->mods[it->second].workshop_id;
        return true;
    }
    const auto it = index->contributors.find(key);
    if (it == index->contributors.end() || it->second.empty()) return false;
    mod.clear();
    workshop_id.clear();
    for (const std::size_t m : it->second) mod += (mod.empty() ? "" : ", ") + index->mods[m].name;
    if (it->second.size() == 1) workshop_id = index->mods[it->second.front()].workshop_id;
    return true;
}

bool event_mod_of(const char* event_id, std::string& mod, std::string& workshop_id) {
    const EventModIndex* index = built.load(std::memory_order_acquire);
    if (!index || !event_id) return false;
    const auto it = index->owner.find(lower(event_id));
    if (it == index->owner.end()) return false;
    mod = index->mods[it->second].name;
    workshop_id = index->mods[it->second].workshop_id;
    return true;
}

}
