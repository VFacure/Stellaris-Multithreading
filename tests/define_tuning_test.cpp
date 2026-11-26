// Feature define_tuning: the vanilla-only write rule, the thunk decoder, the image check on the reviewed reader and
// thunk bytes of the named build, and the reader hooks over a mapped copy of those bytes.
// Usage: define_tuning_test <build-id> <define_tuning.bin from tools/verify_define_tuning.py>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "define_tuning.hpp"
#include "build_adapter.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static void check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}

namespace {
struct Blob { std::uint32_t rva; std::vector<unsigned char> bytes; };

std::vector<Blob> read_fixture(const char* path, const char* build_id) {
    std::ifstream file(path, std::ios::binary);
    check(file.good(), "fixture opens");
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), {});
    check(data.size() >= 44 && !std::memcmp(data.data(), "SMTDEF1", 8), "fixture has the define-tuning header");
    check(std::string(reinterpret_cast<const char*>(data.data() + 8)) == build_id, "fixture belongs to the named build");
    std::uint32_t count;
    std::memcpy(&count, data.data() + 40, 4);
    std::vector<Blob> blobs;
    std::size_t at = 44;
    for (std::uint32_t i = 0; i < count; ++i) {
        check(at + 8 <= data.size(), "fixture record header in range");
        Blob blob{};
        std::uint32_t size;
        std::memcpy(&blob.rva, data.data() + at, 4);
        std::memcpy(&size, data.data() + at + 4, 4);
        at += 8;
        check(at + size <= data.size(), "fixture record in range");
        blob.bytes.assign(data.begin() + at, data.begin() + at + size);
        at += size;
        blobs.push_back(std::move(blob));
    }
    check(at == data.size(), "fixture has no trailing bytes");
    return blobs;
}

// The fake engine reader: stores the value "the defines file" holds, as the real reader would.
std::int64_t file_value = 0;
std::uintptr_t fake_int32_reader(void*, const char*, const char*, void* destination) {
    *static_cast<std::int32_t*>(destination) = static_cast<std::int32_t>(file_value);
    return 1;
}
std::uintptr_t fake_fixed64_reader(void*, const char*, const char*, void* destination) {
    *static_cast<std::int64_t*>(destination) = file_value;
    return 1;
}

void write_rule() {
    const smt::DefineTuning int_define{"I", {}, 0, smt::DefineKind::int32, 5, 10};
    const smt::DefineTuning fixed_define{"F", {}, 0, smt::DefineKind::fixed64, 105000, 110000};
    // Guard words on both sides catch a write of the wrong width.
    struct { std::int32_t before, value, after; } ints{-1, 5, -1};
    check(smt::tune_define(int_define, &ints.value) && ints.value == 10, "int32 vanilla value is tuned");
    check(ints.before == -1 && ints.after == -1, "int32 write stays inside the global");
    check(!smt::tune_define(int_define, &ints.value) && ints.value == 10, "tuning twice changes nothing");
    ints.value = 3;
    check(!smt::tune_define(int_define, &ints.value) && ints.value == 3, "a mod's int32 value is kept");
    struct { std::int64_t before, value, after; } fixed{-1, 105000, -1};
    check(smt::tune_define(fixed_define, &fixed.value) && fixed.value == 110000, "fixed64 vanilla value is tuned");
    check(fixed.before == -1 && fixed.after == -1, "fixed64 write stays inside the global");
    fixed.value = 120000;
    check(!smt::tune_define(fixed_define, &fixed.value) && fixed.value == 120000, "a mod's fixed64 value is kept");
    fixed.value = 0;
    check(!smt::tune_define(fixed_define, &fixed.value) && fixed.value == 0, "an unloaded define is left for the reader");
}

void thunk_decoder() {
    // mov rcx,rdx / lea r9,[rip+0x100] / lea rdx,[rip+0x200] / lea r8,[rip+0x300] / jmp rip+0x400
    unsigned char thunk[29] = {0x48, 0x8b, 0xca, 0x4c, 0x8d, 0x0d, 0, 1, 0, 0, 0x48, 0x8d, 0x15, 0, 2, 0, 0,
                               0x4c, 0x8d, 0x05, 0, 3, 0, 0, 0xe9, 0, 4, 0, 0};
    const std::uintptr_t at = 0x1000;
    const smt::DefineReaders readers{{at + 29 + 0x400, 1, "x"}, {0x9999, 1, "y"}};
    const smt::DefineTuning define{"D", {at, 29, "z"}, at + 10 + 0x100, smt::DefineKind::int32, 1, 2};
    check(smt::thunk_names_define(thunk, at, define, readers), "decoder reads the global and reader of a thunk");
    auto other = define;
    other.global_rva += 4;
    check(!smt::thunk_names_define(thunk, at, other, readers), "decoder refuses another global");
    other = define;
    other.kind = smt::DefineKind::fixed64;
    check(!smt::thunk_names_define(thunk, at, other, readers), "decoder refuses a thunk of the other reader");
    thunk[24] = 0xe8;
    check(!smt::thunk_names_define(thunk, at, define, readers), "decoder refuses a call where the jump belongs");
}

void reviewed_build(const smt::BuildAdapter& build, const char* fixture) {
    check(build.features & smt::define_tuning, "the build offers define tuning");
    check(build.define_count > 0 && build.defines, "the build lists tuned defines");
    // A sparse copy of the image: the reviewed bytes at their RVAs, every global zero (defines not loaded yet). The
    // image check accepts only executable memory, as the game's code section is.
    struct Image {
        unsigned char* bytes;
        std::size_t length;
        unsigned char* data() { return bytes; }
        std::size_t size() const { return length; }
        unsigned char& operator[](std::size_t i) { return bytes[i]; }
    } image{static_cast<unsigned char*>(VirtualAlloc(nullptr, build.image_size, MEM_RESERVE | MEM_COMMIT,
                                                     PAGE_EXECUTE_READWRITE)), build.image_size};
    check(image.bytes != nullptr, "image copy allocated");
    for (const auto& blob : read_fixture(fixture, build.id)) {
        check(blob.rva + blob.bytes.size() <= image.size(), "fixture bytes lie inside the image");
        std::memcpy(image.data() + blob.rva, blob.bytes.data(), blob.bytes.size());
    }
    check(smt::defines_match(image.data(), build), "reviewed readers and thunks match");
    for (std::size_t i = 0; i < build.define_count; ++i) {
        const auto& define = build.defines[i];
        check(define.global_rva + 8 <= image.size(), "global lies inside the image");
        // Offset 8 is in the global's displacement (decoder and hash), 14 in the section string's (hash only).
        for (std::size_t offset : {8u, 14u}) {
            auto& byte = image[define.thunk.rva + offset];
            byte ^= 1;
            check(!smt::defines_match(image.data(), build), "a changed thunk byte is refused");
            byte ^= 1;
        }
    }
    image[build.define_readers.fixed64.rva + 40] ^= 1;
    check(!smt::defines_match(image.data(), build), "a changed reader byte is refused");
    image[build.define_readers.fixed64.rva + 40] ^= 1;

    smt::configure_define_tuning(image.data(), build.defines, build.define_count);
    smt::original_int32_reader = &fake_int32_reader;
    smt::original_fixed64_reader = &fake_fixed64_reader;
    const auto writes_before = smt::tuned_define_writes();
    check(smt::tune_loaded_defines() == 0, "nothing is written before the game read its defines");
    auto read = [&](const smt::DefineTuning& define, std::int64_t value) {
        file_value = value;
        void* global = image.data() + define.global_rva;
        if (define.kind == smt::DefineKind::int32) smt::int32_reader_entry(nullptr, "N", define.name, global);
        else smt::fixed64_reader_entry(nullptr, "N", define.name, global);
        return define.kind == smt::DefineKind::int32 ? *static_cast<std::int32_t*>(global)
                                                      : *static_cast<std::int64_t*>(global);
    };
    for (std::size_t i = 0; i < build.define_count; ++i) {
        const auto& define = build.defines[i];
        check(read(define, define.vanilla) == define.tuned, "a vanilla define read at start-up is tuned");
        check(read(define, define.vanilla + 1) == define.vanilla + 1, "a define a mod changed is kept");
        check(read(define, define.vanilla) == define.tuned, "a later read is tuned again");
    }
    check(smt::tuned_define_writes() - writes_before == 2 * build.define_count, "each vanilla read wrote once");
    // A reader writing some other global of the same kind is passed through untouched.
    std::int32_t stranger = static_cast<std::int32_t>(build.defines[0].vanilla);
    file_value = stranger;
    smt::int32_reader_entry(nullptr, "N", "OTHER", &stranger);
    check(stranger == build.defines[0].vanilla, "an untuned global is not written");
    // Injected after the game loaded its defines: every vanilla global is tuned at once.
    for (std::size_t i = 0; i < build.define_count; ++i) read(build.defines[i], build.defines[i].vanilla + 1);
    for (std::size_t i = 0; i < build.define_count; ++i) {
        const auto& define = build.defines[i];
        void* global = image.data() + define.global_rva;
        if (define.kind == smt::DefineKind::int32) *static_cast<std::int32_t*>(global) = static_cast<std::int32_t>(define.vanilla);
        else *static_cast<std::int64_t*>(global) = define.vanilla;
    }
    check(smt::tune_loaded_defines() == build.define_count, "loaded vanilla defines are tuned at initialization");
    // Multiplayer latch: every tuned define goes back to vanilla; one a mod set since is left as the mod set it.
    auto value = [&](const smt::DefineTuning& define) {
        void* global = image.data() + define.global_rva;
        return define.kind == smt::DefineKind::int32 ? std::int64_t{*static_cast<std::int32_t*>(global)}
                                                      : *static_cast<std::int64_t*>(global);
    };
    read(build.defines[0], build.defines[0].vanilla + 1);
    const auto writes_restoring = smt::tuned_define_writes();
    check(smt::restore_tuned_defines() == build.define_count - 1, "every tuned define is restored, a mod's value is not");
    check(value(build.defines[0]) == build.defines[0].vanilla + 1, "a mod's value survives the restore");
    for (std::size_t i = 1; i < build.define_count; ++i)
        check(value(build.defines[i]) == build.defines[i].vanilla, "a restored define holds its vanilla value");
    check(smt::restore_tuned_defines() == 0, "restoring twice changes nothing");
    check(smt::tuned_define_writes() == writes_restoring, "a restore is not counted as a tuning write");
    smt::configure_define_tuning(nullptr, nullptr, 0);
    VirtualFree(image.bytes, 0, MEM_RELEASE);
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: define_tuning_test <build-id> <define_tuning.bin>");
    const auto* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    write_rule();
    thunk_decoder();
    reviewed_build(*build, argv[2]);
    for (const auto* other = smt::find_build_id("4_4_6_bc451c72"); other;) {
        check(!(other->features & smt::define_tuning) && !other->define_count, "4.4.6 offers no define tuning");
        check(!smt::defines_match(nullptr, *other), "a build without defines never matches");
        break;
    }
    std::printf("define tuning: %zu defines, vanilla-only writes, thunk decoder, image check and reader hooks passed\n",
                build->define_count);
    return 0;
}
