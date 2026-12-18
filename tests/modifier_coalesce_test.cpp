// Coalesced modifier recalculation (feature modifier_coalesce 2^51, C4), on top of the cascade gate (2^22,
// gate feature). The gate's production entry and the coalescer run against test countries laid out with the build's own
// offsets (weekly AI layout: registry, date, human players; gate layout: node lock, modifier entries). The two held
// sites' routines come from the gate's private fixture, at their own RVAs in a reserved fake image: the coalescer
// reads each site's node offset from those engine bytes, and each invalidation enters the gate through the site's
// own call instruction, so the gate sees the return address it sees in the game. Usage:
//     modifier_coalesce_test.exe <build-id> <modifier_cascade_gate.bin>
//
// The rebuild routine is a stand-in that writes a node's present "truth" into its modifier, and the engine's cascade a
// stand-in that records which nodes cascaded and the content their children were left with.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "engine_layout.hpp"
#include "game_epoch.hpp"
#include "modifier_cascade_gate.hpp"
#include "modifier_coalesce.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; };

static std::vector<Extracted> read_gate_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open the gate's private fixture");
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTMCG01", 8) && std::fread(&routines, 4, 1, input) == 1 &&
          routines >= 6 && routines <= 5 + smt::cascade_gate_max_sites, "fixture header");
    std::vector<Extracted> found(routines);
    for (auto& routine : found) {
        std::uint32_t size = 0, count = 0;
        check(std::fread(&routine.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1 &&
              std::fread(&count, 4, 1, input) == 1 && size && size < 0x10000 && count < 0x1000, "routine header");
        routine.code.resize(size);
        check(std::fread(routine.code.data(), 1, size, input) == size, "routine bytes");
        unsigned char skip[20];
        for (std::uint32_t i = 0; i < count; ++i) check(std::fread(skip, 1, 20, input) == 20, "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return found;
}

// ---- the fake image and the test world -----------------------------------------------------------------------------

static unsigned char* base = nullptr;
static const smt::BuildAdapter* build = nullptr;
static smt::CascadeGateLayout gate{};
static smt::WeeklyAiLayout weekly{};

static unsigned char* commit(std::uint64_t rva, std::size_t size, DWORD protect) {
    const std::uint64_t first = rva & ~0xfffull, last = (rva + size + 0xfff) & ~0xfffull;
    check(VirtualAlloc(base + first, last - first, MEM_COMMIT, protect) == base + first, "commit fake image pages");
    return base + rva;
}
template <class T> static void put(unsigned char* at, T value) { std::memcpy(at, &value, sizeof value); }
template <class T> static T get(const unsigned char* at) { T value; std::memcpy(&value, at, sizeof value); return value; }

constexpr std::size_t country_size = 0x3800, node_dirty = 0x108;
struct Country {
    alignas(16) unsigned char bytes[country_size]{};
    std::size_t node_offsets[2]{};
    unsigned char* node(int site) { return bytes + node_offsets[site]; }
};
static std::vector<Country*> countries;
static unsigned char registry[0x40]{}, state[0x200]{};
static std::vector<unsigned char> registry_entries;

struct NodeModel { std::uint64_t truth = 1; std::uint64_t entry[2]{}; std::uint64_t left_with = 0; bool cascaded = false; };
static std::map<const void*, NodeModel> models;
static int rebuilds = 0, cascades = 0;

// The modifier the gate reads: one entry holding the truth, no parent records.
static void write_content(unsigned char* node, NodeModel& m) {
    unsigned char* modifier = node + gate.node_modifier;
    m.entry[0] = m.truth; m.entry[1] = 1;  // value, type (at entry_type = 8)
    put<const void*>(modifier + gate.entries, m.entry);
    put<std::int32_t>(modifier + gate.entry_count, 1);
    put<const void*>(modifier + gate.parents, nullptr);
    put<std::int32_t>(modifier + gate.parent_count, 0);
}
static std::uint64_t content_of(unsigned char* node) {  // what a rebuild last wrote
    return get<std::uint64_t>(get<const unsigned char*>(node + gate.node_modifier + gate.entries));
}
static void fake_rebuild(void* node) {
    auto* n = static_cast<unsigned char*>(node);
    write_content(n, models[node]);
    n[node_dirty] = 0;
    ++rebuilds;
}
static void fake_cascade(void* node, std::uint32_t) {
    auto& m = models[node];
    m.left_with = content_of(static_cast<unsigned char*>(node));
    m.cascaded = true;
    ++cascades;
}

static Country* make_country(std::uint32_t index, bool human) {
    auto* c = new Country();
    const std::uint32_t id = 0x01000000u * 3 + index;
    put<std::uint32_t>(c->bytes + weekly.country_id_offset, id);
    put<std::int32_t>(c->bytes + weekly.human_players_offset, human ? 1 : 0);
    put<const void*>(registry_entries.data() + index * weekly.registry_entry_stride + weekly.registry_entry_object_offset, c);
    countries.push_back(c);
    return c;
}

static void set_day(std::int32_t day) {
    put<std::int32_t>(state + weekly.date_offset, weekly.date_epoch + day * weekly.hours_per_day);
}

using SiteCall = void (*)(void* node, std::uint32_t categories);
static SiteCall site_call[2] = {};

// The engine's site: dirty byte, then the cascade call (entered through the site's own call instruction).
static void invalidate(Country* c, int site) {
    unsigned char* node = c->node(site);
    node[node_dirty] = 1;
    site_call[site](node, 0xffffffffu);
}
// The engine's flush or a reader rebuilding a dirty node: the rebuild, nothing else.
static void engine_rebuild(Country* c, int site) {
    if (c->node(site)[node_dirty]) fake_rebuild(c->node(site));
}

static void fresh_node(Country* c, int site, std::uint64_t truth) {
    auto& m = models[c->node(site)];
    m.truth = truth;
    write_content(c->node(site), m);
    m.left_with = truth;
    c->node(site)[node_dirty] = 0;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    build = smt::find_build_id(argv[1]);
    check(build, "named build is reviewed");
    check((build->features & (smt::modifier_coalesce | smt::modifier_cascade_gate | smt::weekly_ai)) ==
              (smt::modifier_coalesce | smt::modifier_cascade_gate | smt::weekly_ai),
          "named build offers the coalescer, the gate and the weekly AI layout");
    gate = build->modifier_cascade_gate;
    weekly = build->weekly_ai;
    check(gate.site_count == 2, "two held sites");
    const auto fixture = read_gate_fixture(argv[2]);

    base = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x3400000, MEM_RESERVE, PAGE_NOACCESS));
    check(base, "reserve the fake image");
    // The two site routines, from the fixture, at their own RVAs.
    for (std::size_t s = 0; s < 2; ++s) {
        const auto& site = gate.sites[s];
        const Extracted* routine = nullptr;
        for (const auto& r : fixture) if (r.rva == site.routine.rva && r.code.size() == site.routine.size) routine = &r;
        check(routine != nullptr, "the gate's fixture holds the site routine");
        std::memcpy(commit(site.routine.rva, site.routine.size, PAGE_EXECUTE_READWRITE), routine->code.data(), site.routine.size);
    }
    // Pure decoding on the engine's bytes: the country's node, 0x35e0 on 4.6.0 (lea rbx,[rcx+35E0h]), and 0xa00
    // (add rbx,0A00h).
    const std::size_t offsets[2] = {
        smt::coalesce_node_offset(base + gate.sites[0].routine.rva, gate.sites[0].routine.size, gate.sites[0].site - gate.sites[0].routine.rva),
        smt::coalesce_node_offset(base + gate.sites[1].routine.rva, gate.sites[1].routine.size, gate.sites[1].site - gate.sites[1].routine.rva)};
    check(offsets[0] == country_field(0x35e0) && offsets[1] == 0xa00, "node offsets read from the engine's site routines");
    {   // Mutations of the decoder's input: no `mov rcx,rbx` before the call, a call that is not one, too far back.
        std::vector<unsigned char> code(base + gate.sites[0].routine.rva, base + gate.sites[0].routine.rva + gate.sites[0].routine.size);
        const std::size_t at = gate.sites[0].site - gate.sites[0].routine.rva;
        auto broken = code; broken[at - 1] = 0xc9;
        check(smt::coalesce_node_offset(broken.data(), broken.size(), at) == 0, "no mov rcx,rbx: no offset");
        broken = code; broken[at] = 0xe9;
        check(smt::coalesce_node_offset(broken.data(), broken.size(), at) == 0, "no call: no offset");
        check(smt::coalesce_node_offset(code.data(), at + 4, at) == 0, "a call past the routine's end: no offset");
        broken = code; for (std::size_t i = at - 35; i < at - 3; ++i) broken[i] = 0x90;
        check(smt::coalesce_node_offset(broken.data(), broken.size(), at) == 0, "no lea or add: no offset");
    }
    // Each site's call instruction now enters the production gate; `add rsp,8 ; ret` after it returns to the test.
    unsigned char* thunks = commit(0x1000, 0x200, PAGE_EXECUTE_READWRITE);
    unsigned char* t = thunks;
    unsigned char* entry_jump = t;  // mov rax, entry ; jmp rax
    *t++ = 0x48; *t++ = 0xb8; put<std::uint64_t>(t, reinterpret_cast<std::uint64_t>(&smt::invalidate_children_entry)); t += 8;
    *t++ = 0xff; *t++ = 0xe0;
    for (int s = 0; s < 2; ++s) {
        unsigned char* call = base + gate.sites[s].site;
        check(call[0] == 0xe8, "the site is a call");
        put<std::int32_t>(call + 1, static_cast<std::int32_t>(entry_jump - (call + 5)));
        const unsigned char tail[] = {0x48, 0x83, 0xc4, 0x08, 0xc3};  // add rsp,8 ; ret
        std::memcpy(call + 5, tail, sizeof tail);
        site_call[s] = reinterpret_cast<SiteCall>(t);  // sub rsp,8 ; mov rax, call ; jmp rax
        *t++ = 0x48; *t++ = 0x83; *t++ = 0xec; *t++ = 0x08;
        *t++ = 0x48; *t++ = 0xb8; put<std::uint64_t>(t, reinterpret_cast<std::uint64_t>(call)); t += 8;
        *t++ = 0xff; *t++ = 0xe0;
    }
    // The rebuild routine: a jump to the stand-in.
    unsigned char* rebuild = commit(gate.rebuild.rva, 16, PAGE_EXECUTE_READWRITE);
    rebuild[0] = 0x48; rebuild[1] = 0xb8; put<std::uint64_t>(rebuild + 2, reinterpret_cast<std::uint64_t>(&fake_rebuild));
    rebuild[10] = 0xff; rebuild[11] = 0xe0;
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    // The game state and the country registry.
    put<const void*>(commit(weekly.game_state_global_rva, 8, PAGE_READWRITE), state);
    put<const void*>(commit(weekly.country_registry_global_rva, 8, PAGE_READWRITE), registry);
    registry_entries.assign(64 * weekly.registry_entry_stride, 0);
    put<const void*>(registry + weekly.registry_entries_offset, registry_entries.data());
    put<std::uint32_t>(registry + weekly.registry_count_offset, 64);
    set_day(100);

    smt::configure_cascade_gate(base, *build);
    smt::original_invalidate_children = &fake_cascade;
    int cases = 0;

    Country* ai = make_country(1, false);
    Country* human = make_country(2, true);
    Country* stranger = new Country();  // not in the registry (the engine's null country, for example)
    put<std::uint32_t>(stranger->bytes + weekly.country_id_offset, 0x01000000u * 3 + 3);
    for (Country* c : {ai, human, stranger}) { c->node_offsets[0] = offsets[0]; c->node_offsets[1] = offsets[1]; }
    for (Country* c : {ai, human, stranger}) for (int s = 0; s < 2; ++s) fresh_node(c, s, 7);

    // 1. Without the coalescer: the gate rebuilds at every held invalidation.
    check(smt::cascade_gate_coalescer == nullptr, "the gate starts without a coalescer");
    rebuilds = cascades = 0;
    for (int i = 0; i < 10; ++i) invalidate(ai, 0);
    check(rebuilds == 10 && cascades == 0, "gate alone: ten rebuilds, nothing changed, no cascade");
    ++cases;

    // 2. With it: the first held invalidation of the day rebuilds, the other nine are left to the engine.
    check(smt::configure_modifier_coalesce(base, *build), "coalescer bound");
    check(smt::cascade_gate_coalescer != nullptr, "the gate has its coalescer");
    rebuilds = cascades = 0;
    for (int i = 0; i < 10; ++i) invalidate(ai, 0);
    check(rebuilds == 1 && cascades == 0 && ai->node(0)[node_dirty] == 1, "AI: one rebuild today; the node stays dirty for the engine");
    check(smt::coalesce_counts().deferred == 9, "nine invalidations deferred");
    engine_rebuild(ai, 0);
    check(rebuilds == 2, "the engine rebuilds the deferred node once");
    ++cases;

    // 3. A human country and a country outside the registry keep the gate exactly.
    rebuilds = 0;
    for (int i = 0; i < 10; ++i) invalidate(human, 0);
    for (int i = 0; i < 10; ++i) invalidate(stranger, 1);
    check(rebuilds == 20, "human and unregistered countries: a rebuild at every invalidation");
    ++cases;

    // 4. A change after the first invalidation of the day reaches the children on the next day's first one.
    set_day(101);
    rebuilds = cascades = 0;
    invalidate(ai, 0);                                         // first today: settled, no change
    models[ai->node(0)].truth = 8;                             // the country's data changes...
    invalidate(ai, 0);                                         // ...and its invalidation is deferred
    check(cascades == 0, "the change is not cascaded the same day");
    engine_rebuild(ai, 0);                                     // the flush rebuilds it with the new content
    check(content_of(ai->node(0)) == 8 && models[ai->node(0)].left_with == 7, "children still hold the old content");
    set_day(102);
    invalidate(ai, 0);                                         // no change since the flush, but the children are behind
    check(cascades == 1 && models[ai->node(0)].left_with == 8, "next day: the children catch up");
    check(smt::coalesce_counts().caught_up == 1, "one catch-up counted");
    ++cases;

    // 5. A change seen by the gate cascades at once, and the relay site is coalesced on its own.
    set_day(103);
    cascades = rebuilds = 0;
    models[ai->node(1)].truth = 9;
    invalidate(ai, 1);
    check(rebuilds == 1 && cascades == 1 && models[ai->node(1)].left_with == 9, "relay node: a change cascades");
    invalidate(ai, 1);
    invalidate(ai, 0);
    check(rebuilds == 2, "relay deferred; the main node's first invalidation today rebuilds");
    ++cases;

    // 6. An unknown date and unreadable content keep the gate.
    put<std::int32_t>(state + weekly.date_offset, weekly.date_epoch - 48);
    rebuilds = 0;
    invalidate(ai, 0); invalidate(ai, 0);
    check(rebuilds == 2, "before the epoch: no coalescing");
    set_day(104);
    invalidate(ai, 0);
    put<std::int32_t>(ai->node(0) + gate.node_modifier + gate.entry_count, -1);  // unreadable before the rebuild...
    rebuilds = 0;
    invalidate(ai, 0);
    check(rebuilds == 0 && smt::coalesce_counts().deferred > 0, "settled today: deferred without reading the node");
    // an earlier change: another save loads on the same day count, and its node sits at the same address. The settlement belongs to
    // the old game: once the game epoch has moved the invalidation is not deferred.
    smt::note_game_replaced();
    put<std::int32_t>(ai->node(0) + gate.node_modifier + gate.entry_count, 0);
    write_content(ai->node(0), models[ai->node(0)]);
    rebuilds = 0;
    invalidate(ai, 0);
    check(rebuilds == 1, "after a load, the same node on the same day is rebuilt, not deferred");
    set_day(105);
    write_content(ai->node(0), models[ai->node(0)]);
    // Unreadable after the rebuild: the settlement is forgotten, so tomorrow's first invalidation is the gate's own.
    struct Unreadable { static void rebuild(void* node) { fake_rebuild(node); put<std::int32_t>(static_cast<unsigned char*>(node) + gate.node_modifier + gate.entry_count, -1); } };
    put<std::uint64_t>(rebuild + 2, reinterpret_cast<std::uint64_t>(&Unreadable::rebuild));
    FlushInstructionCache(GetCurrentProcess(), rebuild, 16);
    cascades = 0;
    models[ai->node(0)].truth = 11;                            // changed, and the rebuild leaves it unreadable
    invalidate(ai, 0);
    check(cascades == 1 && models[ai->node(0)].left_with == 11, "content unreadable after the rebuild: cascaded");
    put<std::uint64_t>(rebuild + 2, reinterpret_cast<std::uint64_t>(&fake_rebuild));
    FlushInstructionCache(GetCurrentProcess(), rebuild, 16);
    write_content(ai->node(0), models[ai->node(0)]);
    // The settlement of day 104 (content 8) is forgotten: the next day's first invalidation, with nothing changed,
    // is the gate's own verdict and cascades nothing (a remembered 8 would cascade again).
    set_day(106);
    cascades = rebuilds = 0;
    invalidate(ai, 0);
    check(rebuilds == 1 && cascades == 0, "an unreadable result is forgotten, not compared later");
    ++cases;

    // 7. Random days over AI and human countries, against the rule: right after the first held invalidation of a day,
    //    and after every one for a human country, the children hold the node's content; the gate alone, same sequence,
    //    rebuilds at least as often.
    auto run = [&](bool coalesced, std::uint32_t seed, int& rebuild_total) {
        smt::reset_modifier_coalesce();
        if (coalesced) check(smt::configure_modifier_coalesce(base, *build), "coalescer bound again");
        check((smt::cascade_gate_coalescer != nullptr) == coalesced, "coalescer bound as asked");
        std::vector<Country*> world;
        for (std::uint32_t i = 0; i < 8; ++i) {
            Country* c = make_country(10 + i, i % 4 == 3);
            c->node_offsets[0] = offsets[0]; c->node_offsets[1] = offsets[1];
            fresh_node(c, 0, 1000 + i); fresh_node(c, 1, 2000 + i);
            world.push_back(c);
        }
        std::mt19937 random(seed);
        rebuilds = 0;
        int violations = 0;
        for (std::int32_t day = 200; day < 260; ++day) {
            set_day(day);
            std::map<const void*, bool> first;
            for (int op = 0; op < 120; ++op) {
                Country* c = world[random() % world.size()];
                const int site = static_cast<int>(random() % 2);
                switch (random() % 4) {
                case 0: models[c->node(site)].truth = 3000 + random() % 5; break;   // the data changes
                case 1: engine_rebuild(c, site); break;                            // a reader or the flush
                default: {
                    const bool is_first = !first[c->node(site)];
                    first[c->node(site)] = true;
                    invalidate(c, site);
                    const bool human_country = get<std::int32_t>(c->bytes + weekly.human_players_offset) != 0;
                    if ((human_country || is_first || !coalesced) && c->node(site)[node_dirty] == 0) {
                        auto& m = models[c->node(site)];
                        violations += m.left_with != content_of(c->node(site)) || content_of(c->node(site)) != m.truth;
                    }
                }
                }
            }
            for (Country* c : world) for (int s = 0; s < 2; ++s) engine_rebuild(c, s);  // the day's flush
        }
        rebuild_total = rebuilds;
        return violations;
    };
    int alone = 0, together = 0;
    for (std::uint32_t seed : {1u, 2u, 3u, 4u, 5u}) {
        check(run(false, seed, alone) == 0, "gate alone: children hold the content after every held invalidation");
        check(run(true, seed, together) == 0, "coalesced: children hold the content after each day's first invalidation");
        check(together < alone, "coalesced: fewer rebuilds than the gate alone");
        cases += 2;
    }
    std::printf("modifier coalesce: %d scenario groups, last random run %d rebuilds coalesced vs %d gate alone; counts "
                "deferred=%llu settled=%llu caught_up=%llu\n", cases, together, alone,
                static_cast<unsigned long long>(smt::coalesce_counts().deferred),
                static_cast<unsigned long long>(smt::coalesce_counts().settled),
                static_cast<unsigned long long>(smt::coalesce_counts().caught_up));
    return 0;
}
