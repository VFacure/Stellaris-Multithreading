// Feature modifier_cascade_gate: the engine's node rebuild routine and the two routines that hold the reviewed call
// sites, extracted from the installed executable, run around a stand-in cascade routine. Plain, every invalidation
// cascades. With the production hook installed on the stand-in through MinHook, the engine's own caller cascades only
// when the node's rebuilt content differs, whatever the order of its records; a taken lock or unreadable content
// leaves the engine's cascade; every other caller reaches the engine. The node, its modifier and its source names are
// test objects laid out as the manifest says; tools/modifier_cascade_gate.py checks that layout against the
// instructions. Usage: modifier_cascade_gate_test.exe <build-id> <modifier_cascade_gate.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "engine_layout.hpp"
#include "build_guard.hpp"
#include "modifier_cascade_gate.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <tuple>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// ---- The fixture ----
struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };

static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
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
        routine.externals.resize(count);
        for (auto& e : routine.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
                  std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    return found;
}

// ---- The model: what a node's modifier should hold, and the test objects the engine code and the gate read ----
struct EntryState { std::uint64_t value; std::uint32_t type; };
struct ParentState { std::uint64_t multiplier; std::uint32_t name; std::uint32_t category; bool empty_name; };
using Content = std::pair<std::vector<std::tuple<std::uint64_t, std::uint32_t>>,
                          std::vector<std::tuple<std::uint64_t, std::uint32_t, std::uint32_t, bool>>>;

struct Child { bool dirty = false; bool linked = true; };

struct Model {
    std::vector<EntryState> entries;
    std::vector<ParentState> parents;
    std::vector<Child> children = std::vector<Child>(5);
    int rebuilds = 0;
    bool self_cascade = true;       // the rebuild cascades its own node with a category mask, as the engine's does
    Model* nested = nullptr;        // a rebuild that invalidates another country through the engine's caller
    bool leaves_unreadable = false; // the rebuild leaves a modifier the gate cannot read
    // What the last rebuild wrote; the node points into these.
    std::vector<unsigned char> built_entries, built_parents;
    std::vector<std::unique_ptr<unsigned char[]>> built_names;
    unsigned char* country = nullptr;  // the block that holds the node
    unsigned char* node = nullptr;
    Content content() const {
        Content c;
        for (const auto& e : entries) c.first.emplace_back(e.value, e.type);
        for (const auto& p : parents) c.second.emplace_back(p.multiplier, p.empty_name ? 0 : p.name, p.category, p.empty_name);
        std::sort(c.first.begin(), c.first.end());
        std::sort(c.second.begin(), c.second.end());
        return c;
    }
};

static const smt::CascadeGateLayout* layout = nullptr;
// Node fields the engine's own routines use; the gate reads none of them. They are in the fixture's instructions.
constexpr std::size_t node_id = 0x8, node_calc = 0x48, node_dirty = 0x108, node_model = 0x1c0;
const std::size_t main_node_offset = country_field(0x35e0);  // the country's modifier node
constexpr std::size_t relay_node_offset = 0xa00, country_size = 0x3800;
constexpr std::uint32_t every_category = 0xffffffffu, some_categories = 0x4;

template <class Value> static void put(unsigned char* at, Value value) { std::memcpy(at, &value, sizeof value); }
template <class Value> static Value get(const unsigned char* at) { Value value; std::memcpy(&value, at, sizeof value); return value; }
static Model* model_of(const void* node) { return get<Model*>(static_cast<const unsigned char*>(node) + node_model); }

// Source name tables. The gate only calls a hash virtual that lies inside the image, so these live in the image.
static const void* name_table = nullptr;        // hash virtual returns the dword at +8
static const void* empty_name_table = nullptr;  // hash virtual returns zero, as the engine's empty name does
static const void* outside_table[8] = {};       // a table outside the image

// ---- Stand-ins for the engine routines the fixture calls ----
struct CascadeCall { void* node; std::uint32_t categories; };
static std::vector<CascadeCall> cascades;
static std::vector<std::uint32_t> enqueued;
__attribute__((noinline)) static void fake_cascade(void* node, std::uint32_t categories) {
    cascades.push_back({node, categories});
    if (categories == every_category)
        for (auto& child : model_of(node)->children) { child.dirty = true; child.linked = false; }
    asm volatile("");
}
static void fake_enqueue(void*, std::uint32_t id, std::uint32_t) { enqueued.push_back(id); }
// Called through a volatile pointer so that the call goes to the routine's entry, where the hook sits.
static const smt::InvalidateChildren volatile cascade_entry = &fake_cascade;
static void (*invalidate_country)(void* country) = nullptr;  // the engine's CCountry::InvalidateModifier, relocated

// The node's rebuild delegate: writes the model's content into fresh arrays, in a new order every time.
static std::uint64_t calc(void*, void* node_pointer) {
    auto* node = static_cast<unsigned char*>(node_pointer);
    Model& model = *model_of(node);
    ++model.rebuilds;
    const std::size_t turn = static_cast<std::size_t>(model.rebuilds);
    model.built_entries.assign(model.entries.size() * layout->entry_size, 0);
    for (std::size_t i = 0; i < model.entries.size(); ++i) {
        const EntryState& e = model.entries[(i + turn) % model.entries.size()];
        put(model.built_entries.data() + i * layout->entry_size, e.value);
        put(model.built_entries.data() + i * layout->entry_size + layout->entry_type, e.type);
    }
    model.built_parents.assign(model.parents.size() * layout->parent_size, 0);
    model.built_names.clear();
    for (std::size_t i = 0; i < model.parents.size(); ++i) {
        const ParentState& p = model.parents[(i + turn) % model.parents.size()];
        unsigned char* record = model.built_parents.data() + i * layout->parent_size;
        model.built_names.emplace_back(new unsigned char[16]());  // a new name object at every rebuild
        unsigned char* name = model.built_names.back().get();
        put(name, p.empty_name ? empty_name_table : name_table);
        put(name + 8, p.name);
        put(record, static_cast<std::uint64_t>(0x1000 + turn));  // the cloned parent: an address, not content
        put(record + layout->parent_multiplier, p.multiplier);
        put(record + layout->parent_name, name);
        put(record + layout->parent_category, p.category);
    }
    unsigned char* modifier = node + layout->node_modifier;
    put(modifier + layout->entries, model.built_entries.data());
    put(modifier + layout->entry_count, static_cast<std::int32_t>(model.entries.size()));
    put(modifier + layout->parents, model.built_parents.data());
    put(modifier + layout->parent_count, static_cast<std::int32_t>(model.parents.size()));
    if (model.leaves_unreadable) put(modifier + layout->entry_count, std::int32_t{-1});
    if (model.nested) invalidate_country(model.nested->country);
    if (model.self_cascade) cascade_entry(node, some_categories);
    return 0;
}
static void release_old(void*, void*) {}
static const void* calc_table[3] = {nullptr, nullptr, reinterpret_cast<const void*>(&calc)};
static const void* calc_object[1] = {calc_table};
static const void* modifier_table[14] = {};
static const unsigned char node_type[16] = {0, 0, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0};

static std::uint32_t next_id = 100;
static void make_node(Model& model, std::size_t node_offset) {
    model.country = static_cast<unsigned char*>(std::calloc(1, country_size));
    check(model.country, "country block");
    model.node = model.country + node_offset;
    put(model.node, static_cast<const void*>(node_type));
    put(model.node + node_id, next_id++);
    put(model.node + node_calc, static_cast<const void*>(calc_object));
    put(model.node + layout->node_modifier, static_cast<const void*>(modifier_table));
    put(model.node + node_model, &model);
    InitializeSRWLock(reinterpret_cast<SRWLOCK*>(model.node + layout->node_lock));
}
static void settle(Model& model) {  // every child rebuilt from the node's present content
    for (auto& child : model.children) child = Child{};
}
static bool children_dirty(const Model& model) {
    return std::all_of(model.children.begin(), model.children.end(), [](const Child& c) { return c.dirty && !c.linked; });
}
static bool children_clean(const Model& model) {
    return std::all_of(model.children.begin(), model.children.end(), [](const Child& c) { return !c.dirty && c.linked; });
}
static Content built(const Model& model) {
    Content c;
    const unsigned char* modifier = model.node + layout->node_modifier;
    const auto* entries = get<const unsigned char*>(modifier + layout->entries);
    for (std::int32_t i = 0; i < get<std::int32_t>(modifier + layout->entry_count); ++i)
        c.first.emplace_back(get<std::uint64_t>(entries + i * layout->entry_size), get<std::uint32_t>(entries + i * layout->entry_size + layout->entry_type));
    const auto* parents = get<const unsigned char*>(modifier + layout->parents);
    for (std::int32_t i = 0; i < get<std::int32_t>(modifier + layout->parent_count); ++i) {
        const unsigned char* record = parents + i * layout->parent_size;
        const auto* name = get<const unsigned char*>(record + layout->parent_name);
        const bool empty = get<const void*>(name) == empty_name_table;
        c.second.emplace_back(get<std::uint64_t>(record + layout->parent_multiplier), empty ? 0 : get<std::uint32_t>(name + 8),
                              get<std::uint32_t>(record + layout->parent_category), empty);
    }
    std::sort(c.first.begin(), c.first.end());
    std::sort(c.second.begin(), c.second.end());
    return c;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::modifier_cascade_gate), "named build offers the modifier cascade gate");
    const smt::CascadeGateLayout& reviewed = build->modifier_cascade_gate;
    layout = &reviewed;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const smt::Routine* named[] = {&reviewed.cascade, &reviewed.rebuild, &reviewed.enqueue, &reviewed.merge, &reviewed.append_parent};
    check(fixture.size() == 5 + reviewed.site_count && reviewed.site_count >= 2, "the fixture holds five routines and every site's routine");
    for (std::size_t i = 0; i < fixture.size(); ++i) {
        const smt::Routine& routine = i < 5 ? *named[i] : reviewed.sites[i - 5].routine;
        check(fixture[i].rva == routine.rva && smt::routine_matches(routine, fixture[i].code.data(), fixture[i].code.size()),
              "each fixture routine is the build's");
    }
    check(reviewed.sites[0].site - reviewed.sites[0].routine.rva + reviewed.call_length <= reviewed.sites[0].routine.size &&
          reviewed.sites[1].site - reviewed.sites[1].routine.rva + reviewed.call_length <= reviewed.sites[1].routine.size,
          "both reviewed sites lie inside their routines");

    // Fingerprints through the production check: every routine at its own offset in a fake image.
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image, "image");
    smt::BuildAdapter local = *build;
    std::vector<smt::GuiCallSite> local_sites(reviewed.sites, reviewed.sites + reviewed.site_count);
    std::vector<std::size_t> placed;
    std::size_t next = 0x100;
    smt::Routine* local_named[] = {&local.modifier_cascade_gate.cascade, &local.modifier_cascade_gate.rebuild, &local.modifier_cascade_gate.enqueue,
                                   &local.modifier_cascade_gate.merge, &local.modifier_cascade_gate.append_parent};
    for (std::size_t i = 0; i < fixture.size(); ++i) {
        std::memcpy(image + next, fixture[i].code.data(), fixture[i].code.size());
        (i < 5 ? *local_named[i] : local_sites[i - 5].routine).rva = next;
        placed.push_back(next);
        next += (fixture[i].code.size() + 0xff) & ~static_cast<std::size_t>(0xff);
    }
    local.modifier_cascade_gate.sites = local_sites.data();
    check(smt::cascade_gate_routines_match(image, local), "reviewed bytes are accepted");
    int refused = 0;
    for (std::size_t i = 0; i < fixture.size(); ++i) {
        image[placed[i] + fixture[i].code.size() / 2] ^= 1;
        check(!smt::cascade_gate_routines_match(image, local), "a modified routine is refused"); ++refused;
        image[placed[i] + fixture[i].code.size() / 2] ^= 1;
        smt::Routine& routine = i < 5 ? *local_named[i] : local_sites[i - 5].routine;
        const std::size_t size = routine.size;
        routine.size = 0;
        check(!smt::cascade_gate_routines_match(image, local), "a missing routine is refused"); ++refused;
        routine.size = size;
    }
    local.modifier_cascade_gate.site_count = 0;
    check(!smt::cascade_gate_routines_match(image, local), "a layout without a site is refused"); ++refused;
    {
        // One more site than the gate holds, every one of them valid.
        const std::vector<smt::GuiCallSite> crowd(smt::cascade_gate_max_sites + 1, local_sites[0]);
        local.modifier_cascade_gate.sites = crowd.data();
        local.modifier_cascade_gate.site_count = crowd.size();
        check(!smt::cascade_gate_routines_match(image, local), "more sites than the gate holds are refused"); ++refused;
        local.modifier_cascade_gate.sites = local_sites.data();
    }
    local.modifier_cascade_gate.site_count = reviewed.site_count;
    local.modifier_cascade_gate.call_length = 0;
    check(!smt::cascade_gate_routines_match(image, local), "a layout without a call length is refused"); ++refused;
    check(smt::cascade_gate_routines_match(image, *&(local.modifier_cascade_gate.call_length = reviewed.call_length, local)), "restored layout is accepted");
    VirtualFree(image, 0, MEM_RELEASE);

    // ---- The engine's routines, relocated ----
    // The rebuild routine: (node). Its two imported calls are the slim lock; its one direct call is the engine's
    // fatal path for a node without a delegate, which the test never reaches.
    relocated::Routine rebuild_space;
    const Extracted& rebuild_code = fixture[1];
    unsigned char* rebuild_entry = rebuild_space.load(rebuild_code.code.data(), rebuild_code.code.size(), rebuild_code.rva, rebuild_code.externals);
    {
        int imports = 0;
        for (const auto& e : rebuild_code.externals)
            if (e.kind == 2) put(rebuild_space.data(e.target), imports++ == 0 ? reinterpret_cast<const void*>(&AcquireSRWLockExclusive)
                                                                              : reinterpret_cast<const void*>(&ReleaseSRWLockExclusive));
        check(imports == 2, "the rebuild routine calls two imports");
    }
    const auto rebuild = reinterpret_cast<void (*)(void*)>(rebuild_entry);
    modifier_table[13] = reinterpret_cast<const void*>(&release_old);

    // The two routines that hold the reviewed sites. Both call the cascade and enqueue routines; their globals are
    // zeroed stand-ins, so the country routine walks no extra list and the relay routine takes its fallback country.
    relocated::Routine country_space, relay_space;
    for (relocated::Routine* space : {&country_space, &relay_space}) {
        space->bind(reviewed.cascade.rva, reinterpret_cast<const void*>(&fake_cascade));
        space->bind(reviewed.enqueue.rva, reinterpret_cast<const void*>(&fake_enqueue));
    }
    const Extracted& country_code = fixture[5];
    const Extracted& relay_code = fixture[6];
    unsigned char* country_entry = country_space.load(country_code.code.data(), country_code.code.size(), country_code.rva, country_code.externals);
    unsigned char* relay_entry = relay_space.load(relay_code.code.data(), relay_code.code.size(), relay_code.rva, relay_code.externals);
    invalidate_country = reinterpret_cast<void (*)(void*)>(country_entry);
    const auto invalidate_relay = reinterpret_cast<void (*)(void*, void*)>(relay_entry);

    // The production configuration, bound to the relocated routines: the image is the rebuild routine's region.
    name_table = rebuild_space.data(0xf0000001);
    empty_name_table = rebuild_space.data(0xf0000002);
    {
        auto* hash = rebuild_space.data(0xf0000003);        // mov eax, [rcx+8] ; ret
        const unsigned char reads_value[] = {0x8b, 0x41, 0x08, 0xc3};
        std::memcpy(hash, reads_value, sizeof reads_value);
        auto* zero = rebuild_space.data(0xf0000004);        // xor eax, eax ; ret
        const unsigned char returns_zero[] = {0x33, 0xc0, 0xc3};
        std::memcpy(zero, returns_zero, sizeof returns_zero);
        put(const_cast<unsigned char*>(static_cast<const unsigned char*>(name_table)) + reviewed.name_hash_slot, hash);
        put(const_cast<unsigned char*>(static_cast<const unsigned char*>(empty_name_table)) + reviewed.name_hash_slot, zero);
        outside_table[reviewed.name_hash_slot / 8] = hash;
    }
    smt::BuildAdapter bound = *build;
    std::vector<smt::GuiCallSite> bound_sites(reviewed.sites, reviewed.sites + reviewed.site_count);
    const auto base = reinterpret_cast<std::uintptr_t>(rebuild_entry);
    bound_sites[0].site = reinterpret_cast<std::uintptr_t>(country_entry) + (reviewed.sites[0].site - country_code.rva) - base;
    bound_sites[1].site = reinterpret_cast<std::uintptr_t>(relay_entry) + (reviewed.sites[1].site - relay_code.rva) - base;
    for (std::size_t i = 2; i < bound_sites.size(); ++i) bound_sites[i].site = 0x7fff0000 + i;  // no such caller in this test
    // A copy of the country routine whose site selects some categories only, registered as a held site. The engine
    // has no such site (the tool proves every site selects all categories); the gate must leave the call alone.
    relocated::Routine masked_space;
    masked_space.bind(reviewed.cascade.rva, reinterpret_cast<const void*>(&fake_cascade));
    masked_space.bind(reviewed.enqueue.rva, reinterpret_cast<const void*>(&fake_enqueue));
    std::vector<unsigned char> masked_code = country_code.code;
    const std::size_t site_offset = reviewed.sites[0].site - country_code.rva;
    std::size_t mask_at = site_offset;
    const unsigned char selects_all[] = {0xba, 0xff, 0xff, 0xff, 0xff};  // mov edx, 0xffffffff
    while (mask_at > 0 && std::memcmp(masked_code.data() + mask_at, selects_all, sizeof selects_all)) --mask_at;
    check(mask_at > 0 && site_offset - mask_at <= 16, "the country routine selects every category just before its site");
    put(masked_code.data() + mask_at + 1, some_categories);
    unsigned char* masked_entry = masked_space.load(masked_code.data(), masked_code.size(), country_code.rva, country_code.externals);
    bound_sites.push_back({reinterpret_cast<std::uintptr_t>(masked_entry) + site_offset - base, reviewed.sites[0].routine});
    bound.modifier_cascade_gate.site_count = bound_sites.size();
    bound.modifier_cascade_gate.sites = bound_sites.data();
    bound.modifier_cascade_gate.rebuild.rva = 0;
    bound.image_size = static_cast<std::uint32_t>(relocated::Routine::code_space + relocated::Routine::thunk_space + relocated::Routine::data_space);
    smt::configure_cascade_gate(rebuild_entry, bound);

    Model country;
    make_node(country, main_node_offset);
    country.entries = {{100000, 3}, {250000, 9}, {7, 12}};
    country.parents = {{100000, 41, 0x10, false}, {50000, 0, 0x4, true}, {100000, 42, 0x10, false}};
    const auto invalidate = [&](Model& model) {
        cascades.clear(); enqueued.clear();
        invalidate_country(model.country);
    };
    const auto full_cascades = [&](const Model& model) {
        return std::count_if(cascades.begin(), cascades.end(), [&](const CascadeCall& c) { return c.node == model.node && c.categories == every_category; });
    };
    const auto masked_cascades = [&](const Model& model) {
        return std::count_if(cascades.begin(), cascades.end(), [&](const CascadeCall& c) { return c.node == model.node && c.categories == some_categories; });
    };
    const auto node_dirty_byte = [&](const Model& model) { return model.node[node_dirty]; };

    // ---- Plain: the engine's own flow ----
    invalidate(country);
    check(full_cascades(country) == 1 && enqueued.size() == 1 && enqueued[0] == get<std::uint32_t>(country.node + node_id) &&
          node_dirty_byte(country) == 1 && country.rebuilds == 0 && children_dirty(country),
          "plain: the invalidation cascades to every child, enqueues the node and leaves it dirty");
    rebuild(country.node);
    check(country.rebuilds == 1 && node_dirty_byte(country) == 0 && built(country) == country.content() && masked_cascades(country) == 1,
          "plain: the engine's rebuild runs the delegate once, clears the dirty byte, and its own masked cascade reaches the engine");
    rebuild(country.node);
    check(country.rebuilds == 1, "plain: a clean node is not rebuilt");
    settle(country);

    // ---- Hooked ----
    check(MH_Initialize() == MH_OK, "MinHook");
    void* target = reinterpret_cast<void*>(&fake_cascade);
    check(MH_CreateHook(target, reinterpret_cast<void*>(&smt::invalidate_children_entry),
                        reinterpret_cast<void**>(&smt::original_invalidate_children)) == MH_OK && MH_EnableHook(target) == MH_OK,
          "production detour on the cascade routine");
    smt::CascadeGateCounts counts = smt::cascade_gate_counts();
    check(counts.held == 0 && counts.dropped == 0 && counts.undecided == 0, "nothing held before the first hooked call");

    invalidate(country);
    counts = smt::cascade_gate_counts();
    check(cascades.empty() && country.rebuilds == 2 && node_dirty_byte(country) == 0 && children_clean(country) && enqueued.size() == 1 &&
          counts.held == 1 && counts.suppressed == 1 && counts.released == 0 && counts.dropped == 1,
          "hooked: unchanged content is rebuilt at once, in another record order, and cascades to no child; the node is still enqueued");

    // One change of each kind of content: each must cascade exactly once, after the rebuild.
    struct Change { const char* what; void (*apply)(Model&); };
    const Change changes[] = {
        {"an entry's value", [](Model& m) { m.entries[1].value += 1; }},
        {"an entry's type", [](Model& m) { m.entries[2].type += 1; }},
        {"an entry added", [](Model& m) { m.entries.push_back({5, 77}); }},
        {"an entry removed", [](Model& m) { m.entries.pop_back(); }},
        {"a parent's multiplier", [](Model& m) { m.parents[0].multiplier += 1; }},
        {"a parent's category", [](Model& m) { m.parents[2].category ^= 0x20; }},
        {"a parent's name", [](Model& m) { m.parents[0].name += 1; }},
        {"a parent's name becoming the empty name", [](Model& m) { m.parents[2].empty_name = true; }},
        {"a parent added", [](Model& m) { m.parents.push_back({100000, 43, 0x8, false}); }},
        {"a parent removed", [](Model& m) { m.parents.pop_back(); }},
        {"two entries exchanging their values", [](Model& m) { std::swap(m.entries[0].value, m.entries[1].value); }},
    };
    std::uint64_t expect_released = 0;
    for (const Change& change : changes) {
        settle(country);
        const int rebuilds = country.rebuilds;
        change.apply(country);
        invalidate(country);
        if (!(cascades.size() == 1 && full_cascades(country) == 1 && country.rebuilds == rebuilds + 1 && node_dirty_byte(country) == 0 &&
              children_dirty(country) && built(country) == country.content() && enqueued.size() == 1)) {
            std::fprintf(stderr, "FAIL: hooked: %s must cascade once after one rebuild\n", change.what);
            return 1;
        }
        ++expect_released;
        settle(country);
        invalidate(country);
        if (!(cascades.empty() && children_clean(country))) {
            std::fprintf(stderr, "FAIL: hooked: the invalidation after %s settled must not cascade\n", change.what);
            return 1;
        }
    }
    counts = smt::cascade_gate_counts();
    check(counts.released == expect_released && counts.held == counts.released + counts.suppressed, "every held invalidation was released or suppressed");

    // Other callers reach the engine, masked or not; so does a rebuild the gate did not start.
    settle(country);
    cascades.clear();
    cascade_entry(country.node, every_category);
    cascade_entry(country.node, some_categories);
    check(cascades.size() == 2 && cascades[0].categories == every_category && cascades[1].categories == some_categories && children_dirty(country),
          "hooked: a call from anywhere else reaches the engine with its arguments");
    settle(country);
    cascades.clear();
    country.node[node_dirty] = 1;
    rebuild(country.node);
    check(masked_cascades(country) == 1, "hooked: the masked cascade of a rebuild the gate did not start reaches the engine");
    {
        settle(country);
        cascades.clear();
        const int before = country.rebuilds;
        reinterpret_cast<void (*)(void*)>(masked_entry)(country.country);
        check(cascades.size() == 1 && cascades[0].node == country.node && cascades[0].categories == some_categories && country.rebuilds == before,
              "hooked: a cascade of some categories from a held site reaches the engine");
        rebuild(country.node);
    }
    const std::uint64_t dropped_before = smt::cascade_gate_counts().dropped;

    // A taken lock: the engine's cascade, no rebuild, the node left dirty for the engine.
    settle(country);
    int rebuilds = country.rebuilds;
    AcquireSRWLockExclusive(reinterpret_cast<SRWLOCK*>(country.node + reviewed.node_lock));
    invalidate(country);
    ReleaseSRWLockExclusive(reinterpret_cast<SRWLOCK*>(country.node + reviewed.node_lock));
    check(full_cascades(country) == 1 && country.rebuilds == rebuilds && node_dirty_byte(country) == 1 && children_dirty(country) &&
          smt::cascade_gate_counts().undecided == 1, "hooked: a taken node lock leaves the engine's cascade and no rebuild");
    rebuild(country.node);
    settle(country);

    // Unreadable content: a negative count, a null array with a count, a name whose table or hash lies outside the image.
    const auto unreadable = [&](const char* what, void (*damage)(Model&), void (*repair)(Model&)) {
        settle(country);
        const int before = country.rebuilds;
        const std::uint64_t undecided = smt::cascade_gate_counts().undecided;
        damage(country);
        invalidate(country);
        const bool passed = full_cascades(country) == 1 && country.rebuilds == before && children_dirty(country) &&
                            smt::cascade_gate_counts().undecided == undecided + 1;
        repair(country);
        if (!passed) { std::fprintf(stderr, "FAIL: hooked: %s must leave the engine's cascade\n", what); std::exit(1); }
        rebuild(country.node);
    };
    unreadable("a negative entry count", [](Model& m) { put(m.node + layout->node_modifier + layout->entry_count, std::int32_t{-1}); },
               [](Model& m) { put(m.node + layout->node_modifier + layout->entry_count, static_cast<std::int32_t>(m.entries.size())); });
    unreadable("a negative parent count", [](Model& m) { put(m.node + layout->node_modifier + layout->parent_count, std::int32_t{-5}); },
               [](Model& m) { put(m.node + layout->node_modifier + layout->parent_count, static_cast<std::int32_t>(m.parents.size())); });
    unreadable("entries without an array", [](Model& m) { put(m.node + layout->node_modifier + layout->entries, static_cast<void*>(nullptr)); },
               [](Model& m) { put(m.node + layout->node_modifier + layout->entries, m.built_entries.data()); });
    unreadable("parents without an array", [](Model& m) { put(m.node + layout->node_modifier + layout->parents, static_cast<void*>(nullptr)); },
               [](Model& m) { put(m.node + layout->node_modifier + layout->parents, m.built_parents.data()); });
    unreadable("a name whose table lies outside the image", [](Model& m) { put(m.built_names[0].get(), static_cast<const void*>(outside_table)); },
               [](Model& m) { put(m.built_names[0].get(), name_table); });
    {
        // A table inside the image whose hash virtual points outside it.
        static unsigned char* stray = nullptr;
        stray = rebuild_space.data(0xf0000005);
        put(stray + reviewed.name_hash_slot, reinterpret_cast<const void*>(&release_old));
        unreadable("a name whose hash virtual lies outside the image", [](Model& m) { put(m.built_names[0].get(), static_cast<const void*>(stray)); },
                   [](Model& m) { put(m.built_names[0].get(), name_table); });
    }
    // Content that can be read before the rebuild and not after it: the gate cannot tell, so the engine's cascade runs.
    settle(country);
    country.leaves_unreadable = true;
    rebuilds = country.rebuilds;
    invalidate(country);
    country.leaves_unreadable = false;
    check(full_cascades(country) == 1 && country.rebuilds == rebuilds + 1 && children_dirty(country),
          "hooked: content that cannot be read after the rebuild cascades");
    country.node[node_dirty] = 1; rebuild(country.node);
    // The content number does not depend on the order a rebuild lists the records in.
    settle(country);
    std::uint64_t content_before = 0, content_after = 0;
    check(smt::cascade_gate_content(country.node, content_before), "the settled node's content is readable");
    country.node[node_dirty] = 1; rebuild(country.node);
    check(smt::cascade_gate_content(country.node, content_after) && content_after == content_before,
          "a rebuild that only reorders the records keeps the content number");

    // A rebuild that invalidates another country through the engine's caller: both are decided, and the outer
    // rebuild's own cascade is still dropped afterwards.
    Model other;
    make_node(other, main_node_offset);
    other.entries = {{1, 1}};
    country.node[node_dirty] = 1; rebuild(country.node);
    other.node[node_dirty] = 1; rebuild(other.node);
    settle(country); settle(other);
    country.nested = &other;
    other.entries[0].value = 2;
    const std::uint64_t dropped_outer = smt::cascade_gate_counts().dropped;
    rebuilds = other.rebuilds;
    invalidate(country);
    country.nested = nullptr;
    check(full_cascades(other) == 1 && full_cascades(country) == 0 && masked_cascades(country) == 0 && masked_cascades(other) == 0 &&
          other.rebuilds == rebuilds + 1 && children_dirty(other) && children_clean(country) &&
          smt::cascade_gate_counts().dropped == dropped_outer + 2,
          "hooked: a rebuild that invalidates another country decides both, and still drops its own cascade");
    check(dropped_before <= dropped_outer, "dropped cascades only grow");

    // The relay site: the engine's relay routine, its fallback country holding the node.
    Model relay;
    make_node(relay, relay_node_offset);
    relay.entries = {{9, 9}, {8, 8}};
    relay.node[node_dirty] = 1; rebuild(relay.node);
    settle(relay);
    static bool (*is_valid)(void*) = [](void*) { return true; };
    static const void* relay_object_table[2] = {nullptr, reinterpret_cast<const void*>(is_valid)};
    put(relay.country, static_cast<const void*>(relay_object_table));
    unsigned char* relay_argument = static_cast<unsigned char*>(std::calloc(1, 0x700));
    check(relay_argument, "relay argument");
    {
        // The relay routine reads its country database (left null) and then the fallback country's global.
        int globals = 0;
        for (const auto& e : relay_code.externals)
            if (e.kind == 2 && globals++ == 1) put(relay_space.data(e.target), relay.country);
        check(globals >= 2, "the relay routine reads its database and fallback globals");
    }
    cascades.clear(); enqueued.clear();
    rebuilds = relay.rebuilds;
    invalidate_relay(nullptr, relay_argument);
    check(cascades.empty() && relay.rebuilds == rebuilds + 1 && children_clean(relay) && enqueued.size() == 1,
          "hooked: the relay site holds an unchanged relay node");
    relay.entries[1].value = 80;
    cascades.clear(); enqueued.clear();
    invalidate_relay(nullptr, relay_argument);
    check(full_cascades(relay) == 1 && cascades.size() == 1 && children_dirty(relay) && built(relay) == relay.content(),
          "hooked: the relay site cascades a changed relay node once");

    // ---- Differential run: random changes over several countries, against an independent comparison ----
    std::mt19937 random(0x5eed);
    std::vector<std::unique_ptr<Model>> galaxy;
    // A name's content is what its hash virtual returns, and the engine's empty name returns zero, so no other name
    // in this run hashes to zero.
    for (int i = 0; i < 6; ++i) {
        galaxy.emplace_back(new Model);
        make_node(*galaxy.back(), main_node_offset);
        for (int e = 0; e < 3 + i; ++e) galaxy.back()->entries.push_back({random() % 1000, random() % 40});
        for (int p = 0; p < i; ++p) galaxy.back()->parents.push_back({random() % 3 * 50000ull, 1 + random() % 9, random() % 4, random() % 4 == 0});
        galaxy.back()->node[node_dirty] = 1; rebuild(galaxy.back()->node);
        settle(*galaxy.back());
    }
    int rounds = 0, cascaded = 0, kept = 0;
    for (; rounds < 30000; ++rounds) {
        Model& m = *galaxy[random() % galaxy.size()];
        const Content before = built(m);
        switch (random() % 9) {
            case 0: if (!m.entries.empty()) m.entries[random() % m.entries.size()].value = random() % 1000; break;
            case 1: if (!m.entries.empty()) m.entries[random() % m.entries.size()].type = random() % 40; break;
            case 2: m.entries.push_back({random() % 1000, random() % 40}); break;
            case 3: if (m.entries.size() > 1) m.entries.erase(m.entries.begin() + random() % m.entries.size()); break;
            case 4: if (!m.parents.empty()) m.parents[random() % m.parents.size()].multiplier = random() % 3 * 50000ull; break;
            case 5: if (!m.parents.empty()) { auto& p = m.parents[random() % m.parents.size()]; p.name = 1 + random() % 9; p.empty_name = random() % 4 == 0; } break;
            case 6: if (!m.parents.empty()) m.parents[random() % m.parents.size()].category = random() % 4; break;
            case 7: std::shuffle(m.entries.begin(), m.entries.end(), random); std::shuffle(m.parents.begin(), m.parents.end(), random); break;
            default: break;  // nothing changed
        }
        const bool changed = m.content() != before;
        const int rebuilt = m.rebuilds;
        invalidate(m);
        const bool ok = m.rebuilds == rebuilt + 1 && m.node[node_dirty] == 0 && built(m) == m.content() && enqueued.size() == 1 &&
                        (changed ? cascades.size() == 1 && full_cascades(m) == 1 && children_dirty(m) : cascades.empty() && children_clean(m));
        if (!ok) {
            std::fprintf(stderr, "FAIL: differential round %d: content %s, %zu cascades\n", rounds, changed ? "changed" : "unchanged", cascades.size());
            return 1;
        }
        changed ? ++cascaded : ++kept;
        settle(m);
    }
    check(cascaded > 5000 && kept > 5000, "the differential run covers both outcomes");
    counts = smt::cascade_gate_counts();
    check(counts.held == counts.released + counts.suppressed, "held invalidations add up after the differential run");

    // ---- Restored ----
    check(MH_DisableHook(target) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    settle(country);
    rebuilds = country.rebuilds;
    invalidate(country);
    check(full_cascades(country) == 1 && country.rebuilds == rebuilds && node_dirty_byte(country) == 1 && children_dirty(country),
          "restored: the invalidation cascades again and rebuilds nothing");
    std::printf("modifier_cascade_gate_test: the engine's rebuild and both site routines on %s; %d differential invalidations "
                "equal an independent comparison (%d cascaded, %d held back); %zu kinds of change each cascade once; "
                "taken lock, 6 unreadable contents, nested rebuild, other callers and restore pass; %d fingerprint refusals\n",
                argv[1], rounds, cascaded, kept, sizeof changes / sizeof changes[0], refused);
    return 0;
}
