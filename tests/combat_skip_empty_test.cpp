// Feature combat_skip_empty (bit 262144): the engine's fleet id -> SCombatParticipants map insert, extracted from the
// installed executable, runs here twice over the same random ticks: plain, and behind the production hook (installed
// with MinHook on the relocated entry, as in the game). After every tick, what each reader would see is compared: a
// fleet whose last participants in the tick were non-empty has exactly those participants in both maps, and a fleet
// whose last participants were empty is missing or empty in the hooked map (both readers treat the two alike).
// The micro update's bytes are fingerprinted through the production check.
// Usage: combat_skip_empty_test.exe <build-id> <combat_skip_empty.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "combat_skip_empty.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Routine { std::vector<unsigned char> code; std::vector<relocated::External> externals; };

static Routine read_routine(FILE* input) {
    Routine r;
    std::uint32_t size = 0, count = 0;
    check(std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size > 0 && size < 0x10000, "routine header");
    r.code.resize(size);
    check(std::fread(r.code.data(), 1, size, input) == size, "routine bytes");
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
              std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
        r.externals.push_back(e);
    }
    return r;
}

// ---- the engine world the insert touches ---------------------------------------------------------------------------
// Globals (4.6.0): the map object 0x372c980 (only passed to the grow path), its slot array 0x372c988, entry count
// 0x372c990, hash mask 0x372c994, longest probe 0x372c998 (byte), load factor 0x372c99c (float). Slots are 0xc0 bytes:
// +0 hash, +4 probe distance (0 empty, 0xff end), +8 fleet id, +0x10 the SCombatParticipants (0xb0 bytes).
// Calls: 0x34e050 construct(dst, src), 0x34e260 assign(dst, src), 0x2ee000 destroy(p). The grow path (0x365b40,
// 0x366b70, 0x359e20) is left unbound: reaching it fails the test, and the table is sized so it never is.
const std::uint64_t rva_slots = P(0x372c988), rva_count = P(0x372c990), rva_mask = P(0x372c994), rva_probe = P(0x372c998),
                        rva_load = P(0x372c99c), rva_construct = P(0x34e050), rva_assign = P(0x34e260), rva_destroy = P(0x2ee000);
constexpr std::size_t slot_size = 0xc0, value_offset = 0x10, value_size = 0xb0;
constexpr std::int32_t mask = 255;
constexpr std::uint8_t longest_probe = 48;
constexpr std::size_t slot_count = mask + 1 + longest_probe + 1;  // the last slot is the end marker

static int constructs = 0, assigns = 0, destroys = 0;
static void* stub_construct(void* dst, const void* src) { ++constructs; std::memcpy(dst, src, value_size); return dst; }
static void* stub_assign(void* dst, const void* src) { ++assigns; std::memcpy(dst, src, value_size); return dst; }
static void stub_destroy(void*) { ++destroys; }

using Value = std::vector<unsigned char>;

struct Table {
    relocated::Routine run;
    std::vector<unsigned char> slots = std::vector<unsigned char>(slot_count * slot_size);
    unsigned char* entry = nullptr;
    std::int32_t* count = nullptr;
    void load(const Routine& insert, std::uint64_t rva) {
        run.bind(rva_construct, reinterpret_cast<const void*>(&stub_construct));
        run.bind(rva_assign, reinterpret_cast<const void*>(&stub_assign));
        run.bind(rva_destroy, reinterpret_cast<const void*>(&stub_destroy));
        unsigned char* data = slots.data();
        std::memcpy(run.data(rva_slots), &data, 8);
        count = reinterpret_cast<std::int32_t*>(run.data(rva_count));
        std::memcpy(run.data(rva_mask), &mask, 4);
        *run.data(rva_probe) = longest_probe;
        const float load_factor = 0.9f;
        std::memcpy(run.data(rva_load), &load_factor, 4);
        slots[(slot_count - 1) * slot_size + 4] = 0xff;
        entry = run.load(insert.code.data(), insert.code.size(), rva, insert.externals);
    }
    // The micro update's clear: every occupied slot destroyed and emptied, the count back to zero.
    void clear() {
        for (std::size_t i = 0; i + 1 < slot_count; ++i) {
            unsigned char* s = slots.data() + i * slot_size;
            if (s[4]) { stub_destroy(s + value_offset); s[4] = 0; --*count; }
        }
        check(*count == 0, "the clear leaves an empty map");
    }
    // Any reader's answer: the participants stored for `id`, or nullptr. Ids must be unique in the table.
    const unsigned char* find(std::uint32_t id) const {
        const unsigned char* found = nullptr;
        for (std::size_t i = 0; i + 1 < slot_count; ++i) {
            const unsigned char* s = slots.data() + i * slot_size;
            std::uint32_t key;
            std::memcpy(&key, s + 8, 4);
            if (s[4] && key == id) { check(!found, "an id is stored once"); found = s + value_offset; }
        }
        return found;
    }
};

static std::uint32_t fnv(std::uint32_t id) {  // the micro update's hash of the fleet id (FNV-1a over its bytes)
    std::uint32_t h = 0x811c9dc5;
    for (int i = 0; i < 4; ++i) h = (h ^ ((id >> (8 * i)) & 0xff)) * 0x1000193;
    return h;
}

using Insert = smt::CombatInsertResult* (*)(void*, smt::CombatInsertResult*, std::uint32_t, const std::uint32_t*, const unsigned char*);
// The micro update's first loop for one fleet: insert, and assign the value to the entry found when nothing was inserted.
static void caller(Insert insert, std::uint32_t id, const Value& value) {
    smt::CombatInsertResult result{reinterpret_cast<void*>(1), false};
    insert(nullptr, &result, fnv(id), &id, value.data());
    if (!result.inserted) stub_assign(static_cast<unsigned char*>(result.entry) + value_offset, value.data());
}

static Value participants(std::mt19937& random, const smt::CombatSkipEmptyLayout& layout, bool empty) {
    Value v(value_size, 0);
    for (std::uint32_t k = 0; k < layout.array_count; ++k) {  // data pointers point nowhere real; only counts are read
        const std::uint64_t data = 0x1000 + k;
        std::memcpy(v.data() + layout.first_count_offset - 0xc + k * layout.array_stride, &data, 8);
    }
    if (empty) return v;
    if (random() % 4 == 0) {
        const std::uint16_t field = static_cast<std::uint16_t>(1 + random() % 0xfffe);
        std::memcpy(v.data() + layout.tail_offset, &field, 2);
    } else {
        const std::int32_t n = 1 + static_cast<std::int32_t>(random() % 5);
        std::memcpy(v.data() + layout.first_count_offset + (random() % layout.array_count) * layout.array_stride, &n, 4);
    }
    v[0x80] = static_cast<unsigned char>(random());  // an opaque byte that must travel with the value
    return v;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::combat_skip_empty), "named build offers combat_skip_empty");
    const auto& layout = build->combat_skip_empty;
    check(layout.count_rva == rva_count && layout.first_count_offset == 0x14 && layout.tail_offset == 0xa8 &&
          layout.array_count == 7 && layout.array_stride == 0x18 && layout.inserted_offset == 8, "reviewed layout");
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private combat_skip_empty fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTCSE01", 8), "fixture header");
    Routine insert = read_routine(input), tick = read_routine(input);
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(insert.code.size() == layout.insert.size && tick.code.size() == layout.micro_update.size, "routine sizes match the build");

    // Fingerprints through the production check, at base + rva in a fake image.
    constexpr std::size_t slot = 0x2000;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 2 * slot, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image, insert.code.data(), insert.code.size());
    std::memcpy(image + slot, tick.code.data(), tick.code.size());
    smt::BuildAdapter local = *build;
    local.combat_skip_empty.insert.rva = 0;
    local.combat_skip_empty.micro_update.rva = slot;
    check(!smt::combat_skip_empty_routines_match(image, local), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, 2 * slot, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::combat_skip_empty_routines_match(image, local), "both routines match their reviewed bytes");
    int refusals = 0;
    for (std::size_t at : {std::size_t{0}, insert.code.size() / 2, slot + tick.code.size() / 3}) {
        image[at] ^= 0x01;
        check(!smt::combat_skip_empty_routines_match(image, local), "a modified routine is refused");
        image[at] ^= 0x01;
        ++refusals;
    }
    for (int field = 0; field < 4; ++field) {
        smt::BuildAdapter off = local;
        if (field == 0) off.combat_skip_empty.tail_offset += 4;
        if (field == 1) off.combat_skip_empty.array_count = 6;
        if (field == 2) off.combat_skip_empty.inserted_offset = 0;
        if (field == 3) off.combat_skip_empty.count_rva = 0;
        check(!smt::combat_skip_empty_routines_match(image, off), "a layout the code does not read is refused");
        ++refusals;
    }

    // The engine's insert, relocated twice. The hooked copy gets the production hook through MinHook, so the micro
    // update's call lands on the hook and the trampoline runs the engine's relocated instructions.
    Table plain, hooked;
    plain.load(insert, layout.insert.rva);
    hooked.load(insert, layout.insert.rva);
    check(MH_Initialize() == MH_OK, "MinHook");
    void* trampoline = nullptr;
    check(MH_CreateHook(hooked.entry, reinterpret_cast<void*>(&smt::combat_insert_entry), &trampoline) == MH_OK &&
          MH_EnableHook(hooked.entry) == MH_OK, "the insert's entry hooks");
    smt::original_combat_insert = reinterpret_cast<smt::CombatInsert>(trampoline);
    smt::configure_combat_skip_empty(hooked.count, layout);
    const auto plain_insert = reinterpret_cast<Insert>(plain.entry);
    const auto hooked_insert = reinterpret_cast<Insert>(hooked.entry);

    std::mt19937 random(0x5eed4u);
    std::uint64_t fleets_seen = 0, empty_last = 0, plain_entries = 0, hooked_entries = 0, revived_empty = 0;
    for (int t = 0; t < 300; ++t) {
        plain.clear();
        hooked.clear();
        // The last participants each fleet had this tick, and whether the generator made them empty. The test never asks
        // the code under test which values are empty.
        std::map<std::uint32_t, std::pair<Value, bool>> last;
        const int fleets = 20 + static_cast<int>(random() % 60);
        for (int f = 0; f < fleets; ++f) {
            const std::uint32_t id = 0x01000000u + static_cast<std::uint32_t>(random() % 140);  // repeats within a tick
            const bool empty = random() % 10 < 8;                  // most fleets are not in combat
            const Value value = participants(random, layout, empty);
            if (!empty && last.count(id) == 0 && random() % 3 == 0) {
                caller(plain_insert, id, value);                   // non-empty first, then empty: the entry must empty
                caller(hooked_insert, id, value);
                const Value none = participants(random, layout, true);
                caller(plain_insert, id, none);
                caller(hooked_insert, id, none);
                last[id] = {none, true};
                ++revived_empty;
                continue;
            }
            caller(plain_insert, id, value);
            caller(hooked_insert, id, value);
            last[id] = {value, empty};
        }
        check(*hooked.count <= *plain.count, "the hooked map never holds more entries");
        plain_entries += static_cast<std::uint64_t>(*plain.count);
        hooked_entries += static_cast<std::uint64_t>(*hooked.count);
        for (const auto& [id, kept] : last) {
            const auto& [value, generated_empty] = kept;
            ++fleets_seen;
            const unsigned char* p = plain.find(id);
            const unsigned char* h = hooked.find(id);
            check(p && !std::memcmp(p, value.data(), value_size), "the engine's own map holds every fleet's last participants");
            if (generated_empty) {
                ++empty_last;
                check(!h || !std::memcmp(h, value.data(), value_size), "an empty fleet reads as empty: missing, or stored empty");
            } else {
                check(h && !std::memcmp(h, value.data(), value_size), "a fleet in combat keeps exactly its participants");
            }
        }
        for (std::size_t i = 0; i + 1 < slot_count; ++i) {         // nothing extra in the hooked map
            const unsigned char* s = hooked.slots.data() + i * slot_size;
            std::uint32_t key;
            std::memcpy(&key, s + 8, 4);
            check(!s[4] || last.count(key), "the hooked map holds only fleets of this tick");
        }
    }
    check(smt::combat_inserts_skipped() > 0 && smt::combat_inserts_passed() > 0, "both paths taken");
    check(constructs > 0 && assigns > 0 && destroys > 0, "the engine's insert constructed, the callers assigned, the clears destroyed");
    check(hooked_entries * 2 < plain_entries, "most entries are skipped");
    check(MH_DisableHook(hooked.entry) == MH_OK && MH_RemoveHook(hooked.entry) == MH_OK, "insert unhooked");
    check(!std::memcmp(hooked.entry, plain.entry, 16), "the relocated entry is restored");
    std::printf("PASS: %llu fleet-ticks over 300 ticks, %llu ending empty, %llu non-empty then empty; entries %llu plain, "
                "%llu hooked; inserts skipped %llu, passed %llu; %d refusals\n",
                static_cast<unsigned long long>(fleets_seen), static_cast<unsigned long long>(empty_last),
                static_cast<unsigned long long>(revived_empty), static_cast<unsigned long long>(plain_entries),
                static_cast<unsigned long long>(hooked_entries), static_cast<unsigned long long>(smt::combat_inserts_skipped()),
                static_cast<unsigned long long>(smt::combat_inserts_passed()), refusals);
    return 0;
}
