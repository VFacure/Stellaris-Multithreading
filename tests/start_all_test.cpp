// The whole start at once: SMT_Initialize with every feature of a bench settings file, on a build's real executable
// mapped into this process, so a clash between features (one feature's check failing on another's write, two writes
// in one place, a hook MinHook refuses) fails the suite instead of the game. A development bench (run N) found one in the game
// that every standalone test had passed: strike_angle_wrap hashed the strike craft body after isqrt_exact had patched
// its square root inside it.
//
// The image: each section of the build's stellaris.exe copied to its offset in one allocation, relocated, code sections
// executable. The start only checks and writes code, so nothing of the game runs: every import slot points at a trap
// that names its caller, and a fault anywhere is reported with its offset in the image and the features whose reviewed
// code holds it (start_report.hpp). The game's C runtime has not started in such an image, so its heap handle is set to
// this process's heap, as the game's runtime would have set it. One requested feature runs the game's own code while it
// starts: save_fast_format compares its formats with the game's runtime, which an image whose runtime never started
// cannot run. It is left out here, and the line says so.
//
// The DLL is copied into a folder of its own with the settings file beside it as stellaris_mt.ini, exactly as the game
// folder holds them; its log is read back from there and printed. The start goes through SMT_StartImageForTests, which
// refuses inside a supported game.
//
// Modes:
//   (default)     every feature of the settings file the build offers starts at once: the start must return ok and its
//                 log must hold no "start-up failed" line;
//   --clash       the same, after one byte of combat_skip_empty's reviewed insert routine is changed in the image
//                 (standing for a feature that wrote there first): the start must fail with "game code differs" and its
//                 log line must name combat_skip_empty and the routine's address. That proves the stage fails, and
//                 names, a clash;
//   --stable-set  the build's stable set instead of the settings' features (save_fast_format aside, as always);
//   --self-locate the stable set on the build self-location finds in the image, as on an executable no release knows
//                 (self_locate.hpp): the log must say every row was found.
//   --dump <file> after a start that returned ok, every run of bytes it changed in the image ("run <rva> <hex>" lines
//                 after an "image <base> <size>" line), for tests/test_self_locate_start.py.
// Usage: start_all_test.exe <build-id> <stellaris.exe of the build> <stellaris_mt.dll> <settings .ini> <work folder>
//        [--clash | --stable-set | --self-locate] [--dump <file>]
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "feature_names.hpp"
#include "settings_file.hpp"
#include "smt_api.hpp"
#include "start_report.hpp"
#include "loader/start_text.hpp"
#include <algorithm>
#include <memory>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace {
void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::fflush(stdout); ExitProcess(1); }
}
std::string narrow(const wchar_t* text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    if (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}
bool read_file(const std::wstring& path, std::vector<unsigned char>& out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < (1ll << 30);
    if (ok) {
        out.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
    }
    CloseHandle(file);
    return ok;
}

unsigned char* image = nullptr;
std::size_t image_size = 0;
const char* build_id = nullptr;
smt::FeatureSet requested{};

// The image offset of `address` with the requested features whose reviewed code holds it, or the bare address.
void describe(const void* address, char* out, std::size_t size) {
    const auto at = reinterpret_cast<std::uintptr_t>(address), base = reinterpret_cast<std::uintptr_t>(image);
    if (!image || at < base || at - base >= image_size) {
        std::snprintf(out, size, "%#llx (outside the image)", static_cast<unsigned long long>(at));
        return;
    }
    char names[400];
    const std::size_t n = smt::features_at(build_id, static_cast<std::uint32_t>(at - base), requested, names, sizeof names);
    std::snprintf(out, size, "stellaris.exe+%#llx%s%s%s", static_cast<unsigned long long>(at - base), n ? " (" : "",
                  n ? names : "", n ? ")" : "");
}

// Every import slot of the image points here: the start must never call the game.
[[noreturn]] void import_trap() {
    char where[600];
    describe(__builtin_return_address(0), where, sizeof where);
    std::fprintf(stderr, "FAIL: the start called one of the game's imports, from %s\n", where);
    std::fflush(stderr);
    ExitProcess(70);
}

// A fault while the start runs: its code, where, and the image offsets on the stack above it.
LONG CALLBACK fault(EXCEPTION_POINTERS* info) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_PRIV_INSTRUCTION &&
        code != EXCEPTION_BREAKPOINT && code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_STACK_OVERFLOW)
        return EXCEPTION_CONTINUE_SEARCH;
    char where[600];
    describe(info->ExceptionRecord->ExceptionAddress, where, sizeof where);
    std::fprintf(stderr, "FAIL: exception %#lx at %s\n", code, where);
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const auto* slot = reinterpret_cast<const std::uintptr_t*>(info->ContextRecord->Rsp);
    const auto* top = static_cast<const std::uintptr_t*>(tib->StackBase);
    int shown = 0;
    for (int i = 0; i < 2048 && slot + i < top && shown < 8; ++i) {
        const auto v = slot[i], base = reinterpret_cast<std::uintptr_t>(image);
        if (v > base && v - base < image_size) {
            describe(reinterpret_cast<const void*>(v), where, sizeof where);
            std::fprintf(stderr, "  on the stack: %s\n", where);
            ++shown;
        }
    }
    std::fflush(stderr);
    ExitProcess(71);
}

DWORD WINAPI watchdog(void*) {
    Sleep(180000);
    std::fprintf(stderr, "FAIL: the start did not return within 180 s\n");
    std::fflush(stderr);
    ExitProcess(72);
}

// The build's executable mapped as the loader would: sections at their offsets, relocated, imports to the trap.
void map_image(const std::vector<unsigned char>& file, const smt::BuildAdapter& build) {
    check(file.size() > 0x1000, "the executable is not empty");
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(file.data());
    check(dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 4096, "a PE file");
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file.data() + dos->e_lfanew);
    check(nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
              nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC, "a 64-bit PE file");
    check(nt->OptionalHeader.SizeOfImage == build.image_size && nt->FileHeader.TimeDateStamp == build.image_timestamp,
          "the executable's size and stamp are the build's");
    image_size = nt->OptionalHeader.SizeOfImage;
    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr, "memory for the image");
    std::memcpy(image, file.data(), nt->OptionalHeader.SizeOfHeaders);
    const auto* sections = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& s = sections[i];
        std::size_t bytes = s.SizeOfRawData;
        if (s.Misc.VirtualSize && s.Misc.VirtualSize < bytes) bytes = s.Misc.VirtualSize;
        check(s.VirtualAddress + bytes <= image_size && s.PointerToRawData + bytes <= file.size(), "a section inside the file");
        std::memcpy(image + s.VirtualAddress, file.data() + s.PointerToRawData, bytes);
    }
    // Relocations, so the image's own pointers name this copy.
    const auto& relocations = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    const std::int64_t delta = reinterpret_cast<std::int64_t>(image) - static_cast<std::int64_t>(nt->OptionalHeader.ImageBase);
    std::size_t relocated = 0;
    for (std::uint32_t at = 0; at + sizeof(IMAGE_BASE_RELOCATION) <= relocations.Size;) {
        const auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(image + relocations.VirtualAddress + at);
        if (block->SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION)) break;
        const auto* entries = reinterpret_cast<const std::uint16_t*>(block + 1);
        const std::size_t count = (block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / 2;
        for (std::size_t k = 0; k < count; ++k) {
            const unsigned type = entries[k] >> 12, offset = entries[k] & 0xfff;
            if (type == IMAGE_REL_BASED_DIR64) {
                std::int64_t value;
                std::memcpy(&value, image + block->VirtualAddress + offset, 8);
                value += delta;
                std::memcpy(image + block->VirtualAddress + offset, &value, 8);
                ++relocated;
            }
        }
        at += block->SizeOfBlock;
    }
    // Imports: every slot to the trap.
    const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    std::size_t slots = 0;
    for (const auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(image + imports.VirtualAddress);
         imports.Size && d->Name; ++d) {
        auto* slot = reinterpret_cast<std::uint64_t*>(image + d->FirstThunk);
        for (; *slot; ++slot, ++slots) *slot = reinterpret_cast<std::uint64_t>(&import_trap);
    }
    // Protections: code executable and read-only (the start's writers make it writable while they write), data writable.
    DWORD old;
    check(VirtualProtect(image, nt->OptionalHeader.SizeOfHeaders, PAGE_READONLY, &old) != 0, "the headers read-only");
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& s = sections[i];
        const std::size_t span = (std::max<std::size_t>(s.Misc.VirtualSize, s.SizeOfRawData) + 0xfff) & ~std::size_t{0xfff};
        if (!span) continue;
        const DWORD protect = (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) ? PAGE_EXECUTE_READ : PAGE_READWRITE;
        check(VirtualProtect(image + s.VirtualAddress, span, protect, &old) != 0, "a section's protection");
    }
    check(FlushInstructionCache(GetCurrentProcess(), image, image_size) != 0, "the instruction cache flushed");
    std::printf("mapped %s's executable at %p: %zu bytes, %zu relocations, %zu import slots to the trap\n", build.id,
                static_cast<void*>(image), image_size, relocated, slots);
}

// The files of a game folder the DLL reads or writes, cleared before each run.
const wchar_t* const folder_files[] = {L"stellaris_mt.dll", L"stellaris_mt.ini", L"stellaris_mt.log", L"stellaris_mt_clock.csv",
                                       L"stellaris_mt_script.log", L"stellaris_mt_assets.txt", L"stellaris_mt_start.txt"};
}

int wmain(int argc, wchar_t** argv) {
    check(argc >= 6, "usage: start_all_test <build-id> <stellaris.exe> <stellaris_mt.dll> <settings .ini> <work folder> "
                     "[--clash | --stable-set | --self-locate] [--dump <file>]");
    bool clash = false, stable_set = false, self_locate = false;
    std::wstring dump;
    for (int a = 6; a < argc; ++a) {
        if (std::wcscmp(argv[a], L"--clash") == 0) clash = true;
        else if (std::wcscmp(argv[a], L"--stable-set") == 0) stable_set = true;
        else if (std::wcscmp(argv[a], L"--self-locate") == 0) self_locate = stable_set = true;
        else if (std::wcscmp(argv[a], L"--dump") == 0 && a + 1 < argc) dump = argv[++a];
        else check(false, "an unknown option");
    }
    check(!(clash && stable_set), "--clash runs the settings' features");
    const std::string id = narrow(argv[1]);
    const smt::BuildAdapter* build = smt::find_build_id(id.c_str());
    check(build != nullptr, "a known build id");
    build_id = build->id;

    std::vector<unsigned char> file;
    check(read_file(argv[2], file), "read the build's stellaris.exe");
    char hex[65];
    check(smt::sha256_memory(file.data(), file.size(), hex), "hash the executable");
    if (self_locate && std::strcmp(hex, build->executable_sha256) != 0)
        std::printf("the executable is not %s's own (SHA-256 %s): self-location decides what starts\n", build->id, hex);
    else
        check(std::strcmp(hex, build->executable_sha256) == 0, "the executable is the build's (its SHA-256)");

    // The settings, as the loader reads them, less what the build does not offer and the one feature that runs the
    // game's code at start.
    std::vector<unsigned char> text;
    check(read_file(argv[4], text), "read the settings file");
    smt::Settings settings = smt::parse_settings(std::string_view(reinterpret_cast<const char*>(text.data()), text.size()));
    if (!settings.valid) {
        // The newest bench settings may name a feature that is not in this build yet (written on another branch): its
        // line under [features] is left out, and the rest must then read as a valid file.
        std::string kept, unknown;
        bool in_features = false;
        std::size_t at = 0;
        const std::string all(reinterpret_cast<const char*>(text.data()), text.size());
        while (at < all.size()) {
            std::size_t end = all.find('\n', at);
            end = end == std::string::npos ? all.size() : end + 1;
            const std::string line = all.substr(at, end - at);
            at = end;
            const std::size_t first = line.find_first_not_of(" \t");
            if (first != std::string::npos && line[first] == '[') in_features = line.compare(first, 10, "[features]") == 0;
            const std::size_t equals = line.find('=');
            if (in_features && first != std::string::npos && line[first] != ';' && line[first] != '#' && equals != std::string::npos) {
                std::string name = line.substr(first, equals - first);
                name.erase(name.find_last_not_of(" \t") + 1);
                const bool known = std::any_of(std::begin(smt::feature_names), std::end(smt::feature_names),
                                               [&](const smt::FeatureName& f) { return f.name == name; });
                if (!known) {
                    // In the suite's report, so a misspelt name in a bench file cannot pass unseen.
                    std::printf("SKIPPED unknown feature %s\n", name.c_str());
                    unknown += name;
                    continue;
                }
            }
            kept += line;
        }
        if (!unknown.empty()) settings = smt::parse_settings(kept);
    }
    check(settings.valid, "a valid settings file");
    const smt::FeatureSet started = stable_set ? smt::FeatureSet{build->stable_features, build->stable_features2}
                                               : smt::started_features(settings);
    requested = started & smt::FeatureSet{build->features, build->features2};
    const smt::FeatureSet not_offered = started & ~smt::FeatureSet{build->features, build->features2};
    const bool format_asked = (requested.first & smt::save_fast_format) != 0;
    requested.first &= ~static_cast<std::uint64_t>(smt::save_fast_format);
    std::printf("settings %s: features %#llx, second word %#llx asked; started here %#llx, %#llx\n", narrow(argv[4]).c_str(),
                static_cast<unsigned long long>(started.first), static_cast<unsigned long long>(started.second),
                static_cast<unsigned long long>(requested.first), static_cast<unsigned long long>(requested.second));
    if (not_offered) std::printf("left out, not offered on %s: %#llx, %#llx\n", build->id,
                                 static_cast<unsigned long long>(not_offered.first), static_cast<unsigned long long>(not_offered.second));
    if (format_asked) std::printf("left out: save_fast_format (it runs the game's own format routine as it starts, which an image whose C runtime never started cannot run)\n");
    check(static_cast<bool>(requested), "something to start");

    map_image(file, *build);
    file.clear();
    file.shrink_to_fit();
    if (build->mimalloc_heap.crt_heap_rva) {
        // The game's runtime sets its heap handle before WinMain, where the loader starts the DLL.
        HANDLE heap = GetProcessHeap();
        std::memcpy(image + build->mimalloc_heap.crt_heap_rva, &heap, sizeof heap);
    }
    std::uint32_t clash_rva = 0;
    if (clash) {
        check((requested.first & smt::combat_skip_empty) != 0, "--clash needs combat_skip_empty in the settings");
        const smt::Routine& insert = build->combat_skip_empty.insert;
        check(insert.size > 16, "combat_skip_empty's insert routine on this build");
        clash_rva = static_cast<std::uint32_t>(insert.rva);
        unsigned char* at = image + insert.rva + insert.size / 2;
        DWORD old;
        check(VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old) != 0, "make the byte writable");
        *at ^= 0x5a;
        VirtualProtect(at, 1, old, &old);
        std::printf("changed one byte of combat_skip_empty's insert routine (stellaris.exe+%#x), standing for a feature "
                    "that wrote there first\n", static_cast<unsigned>(insert.rva + insert.size / 2));
    }

    // A game folder of its own: the DLL and the settings beside it.
    std::wstring folder = argv[5];
    if (!folder.empty() && folder.back() != L'\\') folder += L'\\';
    folder += L"start_all_" + std::wstring(argv[1]) + (clash ? L"_clash\\" : self_locate ? L"_located\\" : stable_set ? L"_stable\\" : L"\\");
    CreateDirectoryW(argv[5], nullptr);
    CreateDirectoryW(folder.c_str(), nullptr);
    for (const wchar_t* name : folder_files) DeleteFileW((folder + name).c_str());
    check(CopyFileW(argv[3], (folder + L"stellaris_mt.dll").c_str(), FALSE) != 0, "copy the DLL into the folder");
    check(CopyFileW(argv[4], (folder + L"stellaris_mt.ini").c_str(), FALSE) != 0, "copy the settings beside it");
    HMODULE dll = LoadLibraryExW((folder + L"stellaris_mt.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    check(dll != nullptr, "load the DLL");
    using Start = DWORD(WINAPI*)(void*);
    const auto start = reinterpret_cast<Start>(reinterpret_cast<void*>(GetProcAddress(dll, "SMT_StartImageForTests")));
    check(start != nullptr, "the DLL exports SMT_StartImageForTests");

    smt::StartConfig config;
    config.features = requested.first;
    config.features2 = requested.second;
    smt::TestStart request;
    request.image = image;
    request.build_id = self_locate ? "self-locate" : build->id;
    // The image as mapped, to name what the start changed (--dump).
    std::vector<unsigned char> before;
    if (!dump.empty()) before.assign(image, image + image_size);
    request.config = &config;
    AddVectoredExceptionHandler(1, &fault);
    CreateThread(nullptr, 0, &watchdog, nullptr, 0, nullptr);
    const DWORD status = start(&request);

    std::vector<unsigned char> log;
    read_file(folder + L"stellaris_mt.log", log);
    const std::string lines(log.begin(), log.end());
    std::printf("--- stellaris_mt.log\n%s--- end of the log\n", lines.c_str());
    std::printf("status %lu (%s)\n", status, smt::start_status_name(status));
    const bool failed_line = lines.find("start-up failed") != std::string::npos;

    // The start report (SMT_LocateReport) and its text, written as the loader writes stellaris_mt_start.txt for a
    // player: every requested feature located by the manifest and injected, ON; with --clash, combat_skip_empty not
    // located at its changed routine (bytes differ), every other feature not checked, OFF.
    using Locate = DWORD(WINAPI*)(void*);
    const auto locate = reinterpret_cast<Locate>(reinterpret_cast<void*>(GetProcAddress(dll, "SMT_LocateReport")));
    check(locate != nullptr, "the DLL exports SMT_LocateReport");
    auto report = std::make_unique<smt::StartReport>();
    report->status = status;
    check(locate(report.get()) == smt::ok, "the DLL fills the start report");
    std::size_t listed = 0;
    for (const auto& feature : smt::feature_names) listed += (feature.bit & requested) ? 1u : 0u;
    if (self_locate) {
        // A self-located start: an executable no release knows (the report names no build; the host is this test),
        // one row per stable feature and the build guard, each found by self-location, and every row this test
        // started injected (save_fast_format is left out of a test image: its row is found, not injected).
        check(report->known_build == 0 && std::strcmp(report->build, "unknown") == 0 && std::strlen(report->dll_sha256) == 64,
              "the report names no known build, and the DLL's hash");
        std::size_t found = 0, injected = 0, expected = 0;
        for (std::uint32_t i = 0; i < report->rows; ++i) {
            const smt::FeatureLocation& row = report->row[i];
            found += (row.how == smt::LocateHow::self_located || row.how == smt::LocateHow::self_located_normalised) ? 1u : 0u;
            const bool started = (row.first & requested.first) || (row.second & requested.second) || (!row.first && !row.second);
            expected += started ? 1u : 0u;
            injected += (started && row.injected) ? 1u : 0u;
        }
        check(report->rows > listed && found == report->rows, "every stable feature and the guard found by self-location");
        check(injected == expected, "every row this test started is injected");
    } else {
        check(report->known_build == 1 && std::strcmp(report->build, build->id) == 0 &&
                  std::strcmp(report->exe_sha256, build->executable_sha256) == 0 && std::strlen(report->dll_sha256) == 64,
              "the report names the build, its executable's hash and the DLL's hash");
        check(report->rows == listed, "the report lists every requested feature");
    }
    smt::StartFacts facts;
    facts.mod_version = "(start_all_test)";
    facts.game_version = build->game_label;
    facts.when = "(start_all_test)";
    facts.status = status;
    facts.status_name = smt::start_status_name(status);
    facts.report = report.get();
    const std::string report_text = smt::start_text(facts);
    {
        FILE* out = _wfopen((folder + L"stellaris_mt_start.txt").c_str(), L"wb");
        check(out != nullptr && std::fwrite(report_text.data(), 1, report_text.size(), out) == report_text.size() && std::fclose(out) == 0,
              "write stellaris_mt_start.txt");
    }
    std::printf("--- stellaris_mt_start.txt\n%s--- end of the report\n", report_text.c_str());
    if (!clash && !self_locate) {
        bool all = true;
        for (std::uint32_t i = 0; i < report->rows; ++i)
            all = all && report->row[i].how == smt::LocateHow::manifest && report->row[i].injected == 1;
        check(all && report->on == 1, "every feature located by its manifest and injected, and the report says ON");
        check(report_text.find("Verdict:  ON. All ") != std::string::npos && report_text.find("issues/new") == std::string::npos,
              "the text says ON and asks nothing");
    } else if (clash) {
        std::size_t not_located = 0, not_checked = 0;
        const smt::FeatureLocation* failed = nullptr;
        for (std::uint32_t i = 0; i < report->rows; ++i) {
            const smt::FeatureLocation& row = report->row[i];
            if (row.how == smt::LocateHow::not_located) { ++not_located; failed = &row; }
            not_checked += row.how == smt::LocateHow::not_checked ? 1u : 0u;
        }
        check(not_located == 1 && failed && std::strcmp(failed->name, "combat_skip_empty") == 0 &&
                  failed->kind == smt::LocateKind::bytes_differ && failed->routine_rva == clash_rva,
              "exactly combat_skip_empty is not located, at its changed routine, its bytes differing");
        check(not_checked + 1 == report->rows && report->on == 0, "every other feature is not checked, and the report says OFF");
        check(report_text.find("  OFF  combat_skip_empty") != std::string::npos &&
                  report_text.find("issues/new?template=bug_report.yml") != std::string::npos,
              "the text names the feature and asks for a bug report");
    }
    if (!clash) {
        check(status == smt::ok, "every feature of the settings starts at once");
        check(!failed_line, "the log holds no start-up failure");
        if (self_locate) {
            check(lines.find("self-location: the stable set of") != std::string::npos, "the log says self-location ran");
            check(lines.find(" not found: ") == std::string::npos, "the log names no row not found");
        }
        if (!dump.empty()) {
            FILE* out = _wfopen(dump.c_str(), L"w");
            check(out != nullptr, "open the dump file");
            std::fprintf(out, "image %p %zu\n", static_cast<void*>(image), image_size);
            std::size_t runs = 0;
            for (std::size_t at = 0; at < image_size;) {
                if (image[at] == before[at]) { ++at; continue; }
                std::size_t end = at + 1, quiet = 0;
                for (std::size_t k = at + 1; k < image_size && quiet < 16; ++k) {
                    if (image[k] != before[k]) { end = k + 1; quiet = 0; } else ++quiet;
                }
                std::fprintf(out, "run %zx ", at);
                for (std::size_t k = at; k < end; ++k) std::fprintf(out, "%02x", image[k]);
                std::fprintf(out, "\n");
                ++runs;
                at = end;
            }
            std::fclose(out);
            std::printf("dumped %zu changed runs to %s\n", runs, narrow(dump.c_str()).c_str());
        }
        std::printf("start_all_test on %s: every feature of the %s the build offers started at once on %s "
                    "(save_fast_format aside), status ok\n", build->id, stable_set ? "stable set" : "settings",
                    self_locate ? "the build self-location found in its real executable" : "its real executable");
    } else {
        char address[40];
        std::snprintf(address, sizeof address, "stellaris.exe+%#x", static_cast<unsigned>(clash_rva));
        check(status == smt::modified_code, "the changed byte fails the start as code that differs");
        const std::size_t at = lines.find("start-up failed (game code differs from the reviewed build)");
        check(at != std::string::npos, "the log names the failure before the loader's status line");
        const std::string line = lines.substr(at, lines.find('\n', at) - at);
        check(line.find(address) != std::string::npos, "the line gives the routine's address in the image");
        check(line.find("combat_skip_empty") != std::string::npos, "the line names the feature whose code it is");
        check(line.find("its bytes differ from the reviewed ones") != std::string::npos, "the line says why");
        std::printf("start_all_test --clash on %s: a changed byte in combat_skip_empty's routine failed the start, and "
                    "the log named the feature, the address and the reason\n", build->id);
    }
    std::fflush(stdout);
    ExitProcess(0);
}
