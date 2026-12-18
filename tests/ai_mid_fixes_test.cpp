// AI fixes on mid-routine hooks (features ai_colony_ships 2^52, ai_construction_ships 2^53, ai_boss_threat_floor
// 2^54; from stellaris-engine-fixes by Anodarai, MIT, re-implemented). Usage:
//     ai_mid_fixes_test <build-id> <ai_mid_fixes.bin>
//
// The routines holding the runs are laid out at their own RVAs in a reserved fake image, with the globals they read at
// theirs, so the instructions that run are the engine's own. The production code checks the routines, builds the
// stubs near the fake image and writes the runs (src/mid_hook.cpp, src/ai_mid_fixes.cpp).
//
// - ai_colony_ships: BuildColonizer's walk over the empire's colony fleets runs, plain and hooked, once a week for 600
//   days over fleets that are busy, idle, idle with other orders, of another type, stale or recycled, idle again after
//   work. The colony total (r12d) is the engine's both ways; the idle total (r15d) leaves out exactly the fleets the
//   test's own model has seen idle for 180 days with no gap above 45.
// - ai_construction_ships: both 7-byte loads of the distance penalty run plain (the define) and inside the hooked
//   BuildStation, whose stand-in original runs them: the full define, half from 60 idle days, none from 120; work at the
//   full range starts the count again; a thread running a load at the same time always gets the full define.
// - ai_boss_threat_floor: the boss branch runs over many BOSS_MILITARY_POWER values and cached powers: plain it writes
//   the engine's estimate, hooked the larger of that and the cached power.
// - ai_opportunist_wars: IsReadyForWarWith's second pass runs for every pair of 30 countries in 14 wars (stale members
//   and war ids included): plain it adds half the power of one side of each of our wars, the side the target is on;
//   hooked, half the power of the target's enemies in the target's wars, us excepted; rsi and r11 reach the join.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_mid_fixes.hpp"
#include "game_epoch.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "mid_hook.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <thread>
#include <vector>
#include "ported.hpp"
#include "engine_layout.hpp"

static void check(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); } }

extern "C" {
void mf_run_colony(const std::uint32_t* begin, const std::uint32_t* end, std::uint64_t* out, const void* window);
extern unsigned char mf_colony_back[];
std::uint64_t mf_saved_rsp = 0;
std::uint64_t* mf_out = nullptr;
std::uint64_t mf_run_r10(const void* window);
std::uint64_t mf_run_r8(const void* window);
void mf_run_boss(void* fleet, std::int64_t* out, const void* window);
struct PassRegs { std::uint64_t r14, rbp, r9, rbx, r10, rsi, rdi_out, rsi_out, r11_out; };
void mf_run_pass(PassRegs* regs, const void* window);
extern unsigned char mf_pass_back[];
PassRegs* mf_pass_regs = nullptr;
std::uint64_t mf_run_toggle(void* ai, std::uint32_t wanted, const void* window);
}

asm(R"(
.intel_syntax noprefix
.text
.globl mf_run_colony
.globl mf_colony_back
mf_run_colony:
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 0x28
    mov [rip+mf_saved_rsp], rsp
    mov [rip+mf_out], r8
    mov rsi, rcx
    mov r14, rdx
    xor r12d, r12d
    xor r15d, r15d
    xor r13d, r13d
    jmp r9
mf_colony_back:
    mov rsp, [rip+mf_saved_rsp]
    mov rax, [rip+mf_out]
    mov [rax], r12
    mov [rax+8], r15
    add rsp, 0x28
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret

.globl mf_run_r10
mf_run_r10:
    sub rsp, 0x28
    mov r10, 0x1111
    call rcx
    mov rax, r10
    add rsp, 0x28
    ret

.globl mf_run_r8
mf_run_r8:
    sub rsp, 0x28
    mov r8, 0x2222
    call rcx
    mov rax, r8
    add rsp, 0x28
    ret

.globl mf_run_pass
.globl mf_pass_back
mf_run_pass:
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 0x108
    mov [rip+mf_saved_rsp], rsp
    mov [rip+mf_pass_regs], rcx
    mov rax, [rcx+40]
    mov [rsp+0x68], rax
    mov r14, [rcx]
    mov rbp, [rcx+8]
    mov r9, [rcx+16]
    mov rbx, [rcx+24]
    mov r10, [rcx+32]
    mov rsi, [rcx+40]
    mov rdi, [rcx+48]
    mov rax, rdx
    xor edx, edx
    test rax, rax
    jmp rax
mf_pass_back:
    mov rcx, [rip+mf_pass_regs]
    mov [rcx+48], rdi
    mov [rcx+56], rsi
    mov [rcx+64], r11
    mov rsp, [rip+mf_saved_rsp]
    add rsp, 0x108
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret

.globl mf_run_toggle
mf_run_toggle:
    push rdi
    mov rdi, rcx
    mov eax, edx
    call r8
    pop rdi
    ret

.globl mf_run_boss
mf_run_boss:
    push rbx
    push r14
    sub rsp, 0x28
    mov rbx, rcx
    mov r14, rdx
    call r8
    add rsp, 0x28
    pop r14
    pop rbx
    ret
.att_syntax prefix
)");

namespace {
constexpr std::size_t page = 0x1000;
struct Image {
    unsigned char* base = nullptr;
    explicit Image(std::size_t size) {
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "reserve the fake image");
    }
    unsigned char* commit(std::uintptr_t rva, std::size_t bytes, DWORD protect = PAGE_READWRITE) {
        const std::uintptr_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
        check(VirtualAlloc(base + low, high - low, MEM_COMMIT, protect) == base + low, "commit fake image pages");
        return base + rva;
    }
    template <class T> T& at(std::uintptr_t rva) { return *reinterpret_cast<T*>(base + rva); }
};

void write_code(unsigned char* at, const void* bytes, std::size_t n) {
    std::memcpy(at, bytes, n);
    FlushInstructionCache(GetCurrentProcess(), at, n);
}

// ---- colony fleets ------------------------------------------------------------------------------------------------
constexpr std::size_t fleet_size = 0x1400, node_size = 0x40;
const std::uint32_t colonize = type_id(0x2d14);  // the colonize order
constexpr std::uint32_t other_order = 0x1111;
bool node_real(void* node) { return *reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(node) + 0x20) != 0; }
void* node_vtable[16] = {};

struct Fleet {
    std::vector<unsigned char> object = std::vector<unsigned char>(fleet_size);
    std::vector<std::vector<unsigned char>> nodes;  // the order list, then its sentinel
};
// Builds the order list: real nodes of the given types, then a sentinel.
void set_orders(Fleet& f, const std::vector<std::uint32_t>& types, std::size_t orders_offset) {
    f.nodes.assign(types.size() + 1, std::vector<unsigned char>(node_size));
    for (std::size_t i = 0; i < f.nodes.size(); ++i) {
        auto* node = f.nodes[i].data();
        void* vt = node_vtable;
        std::memcpy(node, &vt, 8);
        const std::uint32_t real = i < types.size();
        std::memcpy(node + 0x20, &real, 4);
        if (real) std::memcpy(node + 0x18, &types[i], 4);
        unsigned char* next = i + 1 < f.nodes.size() ? f.nodes[i + 1].data() : node;
        std::memcpy(node + 8, &next, 8);
    }
    auto* head = f.nodes[0].data();
    std::memcpy(f.object.data() + orders_offset, &head, 8);
}

// ---- the war plan check's stand-ins for the engine's declare-war action routines ------------------------------------
namespace war {
struct Action { std::uint32_t type; const unsigned char* attacker = nullptr; const unsigned char* defender = nullptr; };
int created = 0, destroyed = 0;
bool allowed = true, fail_create = false, type_ok = true, last_args_ok = false;
std::uint32_t wanted_type = 0;
std::int64_t next_score = 0;
const unsigned char* last_attacker = nullptr;
const unsigned char* last_defender = nullptr;
void* factory(std::uint32_t type) {
    type_ok &= type == wanted_type;
    if (fail_create) return nullptr;
    ++created;
    return new Action{type};
}
void init(void* action, const unsigned char* attacker, const unsigned char* defender) {
    auto* a = static_cast<Action*>(action);
    a->attacker = last_attacker = attacker;
    a->defender = last_defender = defender;
}
bool possible(void* action, void* context) {
    const auto* a = static_cast<Action*>(action);
    return context == nullptr && a->attacker && a->defender && allowed;
}
void destroy(void* action, unsigned flags) {
    type_ok &= flags == 1;
    ++destroyed;
    delete static_cast<Action*>(action);
}
std::int64_t* score(void* minister, std::int64_t* out, const unsigned char* relation, bool* truce, const unsigned char* attacker,
                    void* war_data) {
    last_args_ok = minister == war_data && relation && truce && attacker;
    *out = next_score;
    return out;
}
}

// ---- the construction searches' stand-in BuildStation ----------------------------------------------------------
const void* outpost_window = nullptr;
const void* station_window = nullptr;
std::uint64_t seen_r10 = 0, seen_r8 = 0, other_thread_r10 = 0;
bool will_find = false;
std::uint64_t stand_in_build_station(void*, void*, void*, std::uint64_t, void*, void*) {
    seen_r10 = mf_run_r10(outpost_window);
    seen_r8 = mf_run_r8(station_window);
    // Another thread's search during this call: its factor is its own.
    std::thread other([] { other_thread_r10 = mf_run_r10(outpost_window); });
    other.join();
    return will_find ? 0x101 : 0x100;
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: ai_mid_fixes_test <build-id> <ai_mid_fixes.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    const auto& l = build->ai_mid_fixes;
    const auto& w = build->weekly_ai;
    constexpr std::uint64_t features = smt::ai_colony_ships | smt::ai_construction_ships | smt::ai_boss_threat_floor | smt::ai_opportunist_wars |
                                     smt::ai_war_plan_check;
    check((build->features & features) == features && l.colony.length == 6 && l.boss.length == 8, "build offers the three fixes");

    std::ifstream file(argv[2], std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTMID01", 8) == 0, "fixture header");
    Image image(0x3400000);
    std::uint32_t routines = 0;
    std::memcpy(&routines, data.data() + 8, 4);
    std::size_t at = 12;
    for (std::uint32_t i = 0; i < routines; ++i) {
        std::uint32_t rva, size;
        std::memcpy(&rva, data.data() + at, 4);
        std::memcpy(&size, data.data() + at + 4, 4);
        at += 8;
        check(at + size <= data.size(), "routine bytes");
        std::memcpy(image.commit(rva, size, PAGE_EXECUTE_READWRITE), data.data() + at, size);
        at += size;
    }
    check(at == data.size() && routines == 13, "thirteen routines, nothing else");
    // The declare-war vtable holds the image's relocated addresses of the reviewed routines.
    {
        auto* vtable = image.commit(l.declare_war_vtable_rva, 0x58);
        const std::uint64_t slots[3][2] = {{0, reinterpret_cast<std::uint64_t>(image.base + l.action_destroy.rva)},
                                           {0x38, reinterpret_cast<std::uint64_t>(image.base + l.action_init.rva)},
                                           {0x50, reinterpret_cast<std::uint64_t>(image.base + l.action_possible.rva)}};
        for (const auto& slot : slots) std::memcpy(vtable + slot[0], &slot[1], 8);
    }
    check(smt::routine_matches(l.colony.routine, image.base + l.colony.routine.rva, l.colony.routine.size) &&
          smt::routine_matches(l.build_station, image.base + l.build_station.rva, l.build_station.size) &&
          smt::routine_matches(l.loads[0].routine, image.base + l.loads[0].routine.rva, l.loads[0].routine.size) &&
          smt::routine_matches(l.loads[1].routine, image.base + l.loads[1].routine.rva, l.loads[1].routine.size) &&
          smt::routine_matches(l.boss.routine, image.base + l.boss.routine.rva, l.boss.routine.size), "the reviewed routines");

    // Globals: the game date, the fleet registry and null fleet, the two defines.
    const std::uintptr_t fleet_registry = P(0x333e920), null_fleet = P(0x333eea0);
    for (std::uintptr_t g : {w.game_state_global_rva, fleet_registry, null_fleet, l.penalty_rva, l.boss_define_rva, build->multiplayer.global_rva})
        image.commit(g, 8);
    std::vector<unsigned char> state(w.date_offset + 8, 0);
    image.at<unsigned char*>(w.game_state_global_rva) = state.data();
    auto set_day = [&](std::int32_t day) { const std::int32_t date = w.date_epoch + day * w.hours_per_day; std::memcpy(state.data() + w.date_offset, &date, 4); };
    smt::configure_ai_mid_fixes(image.base, w, l);

    // Write the runs through the production path.
    check(smt::ai_mid_fixes_match(image.base, l, features), "the routines and runs hold their reviewed bytes");
    check(!smt::ai_mid_fixes_match(image.base + 1, l, smt::ai_colony_ships), "a moved image is refused");
    for (std::size_t slot : {std::size_t{0}, std::size_t{0x38}, std::size_t{0x50}}) {
        auto& entry = image.at<std::uint64_t>(l.declare_war_vtable_rva + slot);
        const std::uint64_t kept = entry;
        entry += 0x10;
        check(!smt::ai_mid_fixes_match(image.base, l, smt::ai_war_plan_check), "a declare-war vtable naming other routines is refused");
        entry = kept;
    }
    smt::MidHookSpec specs[6];
    const std::size_t count = smt::ai_mid_fix_specs(image.base, l, features, specs);
    check(count == 6, "six runs");
    smt::MidHook hooks[6];
    check(smt::prepare_mid_hooks(specs, count, hooks), "prepare the stubs near the image");

    // ---- ai_colony_ships ----------------------------------------------------------------------------------------
    {
        const std::uintptr_t window = l.colony.site - 0x84;   // the walk's loop: the two globals loaded, then the fleets
        const std::uintptr_t end = l.colony.site + 0x24;      // after the loop: write a jump back here
        check(image.base[window] == 0x4c && image.base[end] == 0x44, "the walk's window bounds");
        unsigned char saved[14];
        std::memcpy(saved, image.base + end, sizeof saved);
        unsigned char back[14] = {0xff, 0x25, 0, 0, 0, 0};
        const void* target = mf_colony_back;
        std::memcpy(back + 6, &target, 8);
        write_code(image.base + end, back, sizeof back);
        node_vtable[0x38 / 8] = reinterpret_cast<void*>(&node_real);
        constexpr std::size_t type_at = 0x1280, orders_at = 0x2c8;
        constexpr int fleets = 10;
        std::vector<Fleet> f(fleets);
        std::vector<unsigned char> null_object(fleet_size, 0);
        std::vector<unsigned char> entries(16 * 16, 0), registry(0x40, 0);
        image.at<unsigned char*>(null_fleet) = null_object.data();
        std::vector<std::uint32_t> ids;
        for (int i = 0; i < fleets; ++i) {
            const std::uint32_t id = static_cast<std::uint32_t>(i) | (0x30u + i) << 24;
            std::memcpy(f[i].object.data() + l.fleet_id_offset, &id, 4);
            f[i].object[type_at] = i == 8 ? 3 : 2;               // fleet 8 is not a colony fleet
            const std::uint32_t ships = 1 + i;
            std::memcpy(f[i].object.data() + l.ships_offset, &ships, 4);
            auto* object = f[i].object.data();
            std::memcpy(entries.data() + i * 16 + 8, &object, 8);
            ids.push_back(id);
            set_orders(f[i], {}, orders_at);
        }
        ids.push_back(9u | 0x77u << 24);                         // a recycled id: slot 9 holds another generation
        ids.push_back(15u);                                      // past the registry: the null fleet
        auto* e = entries.data();
        std::memcpy(registry.data() + 0x18, &e, 8);
        const std::uint32_t registry_count = fleets;
        std::memcpy(registry.data() + 0x20, &registry_count, 4);
        image.at<unsigned char*>(fleet_registry) = registry.data();

        // Each fleet's orders on a day: busy (colonize order), idle with no orders, idle with another order.
        auto orders_on = [&](int i, int day) -> std::vector<std::uint32_t> {
            switch (i) {
            case 0: return {colonize};                                   // always busy
            case 1: return {};                                           // idle for ever
            case 2: return {other_order, other_order};                   // idle, other orders
            case 3: return day < 200 ? std::vector<std::uint32_t>{} : std::vector<std::uint32_t>{other_order, colonize};
            case 4: return (day >= 150 && day < 170) ? std::vector<std::uint32_t>{colonize} : std::vector<std::uint32_t>{};  // short job
            case 5: return (day >= 150 && day < 250) ? std::vector<std::uint32_t>{colonize} : std::vector<std::uint32_t>{};  // long job
            case 6: return day < 100 ? std::vector<std::uint32_t>{colonize} : std::vector<std::uint32_t>{};
            default: return {};
            }
        };
        struct Span { std::int64_t first = -1, last = -1; };
        std::map<std::uint32_t, Span> model;
        auto plain_run = [&](std::uint64_t out[2]) { mf_run_colony(ids.data(), ids.data() + ids.size(), out, image.base + window); };
        std::uint64_t released = 0;
        for (int pass = 0; pass < 2; ++pass) {
            const bool hooked = pass == 1;
            if (hooked) check(smt::apply_mid_hooks(&hooks[0], 1), "write the colony run");
            smt::reset_ai_mid_fixes();
            model.clear();
            for (int day = 0; day < 600; day += 5) {   // every 5 days: a sighting falls on exactly 180 idle days
                // an earlier change: at day 300 another save loads, later in time, whose fleets reuse the old ids. Only the game epoch
                // (the load's key handler) tells the two games apart: every fleet starts again, in the model and the hook.
                if (hooked && day == 300) { smt::note_game_replaced(); model.clear(); }
                set_day(30000 + day);
                for (int i = 0; i < fleets; ++i) set_orders(f[i], orders_on(i, day), orders_at);
                std::uint64_t out[2] = {0, 0};
                plain_run(out);
                std::uint64_t colony = 0, idle = 0, kept = 0;
                for (int i = 0; i < fleets; ++i) {
                    if (f[i].object[type_at] != 2) continue;
                    const std::uint32_t ships = 1 + i;
                    colony += ships;
                    bool has_colonize = false;
                    for (auto t : orders_on(i, day)) has_colonize |= t == colonize;
                    if (has_colonize) continue;
                    idle += ships;
                    Span& s = model[ids[i]];
                    if (s.last < 0 || day - s.last > 45) s.first = day;
                    s.last = day;
                    if (day - s.first < 180) kept += ships;
                }
                check(out[0] == colony, "the colony total is the engine's, plain and hooked");
                check(out[1] == (hooked ? kept : idle), hooked ? "hooked: fleets idle for 180 days leave the idle total"
                                                               : "plain: every idle colony fleet counts");
                if (hooked) released += idle - kept;
            }
        }
        check(released > 0 && smt::colony_ships_released() > 0, "some idle fleets were released");
        check(smt::apply_mid_hooks(&hooks[0], 1, true), "restore the colony run");
        write_code(image.base + end, saved, sizeof saved);
    }

    // ---- ai_construction_ships ----------------------------------------------------------------------------------
    {
        const std::int64_t define = 7 * 100000 + 12345;
        image.at<std::int64_t>(l.penalty_rva) = define;
        unsigned char* outpost_end = image.base + l.loads[0].site + 7;
        unsigned char* station_end = image.base + l.loads[1].site + 7;
        const unsigned char saved_o = *outpost_end, saved_s = *station_end;
        write_code(outpost_end, "\xc3", 1);
        write_code(station_end, "\xc3", 1);
        outpost_window = image.base + l.loads[0].site;
        station_window = image.base + l.loads[1].site;
        check(mf_run_r10(outpost_window) == static_cast<std::uint64_t>(define) && mf_run_r8(station_window) == static_cast<std::uint64_t>(define),
              "plain: both loads read the define");
        check(smt::apply_mid_hooks(&hooks[1], 2), "write the two load runs");
        check(mf_run_r10(outpost_window) == static_cast<std::uint64_t>(define) && mf_run_r8(station_window) == static_cast<std::uint64_t>(define),
              "hooked, outside BuildStation: the define");
        smt::original_build_station = &stand_in_build_station;
        std::vector<unsigned char> fleet(fleet_size, 0);
        const std::uint32_t id = 0x05000042;
        std::memcpy(fleet.data() + l.fleet_id_offset, &id, 4);
        smt::reset_ai_mid_fixes();
        std::atomic<bool> stop{false};
        std::atomic<int> wrong{0};
        std::thread other([&] { while (!stop) if (mf_run_r10(outpost_window) != static_cast<std::uint64_t>(define)) ++wrong; });
        auto day_run = [&](int day, bool find) {
            set_day(40000 + day);
            will_find = find;
            const auto found = smt::build_station_entry(nullptr, fleet.data(), nullptr, 0, nullptr, nullptr);
            check((found & 0xff) == (find ? 1u : 0u), "BuildStation's answer is the engine's");
        };
        auto expect = [&](std::int64_t quarters, const char* why) {
            const auto want = static_cast<std::uint64_t>(quarters >= 4 ? define : define * quarters / 4);
            check(seen_r10 == want && seen_r8 == want, why);
            check(other_thread_r10 == static_cast<std::uint64_t>(define), "a search on another thread during the call: the define");
            check(mf_run_r10(outpost_window) == static_cast<std::uint64_t>(define), "after the call, this thread's search: the define");
        };
        for (int day = 0; day <= 130; day += 5) {
            day_run(day, false);
            expect(day >= 120 ? 0 : day >= 60 ? 2 : 4, "idle 0-59 days: full penalty, 60-119: half, 120 on: none");
        }
        day_run(135, true);
        expect(0, "work found with no penalty: this search was widened");
        day_run(140, false);
        expect(0, "work found while widened does not end the idle span");
        day_run(200, false);
        expect(4, "not seen idle for over 30 days: the span starts again");
        day_run(205, true);
        expect(4, "work at the full range");
        day_run(270, false);
        expect(4, "after work at the full range the count starts again");
        for (int day = 275; day <= 335; day += 5) day_run(day, false);
        expect(2, "60 more idle days: half");
        day_run(334, false);  // a loaded save: one day before the last sighting
        expect(4, "a date earlier than the last sighting starts again");
        stop = true;
        other.join();
        check(wrong == 0, "another thread's load always got the full define");
        check(smt::construction_searches_widened() > 0, "searches were widened");
        check(smt::apply_mid_hooks(&hooks[1], 2, true), "restore the load runs");
        check(mf_run_r10(outpost_window) == static_cast<std::uint64_t>(define), "restored: the define");
        write_code(outpost_end, &saved_o, 1);
        write_code(station_end, &saved_s, 1);
    }

    // ---- ai_boss_threat_floor -----------------------------------------------------------------------------------
    {
        unsigned char* epilogue = image.base + l.boss_resume;
        const unsigned char saved = *epilogue;
        write_code(epilogue, "\xc3", 1);
        const void* branch = image.base + l.boss.site - 0x5d;
        std::vector<unsigned char> fleet(0x2000, 0);
        fleet[0x1278] = 0xc0;
        std::mt19937_64 random(54);
        std::vector<std::pair<std::int64_t, std::int64_t>> cases;
        for (std::int64_t d : {0LL, 100000LL, 2500000LL, 12345678LL, 99999LL, -100000LL, 1LL})
            for (std::int64_t c : {0LL, 1LL << 15, 81920LL, 1LL << 40, -5LL})
                cases.push_back({d, c});
        for (int i = 0; i < 2000; ++i)
            cases.push_back({static_cast<std::int64_t>(random() % 1000000000000ull), static_cast<std::int64_t>(random() % (1ull << 45))});
        std::vector<std::int64_t> plain(cases.size());
        for (std::size_t i = 0; i < cases.size(); ++i) {
            image.at<std::int64_t>(l.boss_define_rva) = cases[i].first;
            std::memcpy(fleet.data() + l.cached_power_offset, &cases[i].second, 8);
            std::int64_t out = 0x5a5a;
            mf_run_boss(fleet.data(), &out, branch);
            plain[i] = out;
            if (cases[i].first >= 0 && cases[i].first % 100000 == 0)
                check(out == (cases[i].first / 100000) << 15, "plain: a whole BOSS_MILITARY_POWER in the engine's 2^15 units");
        }
        check(smt::apply_mid_hooks(&hooks[3], 1), "write the boss run");
        std::size_t raised = 0;
        for (std::size_t i = 0; i < cases.size(); ++i) {
            image.at<std::int64_t>(l.boss_define_rva) = cases[i].first;
            std::memcpy(fleet.data() + l.cached_power_offset, &cases[i].second, 8);
            std::int64_t out = 0x5a5a;
            mf_run_boss(fleet.data(), &out, branch);
            const std::int64_t want = plain[i] < cases[i].second ? cases[i].second : plain[i];
            check(out == want, "hooked: the larger of the engine's estimate and the cached power");
            raised += want != plain[i];
        }
        check(raised > 100, "the floor raised many estimates");
        check(smt::apply_mid_hooks(&hooks[3], 1, true), "restore the boss run");
        write_code(epilogue, &saved, 1);
    }
    // ---- ai_opportunist_wars ------------------------------------------------------------------------------------
    {
        for (std::uintptr_t g : {l.war_db_rva, l.country_db_rva, l.null_country_rva, l.null_war_rva}) image.commit(g, 8);
        unsigned char* join = image.base + l.opportunist_join;
        unsigned char saved[14];
        std::memcpy(saved, join, sizeof saved);
        unsigned char back[14] = {0xff, 0x25, 0, 0, 0, 0};
        const void* target_back = mf_pass_back;
        std::memcpy(back + 6, &target_back, 8);
        write_code(join, back, sizeof back);
        constexpr int countries = 30, wars = 14;
        std::mt19937 random(60);
        std::vector<std::vector<unsigned char>> c(countries, std::vector<unsigned char>(0x4000)), war(wars, std::vector<unsigned char>(0x100));
        std::vector<std::vector<std::uint32_t>> country_wars(countries);
        std::vector<std::vector<unsigned char>> sides(wars * 2);
        std::vector<unsigned char> personality_on(0x100, 0), personality_off(0x100, 0);
        personality_on[l.opportunist_flag] = 1;
        std::vector<unsigned char> null_country_object(0x4000, 0), null_war_object(0x100, 0);
        const std::int64_t null_power = 77777;
        std::memcpy(null_country_object.data() + l.power, &null_power, 8);
        auto country_id = [](int i) { return static_cast<std::uint32_t>(i) | 0x11u << 24; };
        auto war_id = [](int i) { return static_cast<std::uint32_t>(i) | 0x22u << 24; };
        std::vector<unsigned char> country_entries(countries * 16), war_entries(wars * 16), country_db(0x40), war_db(0x40);
        for (int i = 0; i < countries; ++i) {
            const auto id = country_id(i);
            std::memcpy(c[i].data() + l.country_id, &id, 4);
            const std::int64_t power = static_cast<std::int64_t>(random() % 5000000) - (i == 7 ? 6000000 : 0);  // one negative
            std::memcpy(c[i].data() + l.power, &power, 8);
            auto* object = c[i].data();
            std::memcpy(country_entries.data() + i * 16 + 8, &object, 8);
        }
        // Wars: two sides of 1-4 members each; war 3's first member is a stale id (the null country).
        std::vector<std::vector<std::uint32_t>> attackers(wars), defenders(wars);
        for (int w = 0; w < wars; ++w) {
            const auto id = war_id(w);
            std::memcpy(war[w].data() + l.war_id, &id, 4);
            auto* object = war[w].data();
            std::memcpy(war_entries.data() + w * 16 + 8, &object, 8);
            std::vector<int> pool(countries);
            for (int i = 0; i < countries; ++i) pool[i] = i;
            std::shuffle(pool.begin(), pool.end(), random);
            const int a = 1 + static_cast<int>(random() % 4), d = 1 + static_cast<int>(random() % 4);
            for (int k = 0; k < a + d; ++k) {
                const bool stale = w == 3 && k == 0;
                const std::uint32_t member = stale ? (0x99u << 24 | 5u) : country_id(pool[k]);
                (k < a ? attackers[w] : defenders[w]).push_back(member);
                if (!stale) country_wars[pool[k]].push_back(id);
            }
            for (int side = 0; side < 2; ++side) {
                const auto& members = side ? defenders[w] : attackers[w];
                auto& data = sides[w * 2 + side];
                data.assign(members.size() * l.member_stride + 8, 0);
                for (std::size_t k = 0; k < members.size(); ++k) std::memcpy(data.data() + k * l.member_stride + l.member_id, &members[k], 4);
                auto* p = data.data();
                const std::int32_t n = static_cast<std::int32_t>(members.size());
                const std::size_t base = side ? l.defenders : l.attackers;
                std::memcpy(war[w].data() + base + 8, &p, 8);
                std::memcpy(war[w].data() + base + 0x14, &n, 4);
            }
        }
        country_wars[4].push_back(0x55u << 24 | 2u);  // a war id the registry no longer holds
        for (int i = 0; i < countries; ++i) {
            auto* ids = country_wars[i].data();
            const std::int32_t n = static_cast<std::int32_t>(country_wars[i].size());
            std::memcpy(c[i].data() + l.wars, &ids, 8);
            std::memcpy(c[i].data() + l.war_count, &n, 4);
        }
        auto registry = [](std::vector<unsigned char>& db, std::vector<unsigned char>& entries, std::uint32_t n) {
            auto* e = entries.data();
            std::memcpy(db.data() + 0x18, &e, 8);
            std::memcpy(db.data() + 0x20, &n, 4);
        };
        registry(country_db, country_entries, countries);
        registry(war_db, war_entries, wars);
        image.at<unsigned char*>(l.country_db_rva) = country_db.data();
        image.at<unsigned char*>(l.war_db_rva) = war_db.data();
        image.at<unsigned char*>(l.null_country_rva) = null_country_object.data();
        image.at<unsigned char*>(l.null_war_rva) = null_war_object.data();

        auto power_of = [&](std::uint32_t id) -> std::int64_t {
            const unsigned idx = id & 0xffffff;
            const std::int64_t p = (idx < static_cast<unsigned>(countries) && country_id(static_cast<int>(idx)) == id)
                                       ? *reinterpret_cast<std::int64_t*>(c[idx].data() + l.power) : null_power;
            const auto v = static_cast<std::int64_t>(static_cast<std::uint64_t>(p) << 15);
            return (v + (v < 0 ? 0xffff : 0)) >> 16;
        };
        auto war_index = [&](std::uint32_t id) {
            const unsigned w = id & 0xffffff;
            return (w < static_cast<unsigned>(wars) && war_id(static_cast<int>(w)) == id) ? static_cast<int>(w) : -1;
        };
        auto contains = [](const std::vector<std::uint32_t>& v, std::uint32_t x) { for (auto y : v) if (y == x) return true; return false; };
        // The engine's rule: one side of each of OUR wars, the side the target is on (attackers if it attacks).
        auto vanilla = [&](int us, int target) -> std::int64_t {
            std::int64_t sum = 0;
            if (country_wars[target].empty()) return 0;
            for (auto id : country_wars[us]) {
                const int w = war_index(id);
                if (w < 0) continue;  // the null war has no members
                for (auto m : contains(attackers[w], country_id(target)) ? attackers[w] : defenders[w]) sum += power_of(m);
            }
            return sum;
        };
        // The fix: the enemies of the target in each of the target's wars, us excepted.
        auto fixed = [&](int us, int target) -> std::int64_t {
            std::int64_t sum = 0;
            for (auto id : country_wars[target]) {
                const int w = war_index(id);
                if (w < 0) continue;
                for (auto m : contains(attackers[w], country_id(target)) ? defenders[w] : attackers[w])
                    if (m != country_id(us)) sum += power_of(m);
            }
            return sum;
        };
        std::vector<unsigned char> frame(0x200);
        auto run = [&](int us, int target, std::uint64_t rsi_in, PassRegs& r) {
            auto* t = c[target].data();
            auto* u = c[us].data();
            std::memcpy(frame.data() + l.target_slot, &t, 8);
            std::memcpy(frame.data() + 0x80, &u, 8);
            r = PassRegs{reinterpret_cast<std::uint64_t>(u), reinterpret_cast<std::uint64_t>(frame.data()),
                         reinterpret_cast<std::uint64_t>(country_db.data()), reinterpret_cast<std::uint64_t>(null_country_object.data()),
                         reinterpret_cast<std::uint64_t>(null_war_object.data()), rsi_in, rsi_in * 3, 0, 0};  // rdi starts non-zero, ZF clear
            mf_run_pass(&r, image.base + l.opportunist.site);
        };
        struct Case { int us, target; bool opportunist; };
        std::vector<Case> cases;
        for (int us = 0; us < countries; ++us)
            for (int target = 0; target < countries; ++target)
                if (us != target) cases.push_back({us, target, ((us + target) % 5) != 0});
        std::vector<std::int64_t> plain(cases.size());
        std::size_t nonzero_plain = 0, nonzero_fixed = 0, differ = 0;
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 1) check(smt::apply_mid_hooks(&hooks[4], 1), "write the opportunist run");
            for (std::size_t k = 0; k < cases.size(); ++k) {
                const auto& cs = cases[k];
                auto* p = cs.opportunist ? personality_on.data() : personality_off.data();
                std::memcpy(c[cs.us].data() + l.personality, &p, 8);
                PassRegs r{};
                const std::uint64_t rsi_in = 0x1234500 + k;
                run(cs.us, cs.target, rsi_in, r);
                check(r.rsi_out == rsi_in && r.r11_out == reinterpret_cast<std::uint64_t>(c[cs.target].data()),
                      "the join sees the first pass's sum and the target");
                const std::int64_t want = !cs.opportunist ? 0 : pass == 0 ? vanilla(cs.us, cs.target) : fixed(cs.us, cs.target);
                check(static_cast<std::int64_t>(r.rdi_out - rsi_in * 3) == want, pass == 0 ? "plain: the engine adds one side of each of our wars"
                                                                                : "hooked: the target's enemies in the target's wars");
                if (pass == 0) { plain[k] = want; nonzero_plain += want != 0; }
                else { nonzero_fixed += want != 0; differ += want != plain[k]; }
            }
        }
        check(nonzero_plain > 50 && nonzero_fixed > 50 && differ > 50, "both rules add power, and they differ");
        check(smt::apply_mid_hooks(&hooks[4], 1, true), "restore the opportunist run");
        write_code(join, saved, sizeof saved);
    }
    // ---- ai_war_plan_check --------------------------------------------------------------------------------------
    {
        // The score hook, against stand-ins of the engine's action routines placed at their own RVAs.
        auto thunk = [&](std::uintptr_t rva, const void* function) {
            unsigned char code[14] = {0xff, 0x25, 0, 0, 0, 0};
            std::memcpy(code + 6, &function, 8);
            write_code(image.base + rva, code, sizeof code);
        };
        thunk(l.action_factory.rva, reinterpret_cast<const void*>(&war::factory));
        thunk(l.action_init.rva, reinterpret_cast<const void*>(&war::init));
        thunk(l.action_possible.rva, reinterpret_cast<const void*>(&war::possible));
        thunk(l.action_destroy.rva, reinterpret_cast<const void*>(&war::destroy));
        war::wanted_type = l.declare_war_type;
        smt::original_war_score = &war::score;
        constexpr int countries = 6;
        std::vector<std::vector<unsigned char>> c(countries, std::vector<unsigned char>(0x100));
        std::vector<unsigned char> entries(countries * 16), db(0x40);
        for (int i = 0; i < countries; ++i) {
            const std::uint32_t id = static_cast<std::uint32_t>(i) | 0x44u << 24;
            std::memcpy(c[i].data() + l.war_country_id, &id, 4);
            auto* p = c[i].data();
            std::memcpy(entries.data() + i * 16 + 8, &p, 8);
        }
        auto* e = entries.data();
        std::memcpy(db.data() + 0x18, &e, 8);
        const std::uint32_t n = countries;
        std::memcpy(db.data() + 0x20, &n, 4);
        image.at<unsigned char*>(l.war_country_db_rva) = db.data();
        std::vector<unsigned char> relation(0x40);
        auto score_of = [&](int attacker, std::uint32_t defender_id, std::int64_t engine_score, bool allowed) {
            std::memcpy(relation.data() + l.relation_country, &defender_id, 4);
            war::next_score = engine_score;
            war::allowed = allowed;
            std::int64_t out = -99;
            bool truce = false;
            int token = 0;
            auto* r = smt::war_score_entry(&token, &out, relation.data(), &truce, c[attacker].data(), &token);
            check(r == &out && war::last_args_ok, "the engine's score routine gets the call's own arguments and its return");
            return out;
        };
        const std::uint32_t defender = 3u | 0x44u << 24;
        int created = war::created;
        check(score_of(1, defender, 5000, true) == 5000, "a declarable war keeps its score");
        check(war::created == created + 1 && war::last_attacker == c[1].data() && war::last_defender == c[3].data(),
              "the declare-war action is built for (attacker, the relation's country)");
        check(score_of(1, defender, 5000, false) == 0, "a war the rules forbid scores 0");
        created = war::created;
        check(score_of(1, defender, 0, false) == 0 && score_of(1, defender, -7, false) == -7 && war::created == created,
              "a score of 0 or less is not checked");
        check(score_of(2, 9u | 0x44u << 24, 4000, false) == 4000 && war::created == created, "an unknown defender is not checked");
        check(score_of(2, 3u | 0x45u << 24, 4000, false) == 4000 && war::created == created, "a recycled defender id is not checked");
        war::fail_create = true;
        check(score_of(2, defender, 4000, false) == 4000, "no action could be built: the engine's score");
        war::fail_create = false;
        check(war::created == war::destroyed && war::type_ok, "every action built is destroyed, with the declare-war type");
        check(smt::war_plans_refused() == 1, "one plan refused");

        // The preparing toggle: the engine's own run, plain and hooked.
        unsigned char* end = image.base + l.war_refresh.site + 15;
        const unsigned char saved = *end;
        write_code(end, "\xc3", 1);
        const void* window = image.base + l.war_refresh.site;
        std::vector<unsigned char> ai(l.ai_flags + 8);
        std::size_t asked = 0;
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 1) check(smt::apply_mid_hooks(&hooks[5], 1), "write the toggle run");
            for (std::uint32_t flags : {0u, 4u, 0x100u, 0x104u, 0x10u, 0x14u, 0x110u, 0x114u, 0xfffffeffu, 0xfffffffbu})
                for (std::uint32_t wanted : {0u, 0xffffffffu}) {
                    std::memcpy(ai.data() + l.ai_flags, &flags, 4);
                    const std::uint64_t rax = mf_run_toggle(ai.data(), wanted, window);
                    std::uint32_t after;
                    std::memcpy(&after, ai.data() + l.ai_flags, 4);
                    const std::uint32_t changed = (wanted ^ flags) & l.preparing_bit;
                    std::uint32_t want = flags ^ changed;
                    const bool stopped = changed && !(want & l.preparing_bit);
                    if (pass == 1 && stopped) want |= l.need_refresh_bit;
                    asked += pass == 1 && stopped;
                    check(rax == changed, "eax holds the changed bit, zero-extended");
                    check(after == want, pass ? "hooked: a stopped preparation also asks for a strategic refresh"
                                              : "plain: the engine only toggles the preparing bit");
                }
        }
        check(asked > 0, "some preparations stopped");
        check(smt::apply_mid_hooks(&hooks[5], 1, true), "restore the toggle run");
        write_code(end, &saved, 1);
    }
    std::printf("ai_mid_fixes_test: passed (colony fleets released %llu times, %llu widened searches, %llu boss estimates raised)\n",
                static_cast<unsigned long long>(smt::colony_ships_released()),
                static_cast<unsigned long long>(smt::construction_searches_widened()),
                static_cast<unsigned long long>(smt::boss_estimates_raised()));
    return 0;
}
