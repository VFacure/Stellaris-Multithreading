// Feature asset_read_ahead (second mask word, bit 34): the build's texture load and file calls hold their reviewed bytes;
// the list is parsed, deduplicated and capped; each listed file is opened, measured through the PhysFS io the engine's
// own load uses, read whole into a discarded buffer and closed with the holder the engine's close takes.
// Usage: asset_read_ahead_test.exe <build-id> <asset_read_ahead.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "asset_read_ahead.hpp"
#include "build_adapter.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// A fake file system with the engine's shapes: open returns a 16-byte handle whose first field is the PhysFS file,
// whose first field is the io; io + 0x30 is length(io). read(file, buffer, size). close(&holder).
struct Io { void* version; void* opaque; void* read; void* write; void* seek; void* tell; std::int64_t (*length)(void*); std::int64_t size; };
struct File { Io* io; };
struct Handle { File* file; void* other; };
static std::map<std::string, std::int64_t> files;
static std::vector<std::string> opened, read_paths;
static std::map<void*, std::string> names;
static int closes = 0, bad_holders = 0, open_handles = 0;
static std::int64_t read_total = 0;

static std::int64_t fake_length(void* io) { return static_cast<Io*>(io)->size; }
static void* fake_open(const char* path, int mode) {
    if (mode != 0) return nullptr;
    opened.push_back(path);
    auto it = files.find(path);
    if (it == files.end()) return nullptr;
    auto* io = new Io{};
    io->length = &fake_length;
    io->size = it->second;
    auto* file = new File{io};
    auto* handle = new Handle{file, nullptr};
    names[file] = path;
    ++open_handles;
    return handle;
}
static std::int64_t fake_read(void* file, void* buffer, std::uint64_t size) {
    auto* f = static_cast<File*>(file);
    if (!buffer || size != static_cast<std::uint64_t>(f->io->size)) return -1;
    std::memset(buffer, 0x5a, static_cast<std::size_t>(size));  // the whole buffer is writable
    read_paths.push_back(names[file]);
    read_total += static_cast<std::int64_t>(size);
    return static_cast<std::int64_t>(size);
}
static void fake_close(void* holder) {
    auto* h = static_cast<smt::AssetFileHolder*>(holder);
    // The engine's close frees the string only when its capacity is 16 or more and its kind is not 1.
    if (h->kind != 0 || h->size != 0 || h->capacity != 15 || h->buffer[0] != 0 || h->reserved != 0) ++bad_holders;
    auto* handle = static_cast<Handle*>(h->file);
    delete handle->file->io;
    delete handle->file;
    delete handle;
    --open_handles;
    ++closes;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features2 & smt::bit(smt::Feature2::asset_read_ahead)), "named build offers the texture read-ahead");

    // The routines, from the private fixture, at their own addresses.
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private fixture");
    char magic[8];
    std::uint32_t count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTARA01", 8) && std::fread(&count, 4, 1, input) == 1 && count == 4,
          "fixture header");
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, build->image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image, "image");
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint64_t rva = 0; std::uint32_t size = 0;
        check(std::fread(&rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 && rva + size <= build->image_size, "routine header");
        check(std::fread(image + rva, 1, size, input) == size, "routine bytes");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::AssetReadAheadLayout& L = build->asset_read_ahead;
    check(smt::asset_read_ahead_match(image, L), "the texture load and the file calls hold their reviewed bytes");
    for (const smt::Routine* r : {&L.texture_load, &L.file_open, &L.file_read, &L.file_close}) {
        image[r->rva + r->size / 2] ^= 0x40;
        check(!smt::asset_read_ahead_match(image, L), "a changed routine is refused");
        image[r->rva + r->size / 2] ^= 0x40;
    }
    // The texture load takes five arguments: its fifth is read from the caller's stack ([rbp + x] after the prologue).
    check(image[L.texture_load.rva] == 0x48 && L.texture_load.size > 0x200, "the texture load's routine");

    // The engine string the load's entry holds its path in: the buffer below capacity 16, the pointer from 16.
    {
        unsigned char s[32]{};
        std::memcpy(s, "gfx/a.dds", 9);
        std::uint64_t size = 9, cap = 15;
        std::memcpy(s + 0x10, &size, 8); std::memcpy(s + 0x18, &cap, 8);
        std::size_t n = 0;
        const char* c = smt::engine_string_chars(s, &n);
        check(c == reinterpret_cast<char*>(s) && n == 9 && !std::memcmp(c, "gfx/a.dds", 9), "a short path in the string's buffer");
        const char* longer = "gfx/models/ships/a_very_long_folder/texture_diffuse.dds";
        const char* p = longer;
        size = std::strlen(longer); cap = 63;
        std::memcpy(s, &p, 8); std::memcpy(s + 0x10, &size, 8); std::memcpy(s + 0x18, &cap, 8);
        c = smt::engine_string_chars(s, &n);
        check(c == longer && n == size, "a long path through the string's pointer");
    }

    // The list: CRLF or LF, distinct, only relative texture paths, capped.
    {
        const std::string text = "gfx/a.dds\r\ngfx/b.tga\ngfx/a.dds\r\n\r\nC:/abs.dds\n/root.dds\ngfx/c.txt\ngfx/bad\x01.dds\n"
                                 "gfx/q?.dds\ngfx/d.PNG\ngfx/e.dds";
        const auto paths = smt::parse_asset_list(text);
        check(paths == std::vector<std::string>({"gfx/a.dds", "gfx/b.tga", "gfx/d.PNG", "gfx/e.dds"}), "the list parsed");
        std::string many;
        for (std::size_t i = 0; i < smt::asset_list_limit + 50; ++i) many += "gfx/t" + std::to_string(i) + ".dds\n";
        check(smt::parse_asset_list(many).size() == smt::asset_list_limit, "the list capped");
        check(!smt::asset_path_acceptable("gfx/x.dds", 3) && !smt::asset_path_acceptable(nullptr, 9), "short or null paths refused");
    }

    // The read-ahead through the fake file system.
    files = {{"gfx/a.dds", 1000}, {"gfx/b.tga", 70000}, {"gfx/empty.dds", 0},
             {"gfx/huge.dds", static_cast<std::int64_t>(smt::asset_file_limit) + 1}, {"gfx/c.dds", 4096}};
    const smt::AssetFileCalls calls{&fake_open, &fake_read, &fake_close};
    const std::vector<std::string> list = {"gfx/a.dds", "gfx/gone.dds", "gfx/b.tga", "gfx/empty.dds", "gfx/huge.dds", "gfx/c.dds"};
    std::vector<std::string> missing;
    const auto r = smt::read_ahead_paths(list, calls, nullptr, &missing);
    check(opened == list, "every listed path opened once, in order");
    check(r.files == 3 && r.bytes == 1000 + 70000 + 4096 && read_total == 75096, "the three readable files read whole");
    check(read_paths == std::vector<std::string>({"gfx/a.dds", "gfx/b.tga", "gfx/c.dds"}), "read in order");
    check(r.missing == 1 && missing == std::vector<std::string>({"gfx/gone.dds"}), "a path that no longer opens is reported");
    check(r.skipped == 2, "an empty and a too-large file are not read");
    check(closes == 5 && open_handles == 0 && bad_holders == 0, "every opened file closed with the engine's holder");

    // A stop between files.
    opened.clear(); read_paths.clear(); closes = 0;
    volatile long stop = 1;
    const auto s = smt::read_ahead_paths(list, calls, &stop, nullptr);
    check(s.files == 0 && opened.empty() && closes == 0, "a stop reads nothing more");
    // No file calls bound: nothing happens.
    check(smt::read_ahead_paths(list, smt::AssetFileCalls{}, nullptr, nullptr).files == 0, "unbound calls read nothing");
    // The byte limit: reading stops before the next file once the limit is reached.
    opened.clear(); read_paths.clear(); closes = 0;
    const auto c = smt::read_ahead_paths(list, calls, nullptr, nullptr, 1000);
    check(c.files == 1 && c.limited && read_paths == std::vector<std::string>({"gfx/a.dds"}) && closes == 1, "the byte limit honoured");

    std::printf("texture read-ahead on %s: the texture load %#llx and the file calls hold their bytes, a changed byte refused; "
                "the list parsed and capped; 3 of 6 listed files read whole through the engine's file shapes, 1 missing reported, "
                "2 not read, every file closed with the engine's holder; a stop and the byte limit honoured\n",
                argv[1], static_cast<unsigned long long>(L.texture_load.rva));
    return 0;
}
