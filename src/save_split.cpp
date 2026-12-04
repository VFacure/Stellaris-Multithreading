#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "save_split.hpp"
#include "build_guard.hpp"
#include "country_write_watch.hpp"
#include "feature_activity.hpp"
#include "parallel_pool.hpp"
#include "world_stop.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <utility>

namespace smt {
GamestateWriter original_gamestate_writer = nullptr;

namespace {
template <class T> T read(const void* object, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(object) + offset, sizeof(value));
    return value;
}
template <class T> void write(void* object, std::size_t offset, T value) noexcept {
    std::memcpy(static_cast<unsigned char*>(object) + offset, &value, sizeof(value));
}
const void* slot(const void* object, std::size_t slot_offset) noexcept { return read<const void*>(read<const void*>(object, 0), slot_offset); }

// Written by configure_save_sections before a hook is enabled; read-only afterwards.
SaveSectionsMode mode = SaveSectionsMode::off;
SaveSectionsLayout layout{};
SaveWriterLayout writer_layout{};
const void* plain_write_data = nullptr;
const void* plain_write_text = nullptr;
const void* plain_get_size = nullptr;
using LexerTable = unsigned char* (*)();
LexerTable lexer_table = nullptr;
using BlobGrow = void (*)(void* blob, std::int32_t size);
BlobGrow blob_grow = nullptr;
using ReleaseStorage = void (*)(void* blob);
constexpr std::size_t release_slot = 0x18;  // the blob's slot 3, which the grow check calls on the old storage
// The parallel list, when its file exists (configure_save_sections); otherwise the manifest's flags decide.
bool listed = false;
bool listed_parallel[save_section_capacity]{};
bool parallel(std::size_t section) noexcept { return listed ? listed_parallel[section] : layout.sections[section].parallel; }

// A section written on the workers: the writer as it was at the site, where its text belongs, and its private file.
struct Job {
    std::size_t section = 0;
    void* object = nullptr;
    SectionWrite write = nullptr;
    alignas(16) unsigned char writer[save_writer_clone_max]{};
    alignas(16) unsigned char file[save_file_clone_max]{};
    alignas(16) unsigned char blob[save_blob_clone_max]{};
    std::size_t at = 0;                 // split: the real blob's size at the site
    std::size_t begin = 0, end = 0;     // verify: what the site wrote into the real blob
};

// One save at a time, on the thread that runs the gamestate writer. Only that thread touches the session.
struct Session {
    bool active = false;
    bool verifying = false;
    bool broken = false;   // something seen mid-save that the session cannot account for
    const char* broken_section = nullptr;  // the section where it was seen
    DWORD thread = 0;
    void* writer = nullptr;
    void* file = nullptr;
    void* blob = nullptr;
    Job jobs[save_section_capacity];
    std::size_t job_count = 0;
};
Session session;
SRWLOCK totals_lock = SRWLOCK_INIT;
SaveSplitTotals totals{};
void count(std::uint64_t SaveSplitTotals::*field, std::uint64_t by = 1) noexcept {
    AcquireSRWLockExclusive(&totals_lock);
    totals.*field += by;
    ReleaseSRWLockExclusive(&totals_lock);
}
SaveSplitState state() noexcept {
    AcquireSRWLockShared(&totals_lock);
    const SaveSplitState now = totals.state;
    ReleaseSRWLockShared(&totals_lock);
    return now;
}
void set_state(SaveSplitState now) noexcept {
    AcquireSRWLockExclusive(&totals_lock);
    totals.state = now;
    ReleaseSRWLockExclusive(&totals_lock);
}

// The 30-day activity summary (feature_activity.hpp) reads the split's own totals.
void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const SaveSplitTotals now = save_split_totals();
    out[0] = now.split_saves;
    out[1] = now.deferred;
    out[2] = now.verified;
    out[3] = now.off_saves;
    out[4] = now.unsplittable;
    out[5] = now.mismatches;
}
ActivityCounter activity{"save_split", Feature2::save_split,
                         {{activity_work, "saves split"}, {activity_work, "sections written on the workers"},
                          {activity_work, "sections verified both ways"},
                          {activity_declined, "saves after the split turned off"},
                          {activity_declined, "saves it cannot take"}, {activity_declined, "sections that differed"}},
                         &read_activity};

// A line in stellaris_mt.log beside this module (the DLL in the game, the test exe in a test), unless a test captures it.
void (*log_sink)(const char* line) noexcept = nullptr;
void append_beside_module(const wchar_t* file_name, std::size_t name_length, const char* text, std::size_t length) noexcept {
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&append_beside_module), &module))
        return;
    const DWORD path_length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!path_length || path_length >= MAX_PATH) return;
    wchar_t* name = path;
    for (DWORD i = 0; i < path_length; ++i)
        if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
    if (static_cast<std::size_t>(name - path) + name_length + 1 > MAX_PATH) return;
    std::memcpy(name, file_name, (name_length + 1) * sizeof(wchar_t));
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
    CloseHandle(file);
}
void log_line(const char* line) noexcept {
    if (log_sink) {
        log_sink(line);
        return;
    }
    char text[600];
    const int n = std::snprintf(text, sizeof text, "%s\r\n", line);
    if (n > 0 && n < static_cast<int>(sizeof text)) {
        static constexpr wchar_t name[] = L"stellaris_mt.log";
        append_beside_module(name, sizeof name / sizeof name[0] - 1, text, static_cast<std::size_t>(n));
    }
}
// Why a save cannot be split (can_split), each logged the first time it turns a save away.
enum class Unsplittable : std::uint8_t { none, no_writer, binary, other_file, not_at_end, storage_inside, self_pointing,
                                        tokens_unbuilt, nested, count };
const char* unsplittable_text(Unsplittable why) noexcept {
    switch (why) {
    case Unsplittable::no_writer: return "no writer";
    case Unsplittable::binary: return "a binary writer";
    case Unsplittable::other_file: return "a file that is not the engine's plain text file";
    case Unsplittable::not_at_end: return "a file position before the end of its buffer";
    case Unsplittable::storage_inside: return "a buffer whose storage lies inside it";
    case Unsplittable::self_pointing: return "a writer that points into itself";
    case Unsplittable::tokens_unbuilt: return "the save token table not yet built";
    case Unsplittable::nested: return "a save started inside another";
    default: return "unknown";
    }
}
bool unsplittable_logged[static_cast<std::size_t>(Unsplittable::count)]{};
void log_unsplittable(Unsplittable why) noexcept {
    bool first = false;
    AcquireSRWLockExclusive(&totals_lock);
    if (!unsplittable_logged[static_cast<std::size_t>(why)]) first = unsplittable_logged[static_cast<std::size_t>(why)] = true;
    ReleaseSRWLockExclusive(&totals_lock);
    if (!first) return;
    char line[256];
    std::snprintf(line, sizeof line,
                  "save_split: a save it cannot take (%s) runs the engine's own writer; logged once, the 30-day activity "
                  "line counts the rest", unsplittable_text(why));
    log_line(line);
}

void* file_of(const void* writer) noexcept { return read<void*>(writer, writer_layout.writer_file); }
void* blob_of(const void* file) noexcept { return read<void*>(file, writer_layout.file_blob); }
std::int32_t size_of(const void* blob) noexcept { return read<std::int32_t>(blob, writer_layout.blob_size); }
std::int32_t position_of(const void* file) noexcept { return read<std::int32_t>(file, writer_layout.file_position); }
char* data_of(const void* blob) noexcept { return read<char*>(blob, writer_layout.blob_data); }
bool at_end(const void* file) noexcept { return position_of(file) == size_of(blob_of(file)); }

// The conditions of save_split.hpp, on the real writer, file and blob: none when the save can be split, else why not.
Unsplittable can_split(const void* writer) noexcept {
    if (!writer) return Unsplittable::no_writer;
    if (read<std::uint8_t>(writer, writer_layout.writer_binary)) return Unsplittable::binary;
    const void* file = file_of(writer);
    if (!file || slot(file, writer_layout.slot_write_text) != plain_write_text || slot(file, writer_layout.slot_write_data) != plain_write_data ||
        slot(file, writer_layout.slot_get_size) != plain_get_size)
        return Unsplittable::other_file;
    const void* blob = blob_of(file);
    if (!blob || !at_end(file) || size_of(blob) < 0) return Unsplittable::not_at_end;
    const auto storage = reinterpret_cast<std::uintptr_t>(data_of(blob)), object = reinterpret_cast<std::uintptr_t>(blob);
    if (storage >= object && storage < object + layout.blob_clone_size) return Unsplittable::storage_inside;
    // A writer copy must not point into the writer itself.
    const auto self = reinterpret_cast<std::uintptr_t>(writer);
    for (std::size_t at = 0; at + 8 <= layout.writer_clone_size; at += 8) {
        const auto value = read<std::uintptr_t>(writer, at);
        if (value >= self && value < self + layout.writer_clone_size) return Unsplittable::self_pointing;
    }
    const unsigned char* table = lexer_table();
    return read<std::int32_t>(table, writer_layout.lexer_built) == read<std::int32_t>(table, writer_layout.lexer_wanted)
               ? Unsplittable::none
               : Unsplittable::tokens_unbuilt;
}

// The job's private writer, over a private file over an empty private blob of the real blob's class. The engine's
// own grow check allocates its storage on the first write; release_storage frees it through the blob's slot 3.
void prepare_private(Job& job) noexcept {
    std::memcpy(job.file, session.file, layout.file_clone_size);
    std::memcpy(job.blob, session.blob, layout.blob_clone_size);
    write<char*>(job.blob, writer_layout.blob_data, nullptr);
    write<std::int32_t>(job.blob, writer_layout.blob_capacity, 0);
    write<std::int32_t>(job.blob, writer_layout.blob_size, 0);
    write<void*>(job.file, writer_layout.file_blob, job.blob);
    write<std::int32_t>(job.file, writer_layout.file_position, 0);
    write<void*>(job.writer, writer_layout.writer_file, job.file);
}
void release_storage(Job& job) noexcept {
    if (data_of(job.blob)) reinterpret_cast<ReleaseStorage>(const_cast<void*>(slot(job.blob, release_slot)))(job.blob);
    write<char*>(job.blob, writer_layout.blob_data, nullptr);
}
void run_job(void*, std::size_t index) {
    Job& job = session.jobs[index];
    job.write(job.object, job.writer);
}

// The watch's own ranges for a section: what it writes as its output. The rest of the process is stopped for the window
// (world_stop.hpp): with the heap fence, a system call another thread makes into a fenced page fails, which is what
// killed the game in the sitting. A stop that is refused runs the section without a window: it is then never
// listed as watched.
std::uintptr_t watched_call(std::size_t section, void* object, void* writer, SectionWrite write) noexcept {
    const void* file = file_of(writer);
    const void* blob = file ? blob_of(file) : nullptr;
    WatchOwnRange own[4]{{writer, layout.writer_clone_size}};
    std::size_t own_count = 1;
    if (file) own[own_count++] = {file, layout.file_clone_size};
    if (blob) {
        own[own_count++] = {blob, layout.blob_clone_size};
        if (data_of(blob)) own[own_count++] = {data_of(blob), static_cast<std::size_t>(read<std::int32_t>(blob, writer_layout.blob_capacity))};
    }
    if (!stop_world()) {
        count(&SaveSplitTotals::serial);
        return write(object, writer);
    }
    if (!open_section_window(section, own, own_count)) {
        resume_world();
        count(&SaveSplitTotals::serial);
        return write(object, writer);
    }
    const std::uintptr_t result = write(object, writer);
    close_section_window();
    resume_world();
    count(&SaveSplitTotals::watched);
    return result;
}

// After a watched save: one line with the save's and the stop's totals, appended to stellaris_mt_save_watch.jsonl beside
// the module (the DLL in the game, the test in a test), so the sitting's kit can collect it with step C.
void write_watch_line() noexcept {
    static constexpr wchar_t file_name[] = L"stellaris_mt_save_watch.jsonl";
    const SaveSplitTotals save = save_split_totals();
    const WorldStopTotals stop = world_stop_totals();
    char line[512];
    const auto u = [](std::uint64_t value) { return static_cast<unsigned long long>(value); };
    const int n = std::snprintf(line, sizeof line,
        "{\"type\":\"save_watch\",\"saves\":%llu,\"watched\":%llu,\"serial\":%llu,\"stops\":%llu,\"refused\":%llu,"
        "\"settle_retries\":%llu,\"heap_retries\":%llu,\"loader_retries\":%llu,\"resumed_early\":%llu,\"suspended\":%llu,\"most_threads\":%llu}\n",
        u(save.saves), u(save.watched), u(save.serial), u(stop.stops), u(stop.refused), u(stop.settle_retries), u(stop.heap_retries),
        u(stop.loader_retries), u(stop.resumed_early), u(stop.suspended), u(stop.most_threads));
    if (n <= 0 || n >= static_cast<int>(sizeof line)) return;
    append_beside_module(file_name, sizeof file_name / sizeof file_name[0] - 1, line, static_cast<std::size_t>(n));
}

void finish_session() noexcept {
    if (!session.job_count) return;
    for (std::size_t i = 0; i < session.job_count; ++i) prepare_private(session.jobs[i]);
    parallel_for(session.job_count, &run_job, nullptr, 1, 2);
    if (session.verifying) {
        std::uint64_t differ = 0;
        const char* first_differ = nullptr;
        const char* real = data_of(session.blob);
        for (std::size_t i = 0; i < session.job_count; ++i) {
            Job& job = session.jobs[i];
            const std::size_t length = static_cast<std::size_t>(size_of(job.blob));
            if (length != job.end - job.begin || position_of(job.file) != size_of(job.blob) ||
                (length && std::memcmp(data_of(job.blob), real + job.begin, length) != 0)) {
                ++differ;
                if (!first_differ) first_differ = layout.sections[job.section].key;
            }
            release_storage(job);
        }
        count(&SaveSplitTotals::verified, session.job_count);
        count(&SaveSplitTotals::mismatches, differ);
        set_state(differ || session.broken ? SaveSplitState::refused : SaveSplitState::verified);
        // Every outcome of the verifying save is logged: the split turning itself off is never silent.
        char line[400];
        if (differ)
            std::snprintf(line, sizeof line,
                          "save_split: OFF until the game restarts: the first save wrote %zu section(s) both ways and %llu "
                          "differed (first: %s); every save runs the engine's own writer",
                          session.job_count, static_cast<unsigned long long>(differ), first_differ ? first_differ : "?");
        else if (session.broken)
            std::snprintf(line, sizeof line,
                          "save_split: OFF until the game restarts: in the first save a section was written away from the "
                          "end of the file (%s); every save runs the engine's own writer",
                          session.broken_section ? session.broken_section : "?");
        else
            std::snprintf(line, sizeof line,
                          "save_split: verified: the first save wrote %zu section(s) both ways and all matched; later saves "
                          "write them on the workers", session.job_count);
        log_line(line);
        return;
    }
    // Split: grow the real blob once, then splice. The engine's grow check keeps the bytes and the size.
    std::size_t total = 0;
    SpliceInsert inserts[save_section_capacity];
    for (std::size_t i = 0; i < session.job_count; ++i) {
        Job& job = session.jobs[i];
        inserts[i] = {job.at, data_of(job.blob), static_cast<std::size_t>(size_of(job.blob))};
        total += inserts[i].length;
    }
    const std::int32_t size = size_of(session.blob), position = position_of(session.file);
    blob_grow(session.blob, size + static_cast<std::int32_t>(total));
    splice_sections(data_of(session.blob), static_cast<std::size_t>(size), inserts, session.job_count);
    std::size_t before_position = 0;
    for (std::size_t i = 0; i < session.job_count; ++i)
        if (inserts[i].at <= static_cast<std::size_t>(position)) before_position += inserts[i].length;
    write<std::int32_t>(session.blob, writer_layout.blob_size, size + static_cast<std::int32_t>(total));
    write<std::int32_t>(session.file, writer_layout.file_position, position + static_cast<std::int32_t>(before_position));
    for (std::size_t i = 0; i < session.job_count; ++i) release_storage(session.jobs[i]);
    count(&SaveSplitTotals::deferred, session.job_count);
    count(&SaveSplitTotals::split_saves);
    // A site that was not at the end of the file: the verifying save refuses that, so it is not expected here; the
    // split stops for the process all the same.
    if (session.broken) {
        set_state(SaveSplitState::refused);
        char line[300];
        std::snprintf(line, sizeof line,
                      "save_split: OFF until the game restarts: a section was written away from the end of the file (%s); "
                      "every later save runs the engine's own writer",
                      session.broken_section ? session.broken_section : "?");
        log_line(line);
    }
}

// The prepared hooks, in page-sized groups (one stub page each).
MidHook hooks[save_section_capacity];
struct Group { std::size_t first = 0, count = 0; };
Group groups[save_section_capacity];
std::size_t group_count = 0;

template <std::size_t Index> void section_handler(MidContext& context) noexcept {
    const SaveSection& section = layout.sections[Index];
    if (!replay_section_ops(section.ops, save_section_ops, context)) return;  // the configure check makes this unreachable
    auto* vtable = reinterpret_cast<const SectionWrite*>(context.gpr[MidContext::rax]);
    context.gpr[MidContext::rax] = save_section_call(Index, reinterpret_cast<void*>(context.gpr[MidContext::rcx]),
                                                     reinterpret_cast<void*>(context.gpr[MidContext::rdx]), vtable[1]);
}
template <std::size_t... I> constexpr auto handler_table(std::index_sequence<I...>) {
    return std::array<MidHandler, sizeof...(I)>{&section_handler<I>...};
}
constexpr auto handlers = handler_table(std::make_index_sequence<save_section_capacity>{});
}  // namespace

bool replay_section_ops(const SaveSectionOp* ops, std::size_t count, MidContext& context) noexcept {
    for (std::size_t i = 0; i < count && ops[i].kind; ++i) {
        const SaveSectionOp& op = ops[i];
        if (op.target >= 16 || op.source >= 16 || op.target == MidContext::rsp) return false;
        const std::uint64_t source = context.gpr[op.source];
        switch (op.kind) {
        case 1: context.gpr[op.target] = source; break;
        case 2: context.gpr[op.target] = source + static_cast<std::int64_t>(op.displacement); break;
        case 3: context.gpr[op.target] = read<std::uint64_t>(reinterpret_cast<const void*>(source + static_cast<std::int64_t>(op.displacement)), 0); break;
        default: return false;
        }
    }
    return true;
}

void splice_sections(char* data, std::size_t size, const SpliceInsert* inserts, std::size_t count) noexcept {
    std::size_t total = 0;
    for (std::size_t i = 0; i < count; ++i) total += inserts[i].length;
    // From the back: each stretch of the original moves up by the texts before it, then its text goes below it.
    std::size_t source_end = size, target_end = size + total;
    for (std::size_t i = count; i-- > 0;) {
        const std::size_t stretch = source_end - inserts[i].at;
        std::memmove(data + target_end - stretch, data + inserts[i].at, stretch);
        target_end -= stretch;
        source_end = inserts[i].at;
        target_end -= inserts[i].length;
        if (inserts[i].length) std::memcpy(data + target_end, inserts[i].text, inserts[i].length);
    }
}

std::uintptr_t save_section_call(std::size_t section, void* object, void* writer, SectionWrite write) noexcept {
    const bool ours = session.active && session.thread == GetCurrentThreadId() && writer == session.writer && section < layout.section_count;
    if (!ours) {
        count(&SaveSplitTotals::serial);
        return write(object, writer);
    }
    if (mode == SaveSectionsMode::watch) return watched_call(section, object, writer, write);
    if (!parallel(section) || session.broken || session.job_count == save_section_capacity) {
        count(&SaveSplitTotals::serial);
        return write(object, writer);
    }
    // The fast writer appends only at the end; a site anywhere else is a save this session cannot account for.
    if (!at_end(session.file)) {
        session.broken = true;
        session.broken_section = layout.sections[section].key;
        count(&SaveSplitTotals::serial);
        return write(object, writer);
    }
    Job& job = session.jobs[session.job_count++];
    job.section = section;
    job.object = object;
    job.write = write;
    std::memcpy(job.writer, writer, layout.writer_clone_size);
    if (!session.verifying) {
        job.at = static_cast<std::size_t>(size_of(session.blob));
        return 0;
    }
    job.begin = static_cast<std::size_t>(size_of(session.blob));
    const std::uintptr_t result = write(object, writer);
    job.end = static_cast<std::size_t>(size_of(session.blob));
    count(&SaveSplitTotals::serial);
    if (!at_end(session.file) && !session.broken) {
        session.broken = true;
        session.broken_section = layout.sections[section].key;
    }
    return result;
}

std::uintptr_t gamestate_writer_entry(void* state, void* writer) {
    count(&SaveSplitTotals::saves);
    const SaveSplitState now = smt::state();
    const bool splitting = mode == SaveSectionsMode::split && now != SaveSplitState::refused;
    const bool watching = mode == SaveSectionsMode::watch && writer;
    const Unsplittable why = session.active ? Unsplittable::nested
                             : splitting    ? can_split(writer)
                                            : Unsplittable::none;
    if (session.active || !(watching || (splitting && why == Unsplittable::none))) {
        if (mode == SaveSectionsMode::split) {
            count(&SaveSplitTotals::refused_sessions);
            if (!splitting) count(&SaveSplitTotals::off_saves);
            else {
                count(&SaveSplitTotals::unsplittable);
                log_unsplittable(why);
            }
        }
        return original_gamestate_writer(state, writer);
    }
    session.active = true;
    session.verifying = now == SaveSplitState::unverified;
    session.broken = false;
    session.broken_section = nullptr;
    session.thread = GetCurrentThreadId();
    session.writer = writer;
    session.file = watching ? nullptr : file_of(writer);
    session.blob = watching ? nullptr : blob_of(session.file);
    session.job_count = 0;
    count(&SaveSplitTotals::sessions);
    struct Close { ~Close() { session.active = false; session.job_count = 0; } } close;
    const std::uintptr_t result = original_gamestate_writer(state, writer);
    if (!watching) finish_session();
    else write_watch_line();
    return result;
}

bool save_sections_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const SaveSectionsLayout& s = build.save_sections;
    if (!s.writer.size || !s.section_count || !expected_code(base + s.writer.rva, s.writer.size, s.writer.sha256)) return false;
    for (std::size_t i = 0; i < s.section_count; ++i)
        if (std::memcmp(base + s.sections[i].site, s.sections[i].original, s.sections[i].length) != 0) return false;
    return true;
}

namespace {
// Reads the parallel list: every non-empty line, without a `#` comment and surrounding blanks, must be a section key.
bool read_parallel_list(const wchar_t* path, const SaveSectionsLayout& s) noexcept {
    listed = false;
    for (auto& flag : listed_parallel) flag = false;
    if (!path) return true;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    char text[8192];
    DWORD got = 0;
    const bool read_whole = ReadFile(file, text, sizeof text - 1, &got, nullptr) && got < sizeof text - 1;
    CloseHandle(file);
    if (!read_whole) return false;
    text[got] = 0;
    for (char* line = text; *line;) {
        char* end = line;
        while (*end && *end != '\n') ++end;
        const bool last = !*end;
        *end = 0;
        if (char* comment = std::strchr(line, '#')) *comment = 0;
        while (*line == ' ' || *line == '\t' || *line == '\r') ++line;
        char* tail = line + std::strlen(line);
        while (tail > line && (tail[-1] == ' ' || tail[-1] == '\t' || tail[-1] == '\r')) *--tail = 0;
        if (*line) {
            std::size_t i = 0;
            while (i < s.section_count && std::strcmp(s.sections[i].key, line) != 0) ++i;
            if (i == s.section_count) return false;
            listed_parallel[i] = true;
        }
        if (last) break;
        line = end + 1;
    }
    listed = true;
    return true;
}
}  // namespace

bool configure_save_sections(unsigned char* base, const BuildAdapter& build, SaveSectionsMode chosen, const wchar_t* parallel_list) noexcept {
    const SaveSectionsLayout& s = build.save_sections;
    const SaveWriterLayout& w = build.save_writer;
    if (chosen == SaveSectionsMode::off || !s.section_count || s.section_count > save_section_capacity ||
        !s.writer_clone_size || s.writer_clone_size > save_writer_clone_max || s.writer_clone_size % 8 ||
        !s.file_clone_size || s.file_clone_size > save_file_clone_max || !s.blob_clone_size || s.blob_clone_size > save_blob_clone_max ||
        !w.blob_grow.size || w.writer_file + 8 > s.writer_clone_size || w.file_blob + 8 > s.file_clone_size ||
        w.blob_size + 4 > s.blob_clone_size)
        return false;
    for (std::size_t i = 0; i < s.section_count; ++i) {
        for (const SaveSectionOp& op : s.sections[i].ops)
            if (op.kind > 3 || (op.kind && (op.target == MidContext::rsp || op.target >= 16 || op.source >= 16))) return false;
    }
    if (!read_parallel_list(chosen == SaveSectionsMode::split ? parallel_list : nullptr, s)) return false;
    mode = chosen;
    layout = s;
    writer_layout = w;
    plain_write_data = base + w.write_data.rva;
    plain_write_text = base + w.write_text.rva;
    plain_get_size = base + w.get_size.rva;
    lexer_table = reinterpret_cast<LexerTable>(base + w.lexer_table.rva);
    blob_grow = reinterpret_cast<BlobGrow>(base + w.blob_grow.rva);
    // One stub page per group of hooks.
    const std::size_t stub = (mid_hook_stub_size(1) + 15) & ~std::size_t{15};
    const std::size_t per_page = 0x1000 / (stub + sizeof(RUNTIME_FUNCTION) + 12);
    group_count = 0;
    MidHookSpec specs[save_section_capacity];
    for (std::size_t i = 0; i < s.section_count; ++i) {
        specs[i].site = base + s.sections[i].site;
        specs[i].length = s.sections[i].length;
        specs[i].original = s.sections[i].original;
        specs[i].handler = handlers[i];
    }
    for (std::size_t first = 0; first < s.section_count; first += per_page) {
        const std::size_t n = first + per_page < s.section_count ? per_page : s.section_count - first;
        if (!prepare_mid_hooks(specs + first, n, hooks + first)) return false;
        groups[group_count++] = {first, n};
    }
    return true;
}

bool apply_save_sections(bool restore) noexcept {
    for (std::size_t g = 0; g < group_count; ++g)
        if (!apply_mid_hooks(hooks + groups[g].first, groups[g].count, restore)) return false;
    return group_count != 0;
}

SaveSplitTotals save_split_totals() noexcept {
    AcquireSRWLockShared(&totals_lock);
    const SaveSplitTotals now = totals;
    ReleaseSRWLockShared(&totals_lock);
    return now;
}
void reset_save_split_for_tests() noexcept {
    AcquireSRWLockExclusive(&totals_lock);
    totals = SaveSplitTotals{};
    for (bool& logged : unsplittable_logged) logged = false;
    ReleaseSRWLockExclusive(&totals_lock);
}
void capture_save_split_log_for_tests(void (*sink)(const char* line) noexcept) noexcept { log_sink = sink; }
}  // namespace smt
