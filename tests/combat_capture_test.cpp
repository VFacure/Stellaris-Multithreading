// The combat capture (combat_capture.hpp) on generated machine code: one function per site form the tool emits
// (tools/combat_capture.py): a virtual call `call [rax+0x10]`, a register call `call rax`, a call through a pointer
// `call [rip+d]`, an indexed call `call [rcx+rdx*8+8]` and a virtual tail jump `jmp [rax+0x18]`.
// - Armed inside a fake combat step: every call reaches its target with the right result, and each (site, target)
//   pair is recorded; writes to a watched data page land with their values and are recorded with their instruction.
// - Disarmed: nothing traps, the sites hold their original bytes, writes to the page are not watched.
// - A site whose first byte is not the reviewed one is refused.
//
//   combat_capture_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "combat_capture.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
std::string stage = "start";
void check(bool ok, const std::string& message) {
    if (ok) return;
    std::printf("FAIL (%s): %s\n", stage.c_str(), message.c_str());
    std::exit(1);
}

extern "C" std::int64_t target_a(std::int64_t x) { return x * 2 + 1; }
extern "C" std::int64_t target_b(std::int64_t x) { return x * 5 - 3; }
extern "C" std::int64_t target_c(void*, std::int64_t, std::int64_t x) { return x * 3 + 7; }

std::vector<std::string> lines;
void capture(const char* line) { lines.emplace_back(line); }
bool logged(const std::string& needle) {
    for (const auto& l : lines) if (l.find(needle) != std::string::npos) return true;
    return false;
}

// The fake image: page 0 code, page 1 a watched data page, page 2 pointers the code reads.
constexpr std::size_t image_size = 0x3000, data_page = 0x1000, pointer_page = 0x2000;
unsigned char* image = nullptr;
std::vector<smt::CombatSiteSpec> sites;

struct Emitter {
    std::size_t at;
    void bytes(std::initializer_list<int> b) { for (int x : b) image[at++] = static_cast<unsigned char>(x); }
    std::size_t here() const { return at; }
};

using Fn2 = std::int64_t (*)(void*, std::int64_t);
using Fn3 = std::int64_t (*)(void*, std::int64_t, std::int64_t);
Fn2 virtual_call, register_call, pointer_call, tail_jump;
Fn3 indexed_call;

void build_code() {
    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "allocate the fake image");
    std::memset(image, 0xcc, data_page);
    Emitter e{0x100};
    const auto site = [&](std::uint8_t length, std::uint8_t call, std::uint8_t kind, std::uint8_t base, std::int8_t index,
                          std::uint8_t scale, std::int64_t disp) {
        sites.push_back({e.here(), length, 0xff, call, kind, base, index, scale, disp});
    };
    // virtual_call(object, x): sub rsp,0x28 ; mov rax,[rcx] ; mov rcx,rdx ; call [rax+0x10] ; add rsp,0x28 ; ret
    virtual_call = reinterpret_cast<Fn2>(image + e.here());
    e.bytes({0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0x01, 0x48, 0x89, 0xd1});
    site(3, 1, 0, 0, -1, 1, 0x10);
    e.bytes({0xff, 0x50, 0x10, 0x48, 0x83, 0xc4, 0x28, 0xc3});
    // register_call(function, x): sub rsp,0x28 ; mov rax,rcx ; mov rcx,rdx ; call rax ; add rsp,0x28 ; ret
    e.at = 0x180;
    register_call = reinterpret_cast<Fn2>(image + e.here());
    e.bytes({0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xc8, 0x48, 0x89, 0xd1});
    site(2, 1, 1, 0, -1, 1, 0);
    e.bytes({0xff, 0xd0, 0x48, 0x83, 0xc4, 0x28, 0xc3});
    // pointer_call(_, x): sub rsp,0x28 ; mov rcx,rdx ; call [rip+d] (the pointer at pointer_page) ; add rsp,0x28 ; ret
    e.at = 0x200;
    pointer_call = reinterpret_cast<Fn2>(image + e.here());
    e.bytes({0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xd1});
    site(6, 1, 2, 0, -1, 1, static_cast<std::int64_t>(pointer_page));
    const auto disp = static_cast<std::int32_t>(pointer_page - (e.here() + 6));
    e.bytes({0xff, 0x15});
    std::memcpy(image + e.at, &disp, 4);
    e.at += 4;
    e.bytes({0x48, 0x83, 0xc4, 0x28, 0xc3});
    // indexed_call(table, index, x): sub rsp,0x28 ; call [rcx+rdx*8+8] ; add rsp,0x28 ; ret
    e.at = 0x280;
    indexed_call = reinterpret_cast<Fn3>(image + e.here());
    e.bytes({0x48, 0x83, 0xec, 0x28});
    site(4, 1, 0, 1, 2, 8, 8);
    e.bytes({0xff, 0x54, 0xd1, 0x08, 0x48, 0x83, 0xc4, 0x28, 0xc3});
    // tail_jump(object, x): mov rax,[rcx] ; mov rcx,rdx ; jmp [rax+0x18]
    e.at = 0x300;
    tail_jump = reinterpret_cast<Fn2>(image + e.here());
    e.bytes({0x48, 0x8b, 0x01, 0x48, 0x89, 0xd1});
    site(3, 0, 0, 0, -1, 1, 0x18);
    e.bytes({0xff, 0x60, 0x18});
    void* b = reinterpret_cast<void*>(&target_b);
    std::memcpy(image + pointer_page, &b, 8);
    DWORD old;
    VirtualProtect(image + data_page, 0x1000, PAGE_READWRITE, &old);
    FlushInstructionCache(GetCurrentProcess(), image, data_page);
}

void* vtable[4] = {nullptr, nullptr, reinterpret_cast<void*>(&target_a), reinterpret_cast<void*>(&target_b)};
struct Object { void** table; } object{vtable};
void* table[3] = {nullptr, nullptr, reinterpret_cast<void*>(&target_c)};   // [rcx + 1*8 + 8] = table[2]

std::int64_t results[8];
volatile std::uint64_t* watched() { return reinterpret_cast<volatile std::uint64_t*>(image + data_page + 0x40); }

// The fake combat step: every site form, and two writes to the watched page.
std::uintptr_t fake_step(void*, void*, void*, void*) {
    results[0] = virtual_call(&object, 5);
    results[1] = register_call(reinterpret_cast<void*>(&target_a), 6);
    results[2] = pointer_call(nullptr, 7);
    results[3] = indexed_call(table, 1, 8);
    results[4] = tail_jump(&object, 9);
    *watched() = 0x1234;
    watched()[1] = 0x5678;
    return 0x77;
}
}

int main() {
    build_code();
    stage = "configure";
    const smt::CaptureWritable data{image + data_page, 0x1000};
    std::vector<smt::CombatSiteSpec> wrong = sites;
    wrong[1].first = 0x90;
    check(!smt::configure_combat_capture(image, image_size, wrong.data(), wrong.size(), &data, 1, &capture),
          "a site whose first byte is not the reviewed one is refused");
    check(smt::configure_combat_capture(image, image_size, sites.data(), sites.size(), &data, 1, &capture), "configure");
    check(smt::start_combat_capture(), "start (no shadow stacks in the test process)");
    check(logged("\"kind\":\"start\",\"sites\":5"), "the start line");

    stage = "disarmed";
    std::int64_t plain = virtual_call(&object, 5);
    check(plain == 11 && smt::combat_capture_totals().call_traps == 0, "outside the step nothing traps");
    for (const auto& s : sites) check(image[s.rva] == 0xff, "the sites hold their original bytes");

    stage = "armed, inside the step";
    smt::original_combat_step = &fake_step;
    check(smt::combat_step_entry(nullptr, nullptr, nullptr, nullptr) == 0x77, "the step's result passes through");
    check(results[0] == 11 && results[1] == 13 && results[2] == 32 && results[3] == 31 && results[4] == 42,
          "every call form reaches its target with its arguments and returns its result");
    const auto t = smt::combat_capture_totals();
    check(t.steps == 1 && t.call_traps == 5 && t.call_pairs == 5, "five traps, five (site, target) pairs");
    check(t.write_traps == 2 && t.write_pairs == 2, "two writes to the watched page recorded");
    check(*watched() == 0x1234 && watched()[1] == 0x5678, "the writes landed");
    for (const auto& s : sites) check(image[s.rva] == 0xff, "disarmed after the step: original bytes back");

    stage = "the log";
    smt::flush_combat_capture(true);
    char want[96];
    std::snprintf(want, sizeof want, "\"site\":\"0x%zx\"", static_cast<std::size_t>(sites[0].rva));
    check(logged(want) && logged("\"kind\":\"call\""), "a call line per pair, the site as an RVA");
    std::snprintf(want, sizeof want, "\"address\":\"0x%zx\"", static_cast<std::size_t>(data_page + 0x40));
    check(logged(want) && logged("\"step_thread\":true"), "a write line with the address as an RVA, on the step's thread");
    check(logged("\"kind\":\"totals\",\"steps\":1"), "the totals line");

    stage = "after the step";
    const auto before = smt::combat_capture_totals();
    *watched() = 0x9999;
    check(virtual_call(&object, 3) == 7 && *watched() == 0x9999, "calls and writes work outside the step");
    const auto after = smt::combat_capture_totals();
    check(after.call_traps == before.call_traps && after.write_traps == before.write_traps, "and are not watched");

    stage = "a second step";
    check(smt::combat_step_entry(nullptr, nullptr, nullptr, nullptr) == 0x77, "a second step");
    const auto second = smt::combat_capture_totals();
    check(second.call_pairs == 5 && second.call_traps == 10, "known pairs only count again");

    std::printf("PASS: combat capture: 5 site forms (virtual, register, pointer, indexed, tail jump) trap only inside the "
                "step, reach their targets with their results and are logged as (site, target); writes to the watched "
                "page land and are logged; a wrong site byte is refused.\n");
    return 0;
}
