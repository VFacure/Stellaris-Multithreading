// Feature colony_monthly_batch: the engine's node rebuild, node clear and colony invalidation routines, and the four
// routines that hold the reviewed call sites (the tail of OnAddPops, OnRemovePops, add-size and move-size to a pop
// group), extracted from the installed executable, run inside a stand-in monthly pass. Plain, every forced refresh
// runs where the engine puts it. With the production hooks installed through MinHook, a pass freezes its colony's
// node, leaves the cached values alone, puts the new pop groups' rebuilds off and holds the flush, then makes each
// once when the pass ends. Every step is compared with an independent model of both behaviours. The colonies, pop
// groups and nodes are test objects laid out as the manifest says; tools/colony_monthly_batch.py checks that layout
// against the instructions. Usage: colony_batch_test.exe <build-id> <colony_monthly_batch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "colony_batch.hpp"
#include "relocated_routine.hpp"
#include "engine_layout.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

// ---- The fixture ----
struct Extracted { std::uint64_t rva; std::vector<unsigned char> code; std::vector<relocated::External> externals; };
constexpr std::size_t named_routines = 7;  // the feature's own routines, in the tool's ROUTINES order
enum Named : std::size_t { monthly_pass, rebuild_routine, cached_values, flush_routine, clear_routine, invalidate_routine, pass_caller };

static std::vector<Extracted> read_fixture(const char* path) {
    FILE* input = std::fopen(path, "rb");
    check(input, "open private fixture");
    char magic[8]; std::uint32_t routines = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTCMB01", 8) && std::fread(&routines, 4, 1, input) == 1 &&
          routines > named_routines && routines <= named_routines + 2 * smt::colony_batch_max_sites, "fixture header");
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

// ---- The test objects the engine code and the hooks read ----
static const smt::ColonyBatchLayout* layout = nullptr;
// Fields the engine's own routines use; the hooks read none of them. They are in the fixture's instructions.
constexpr std::size_t node_type = 0x0, node_id = 0x8, node_calc = 0x48, node_modifier = 0x50, node_dirty = 0x108, node_owner = 0x1c0;
constexpr std::size_t object_validity = 0x8, group_node = 0x18, group_size = 0x200;
constexpr std::size_t colony_handle = 0x10f8, colony_size = 0x1300;
constexpr std::uint32_t every_category = 0xffffffffu;

template <class Value> static void put(unsigned char* at, Value value) { std::memcpy(at, &value, sizeof value); }
template <class Value> static Value get(const unsigned char* at) { Value value; std::memcpy(&value, at, sizeof value); return value; }

struct Thing {  // a colony or a pop group
    int index = 0;
    int parent = -1;  // a pop group's colony; -1 for a colony
    bool cached_changes = false;
    std::unique_ptr<unsigned char[]> block, carrier;
    unsigned char* node = nullptr;
};
static std::deque<Thing> things;
constexpr int colonies = 3, groups_per_colony = 3, first_things = colonies + colonies * groups_per_colony;
static Thing* owner_of(const void* node) { return get<Thing*>(static_cast<const unsigned char*>(node) + node_owner); }

enum class Kind { calc, cached, cascade, enqueue, carrier, modifier_clear, flush, tail };
struct Event {
    Kind kind; int thing;
    bool operator==(const Event& other) const { return kind == other.kind && thing == other.thing; }
};
static std::vector<Event> events;
static std::mutex events_lock;
static void record(Kind kind, int thing) {
    const std::lock_guard<std::mutex> guard(events_lock);
    events.push_back({kind, thing});
}

// ---- The engine routines, relocated ----
static void (*engine_rebuild)(void* node) = nullptr;
static void (*engine_invalidate)(void* colony) = nullptr;
static void (*engine_remove_pops)(void* colony, void* key, std::uint32_t amount) = nullptr;
static void* (*engine_add_size)(void* colony, void* key, std::uint32_t amount, void* extra) = nullptr;
static void* (*engine_move_size)(void* colony, void* key, void* source, std::uint32_t amount, void* extra, std::uint32_t flags) = nullptr;
// The tail of OnAddPops is the end of a larger routine: this enters it with the colony in rdi, the object it ends on
// in r15 and the frame it pops.
static void (*engine_add_pops_tail)(void* colony, void* tail_object, const void* chunk) = nullptr;
static const void* add_pops_chunk = nullptr;

// ---- Stand-ins for what the fixture calls ----
static bool object_valid(void*) { return true; }
static bool object_invalid(void*) { return false; }
static const void* valid_table[2] = {nullptr, reinterpret_cast<const void*>(&object_valid)};
static const void* invalid_table[2] = {nullptr, reinterpret_cast<const void*>(&object_invalid)};
static unsigned char type_object[16] = {};

// The node's rebuild delegate. A pop group's node is built from its colony's, so it refreshes that one first, through
// the engine's rebuild entry.
static std::uint64_t calc(void*, void* node) {
    Thing* thing = owner_of(node);
    if (thing->parent >= 0) engine_rebuild(things[static_cast<std::size_t>(thing->parent)].node);
    record(Kind::calc, thing->index);
    return 0;
}
static void modifier_reset(void*, void*) {}
static const void* delegate_table[3] = {nullptr, nullptr, reinterpret_cast<const void*>(&calc)};
static const void* delegate_object[1] = {delegate_table};
static const void* modifier_table[14] = {};

static void fake_cascade(void* node, std::uint32_t categories) {
    check(categories == every_category, "the engine's invalidation selects every category");
    record(Kind::cascade, owner_of(node)->index);
}
static void fake_enqueue(void*, std::uint32_t id, std::uint32_t) { record(Kind::enqueue, static_cast<int>(id)); }
static void fake_modifier_clear(void* modifier) { record(Kind::modifier_clear, owner_of(static_cast<unsigned char*>(modifier) - node_modifier)->index); }
static void* resolve_carrier(void* handle) { return handle; }
static bool carrier_no(void*) { return false; }
static void* carrier_id(void* carrier, void*) { return static_cast<unsigned char*>(carrier) + 0x10; }
static void carrier_invalidate(void* carrier) { record(Kind::carrier, get<Thing*>(static_cast<unsigned char*>(carrier) + 8)->index); }
static void carrier_tail(void* carrier, bool) { record(Kind::tail, get<Thing*>(static_cast<unsigned char*>(carrier) + 8)->index); }
static const void* carrier_table[111] = {};
static std::uint32_t colony_number(void*) { return 7; }
static unsigned char fallback_object[0x40] = {};

static void* find_result = nullptr;
static void* create_result = nullptr;
static void* find_group(void*, void*) { return find_result; }
static void* create_group(void*, void*) { return create_result; }
static void group_work(void*, void*, void*, void*) {}
static unsigned char null_group[group_size] = {};

static volatile std::uint64_t pass_answer = 0x77;
static unsigned char manager_object[16] = {};
// The cached-values routine: called by the engine's site routines through its entry, where the hook sits.
__attribute__((noinline)) static std::uint64_t fake_cached(void* colony, void* modifier) {
    check(modifier == static_cast<unsigned char*>(colony) + layout->colony_modifier, "the cached values are computed from the colony's modifier");
    Thing* thing = owner_of(static_cast<unsigned char*>(colony) + layout->colony_node);
    record(Kind::cached, thing->index);
    asm volatile("");
    return thing->cached_changes ? 1 : 0;
}
__attribute__((noinline)) static void fake_flush(void* manager) {
    check(manager == manager_object, "the flush gets the manager");
    record(Kind::flush, -1);
    asm volatile("");
}
// Called through volatile pointers so that each call goes to the routine's entry, where the hook sits.
static const smt::ModifierFlush volatile flush_entry = &fake_flush;
static const smt::ColonyCachedValues volatile cached_entry = &fake_cached;

// ---- A pass: the steps the stand-in monthly pass runs, on the engine's routines ----
enum class Op { read, invalidate, add_pops, remove_pops, add_new, add_existing, move_new, move_existing, flush, nested_pass,
                set_clear, cached_changes, dirty, other_thread, cached_direct, add_guarded, free_guarded };
struct Step { Op op; int a; int b; };
struct Script { std::vector<Step> steps; std::vector<Step> nested; };
static unsigned char pass_token_a, pass_token_b;

// I11: a pop group the pass creates and the engine then frees, on a page of its own. Freeing it takes all access away
// from the page, so any later touch of the group's node faults, and the handler fails the test with the reason.
constexpr std::size_t guarded_bytes = 0x1000;
static unsigned char* guarded_page = nullptr;
static LONG WINAPI freed_group_touched(EXCEPTION_POINTERS* exception) {
    const EXCEPTION_RECORD& record = *exception->ExceptionRecord;
    const auto* page = guarded_page;
    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && page && record.NumberParameters >= 2) {
        const auto address = static_cast<std::uintptr_t>(record.ExceptionInformation[1]);
        const auto first = reinterpret_cast<std::uintptr_t>(page);
        if (address >= first && address < first + guarded_bytes) {
            std::fprintf(stderr, "FAIL: a pop group freed inside the pass had its node touched after it was freed (I11)\n");
            std::fflush(stderr);
            ExitProcess(1);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static Thing& new_thing(int parent) {
    things.emplace_back();
    Thing& thing = things.back();
    thing.index = static_cast<int>(things.size()) - 1;
    thing.parent = parent;
    if (parent < 0) {
        thing.block.reset(new unsigned char[colony_size]());
        thing.carrier.reset(new unsigned char[0x40]());
        thing.node = thing.block.get() + layout->colony_node;
        put(thing.carrier.get(), static_cast<const void*>(carrier_table));
        put(thing.carrier.get() + 8, &thing);
        put(thing.block.get() + colony_handle, thing.carrier.get());
    } else {
        thing.block.reset(new unsigned char[group_size]());
        thing.node = thing.block.get() + group_node;
    }
    put(thing.block.get() + object_validity, static_cast<const void*>(valid_table));
    put(thing.node + node_type, static_cast<const void*>(type_object));
    put(thing.node + node_id, static_cast<std::uint32_t>(thing.index));
    put(thing.node + node_calc, static_cast<const void*>(delegate_object));
    put(thing.node + node_modifier, static_cast<const void*>(modifier_table));
    put(thing.node + node_owner, &thing);
    return thing;
}
static void reset_world() {
    things.clear();
    for (int i = 0; i < colonies; ++i) new_thing(-1);
    for (int i = 0; i < colonies * groups_per_colony; ++i) new_thing(i / groups_per_colony);
}
static Thing& at(int index) { return things[static_cast<std::size_t>(index)]; }
static void set_flag(Thing& colony, bool set) {
    auto flags = get<std::uint32_t>(colony.block.get() + layout->colony_flags);
    const std::uint32_t bit = 1u << layout->clear_node_bit;
    put(colony.block.get() + layout->colony_flags, set ? flags | bit : flags & ~bit);
}
static bool flag_of(const Thing& colony) { return (get<std::uint32_t>(colony.block.get() + layout->colony_flags) >> layout->clear_node_bit) & 1; }

static std::uint64_t run_pass(int colony, const Script& script);
static void run_steps(const std::vector<Step>& steps, const Script& script);
static void run_step(const Step& step, const Script& script) {
    unsigned char key[16] = {};
    switch (step.op) {
        case Op::read: engine_rebuild(at(step.a).node); break;
        case Op::invalidate: engine_invalidate(at(step.a).block.get()); break;
        case Op::add_pops: engine_add_pops_tail(at(step.a).block.get(), at(step.a).carrier.get(), add_pops_chunk); break;
        case Op::remove_pops: engine_remove_pops(at(step.a).block.get(), key, 1); break;
        case Op::add_new: {
            Thing& created = new_thing(step.a);
            created.node[node_dirty] = 1;
            find_result = null_group; create_result = created.block.get();
            check(engine_add_size(at(step.a).block.get(), key, 1, key) == created.block.get(), "add-size returns the group it created");
            break;
        }
        case Op::add_existing:
            find_result = at(step.b).block.get(); create_result = nullptr;
            check(engine_add_size(at(step.a).block.get(), key, 1, key) == at(step.b).block.get(), "add-size returns the group it found");
            break;
        case Op::move_new: {
            Thing& created = new_thing(step.a);
            created.node[node_dirty] = 1;
            find_result = null_group; create_result = created.block.get();
            check(engine_move_size(at(step.a).block.get(), key, at(step.b).block.get(), 1, key, 0) == created.block.get(),
                  "move-size returns the group it created");
            break;
        }
        case Op::move_existing:
            find_result = at(step.b).block.get(); create_result = nullptr;
            engine_move_size(at(step.a).block.get(), key, at(step.b).block.get(), 1, key, 0);
            break;
        case Op::flush: flush_entry(manager_object); break;
        case Op::nested_pass: {
            Script inner;
            inner.steps = script.nested;
            run_pass(step.a, inner);
            break;
        }
        case Op::set_clear: set_flag(at(step.a), step.b != 0); break;
        case Op::cached_changes: at(step.a).cached_changes = step.b != 0; break;
        case Op::dirty: at(step.a).node[node_dirty] = 1; break;
        // The cached values asked for by a caller that is not one of the reviewed sites.
        case Op::cached_direct: cached_entry(at(step.a).block.get(), at(step.a).block.get() + layout->colony_modifier); break;
        case Op::add_guarded: {
            // add-size creating a group, as Op::add_new, but the group lives on its own page.
            Thing& created = new_thing(step.a);
            check(!guarded_page, "one guarded pop group at a time");
            guarded_page = static_cast<unsigned char*>(VirtualAlloc(nullptr, guarded_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
            check(guarded_page, "the guarded group's page");
            std::memcpy(guarded_page, created.block.get(), group_size);
            created.node = guarded_page + group_node;
            created.node[node_dirty] = 1;
            find_result = null_group; create_result = guarded_page;
            check(engine_add_size(at(step.a).block.get(), key, 1, key) == guarded_page, "add-size returns the guarded group it created");
            break;
        }
        case Op::free_guarded: {
            DWORD old = 0;
            check(guarded_page && VirtualProtect(guarded_page, guarded_bytes, PAGE_NOACCESS, &old), "the engine frees the guarded group");
            break;
        }
        case Op::other_thread: {
            std::thread other([&] {
                unsigned char other_key[16] = {};
                engine_remove_pops(at(step.a).block.get(), other_key, 1);
                flush_entry(manager_object);
                engine_rebuild(at(step.a).node);
            });
            other.join();
            break;
        }
    }
}
static void run_steps(const std::vector<Step>& steps, const Script& script) {
    for (const Step& step : steps) run_step(step, script);
}
__attribute__((noinline)) static std::uint64_t fake_pass(void* colony, void* script, void* randoms, void* unused) {
    check(randoms == &pass_token_a && unused == &pass_token_b, "the pass gets its arguments");
    check(owner_of(static_cast<unsigned char*>(colony) + layout->colony_node)->parent < 0, "the pass gets a colony");
    const auto* steps = static_cast<const Script*>(script);
    run_steps(steps->steps, *steps);
    asm volatile("");
    return pass_answer;
}
static const smt::ColonyMonthlyPass volatile pass_entry = &fake_pass;
static std::uint64_t run_pass(int colony, const Script& script) {
    return pass_entry(at(colony).block.get(), const_cast<Script*>(&script), &pass_token_a, &pass_token_b);
}

// ---- The model: what the engine does, and what it does behind the hooks, written without the code under test ----
struct Model {
    bool hooked = false;
    std::vector<char> dirty, clear, changes;
    std::vector<int> parent;
    int frozen = -1;
    bool owed = false;
    std::vector<Event> out;
    smt::ColonyBatchCounts counts{};

    void capture() {
        dirty.clear(); parent.clear(); clear.clear(); changes.clear();
        for (const Thing& thing : things) {
            dirty.push_back(thing.node[node_dirty] != 0);
            parent.push_back(thing.parent);
            clear.push_back(thing.parent < 0 && flag_of(thing));
            changes.push_back(thing.cached_changes);
        }
    }
    void engine_rebuild_of(int thing) {
        if (!dirty[static_cast<std::size_t>(thing)]) return;
        dirty[static_cast<std::size_t>(thing)] = 0;
        if (parent[static_cast<std::size_t>(thing)] >= 0) rebuild(parent[static_cast<std::size_t>(thing)]);
        out.push_back({Kind::calc, thing});
    }
    // Hooked, only the frozen colony node's rebuild is dropped; every other node, a pop group's included, is rebuilt
    // where the engine asks for it (I11: a rebuild put off to the end of the pass could name a freed node).
    void rebuild(int thing) {
        if (hooked && frozen >= 0 && thing == frozen) { owed = true; ++counts.frozen_rebuilds; return; }
        engine_rebuild_of(thing);
    }
    void invalidate(int colony) {
        dirty[static_cast<std::size_t>(colony)] = 1;
        out.push_back({Kind::cascade, colony}); out.push_back({Kind::enqueue, colony}); out.push_back({Kind::carrier, colony});
    }
    void clear_node(int colony) {
        out.push_back({Kind::modifier_clear, colony});
        dirty[static_cast<std::size_t>(colony)] = 1;
        out.push_back({Kind::cascade, colony}); out.push_back({Kind::enqueue, colony});
    }
    void forced_refresh(int colony) {
        if (clear[static_cast<std::size_t>(colony)]) clear_node(colony); else rebuild(colony);
        if (hooked && frozen == colony) { owed = true; ++counts.cached_skipped; return; }
        out.push_back({Kind::cached, colony});
        if (changes[static_cast<std::size_t>(colony)]) invalidate(colony);
    }
    int created(int colony) {
        dirty.push_back(1); parent.push_back(colony); clear.push_back(0); changes.push_back(0);
        return static_cast<int>(dirty.size()) - 1;
    }
    void flush() {
        if (hooked && frozen >= 0) { ++counts.flushes_held; return; }
        out.push_back({Kind::flush, -1});
    }
    void step(const Step& s, const Script& script) {
        switch (s.op) {
            case Op::read: rebuild(s.a); break;
            case Op::invalidate: invalidate(s.a); break;
            case Op::add_pops: forced_refresh(s.a); out.push_back({Kind::tail, s.a}); break;
            case Op::remove_pops: forced_refresh(s.a); break;
            case Op::add_new: rebuild(created(s.a)); break;
            case Op::add_existing: case Op::move_existing: break;
            case Op::move_new: { const int group = created(s.a); rebuild(s.b); rebuild(group); break; }
            case Op::flush: flush(); break;
            case Op::nested_pass: { Script inner; inner.steps = script.nested; pass(s.a, inner); break; }
            case Op::set_clear: clear[static_cast<std::size_t>(s.a)] = s.b != 0; break;
            case Op::cached_changes: changes[static_cast<std::size_t>(s.a)] = s.b != 0; break;
            case Op::dirty: dirty[static_cast<std::size_t>(s.a)] = 1; break;
            case Op::cached_direct: out.push_back({Kind::cached, s.a}); break;
            case Op::add_guarded: case Op::free_guarded: check(false, "the model never runs the guarded steps"); break;
            case Op::other_thread: {  // another thread has no pass: everything it does is the engine's
                const int running = frozen;
                frozen = -1;
                forced_refresh(s.a); flush(); rebuild(s.a);
                frozen = running;
                break;
            }
        }
    }
    void steps(const std::vector<Step>& list, const Script& script) { for (const Step& s : list) step(s, script); }
    void pass(int colony, const Script& script) {
        if (!hooked || frozen >= 0) { steps(script.steps, script); return; }
        engine_rebuild_of(colony);
        frozen = colony; owed = false;
        ++counts.passes;
        steps(script.steps, script);
        frozen = -1;
        if (owed) {
            if (clear[static_cast<std::size_t>(colony)]) clear_node(colony); else engine_rebuild_of(colony);
            out.push_back({Kind::cached, colony});
            invalidate(colony);
            ++counts.refreshed;
        }
    }
};

static const char* kind_name(Kind kind) {
    switch (kind) {
        case Kind::calc: return "rebuild"; case Kind::cached: return "cached"; case Kind::cascade: return "cascade";
        case Kind::enqueue: return "enqueue"; case Kind::carrier: return "carrier"; case Kind::modifier_clear: return "clear";
        case Kind::flush: return "flush"; default: return "tail";
    }
}
static bool same_events(const std::vector<Event>& expected, const char* what) {
    if (events == expected) return true;
    std::fprintf(stderr, "FAIL: %s\n  expected:", what);
    for (const Event& e : expected) std::fprintf(stderr, " %s(%d)", kind_name(e.kind), e.thing);
    std::fprintf(stderr, "\n  found:   ");
    for (const Event& e : events) std::fprintf(stderr, " %s(%d)", kind_name(e.kind), e.thing);
    std::fprintf(stderr, "\n");
    return false;
}
static bool same_dirty(const Model& model) {
    if (model.dirty.size() != things.size()) return false;
    for (std::size_t i = 0; i < things.size(); ++i)
        if ((things[i].node[node_dirty] != 0) != (model.dirty[i] != 0)) return false;
    return true;
}
static smt::ColonyBatchCounts tally;  // what the model says the hooks did, summed over every pass run hooked
static void add(smt::ColonyBatchCounts& sum, const smt::ColonyBatchCounts& part) {
    sum.passes += part.passes; sum.refreshed += part.refreshed; sum.frozen_rebuilds += part.frozen_rebuilds;
    sum.cached_skipped += part.cached_skipped; sum.flushes_held += part.flushes_held;
}
// Runs `before` outside a pass and `script` as a pass of `colony`, and compares every event and dirty byte with the model.
static bool agrees(bool hooked, const std::vector<Step>& before, int colony, const Script& script, const char* what) {
    Model model;
    model.hooked = hooked;
    model.capture();
    events.clear();
    run_steps(before, script);
    model.steps(before, script);
    const std::uint64_t answer = run_pass(colony, script);
    model.pass(colony, script);
    add(tally, model.counts);
    if (answer != pass_answer) { std::fprintf(stderr, "FAIL: %s: the pass's return value is lost\n", what); return false; }
    if (!same_events(model.out, what)) return false;
    if (!same_dirty(model)) { std::fprintf(stderr, "FAIL: %s: a node's dirty byte differs from the model\n", what); return false; }
    return true;
}
static std::size_t count_of(Kind kind) {
    std::size_t n = 0;
    for (const Event& e : events) n += e.kind == kind;
    return n;
}

static Script random_script(std::mt19937& random) {
    const auto colony = [&] { return static_cast<int>(random() % colonies); };
    const auto group = [&] { return colonies + static_cast<int>(random() % (colonies * groups_per_colony)); };
    const auto any = [&] { return static_cast<int>(random() % first_things); };
    const auto step = [&](bool nesting) -> Step {
        switch (random() % (nesting ? 40 : 38)) {
            case 0: case 1: case 2: case 3: case 4: return {Op::read, any(), 0};
            case 5: case 6: case 7: case 8: return {Op::invalidate, colony(), 0};
            case 9: case 10: case 11: case 12: case 13: return {Op::add_pops, colony(), 0};
            case 14: case 15: case 16: case 17: case 18: return {Op::remove_pops, colony(), 0};
            case 19: case 20: case 21: return {Op::add_new, colony(), 0};
            case 22: return {Op::add_existing, colony(), group()};
            case 23: case 24: case 25: return {Op::move_new, colony(), group()};
            case 26: return {Op::move_existing, colony(), group()};
            case 27: case 28: case 29: return {Op::flush, 0, 0};
            case 30: return {Op::set_clear, colony(), static_cast<int>(random() % 4 == 0)};
            case 31: case 32: return {Op::cached_changes, colony(), static_cast<int>(random() % 2)};
            case 33: case 34: case 35: return {Op::dirty, any(), 0};
            case 36: return {Op::cached_direct, colony(), 0};
            case 37: return random() % 12 == 0 ? Step{Op::other_thread, colony(), 0} : Step{Op::read, any(), 0};
            default: return {Op::nested_pass, colony(), 0};
        }
    };
    Script script;
    for (std::size_t n = 1 + random() % 10; n; --n) script.steps.push_back(step(true));
    for (std::size_t n = random() % 5; n; --n) script.nested.push_back(step(false));
    return script;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::colony_monthly_batch), "named build offers the colony monthly batch");
    const smt::ColonyBatchLayout& reviewed = build->colony_monthly_batch;
    layout = &reviewed;
    const std::vector<Extracted> fixture = read_fixture(argv[2]);
    const smt::Routine* named[named_routines] = {&reviewed.monthly_pass, &reviewed.rebuild, &reviewed.cached_values, &reviewed.flush,
                                                  &reviewed.clear, &reviewed.invalidate, &reviewed.pass_caller};
    for (std::size_t i = 0; i < named_routines; ++i)
        check(fixture[i].rva == named[i]->rva && smt::routine_matches(*named[i], fixture[i].code.data(), fixture[i].code.size()),
              "each named fixture routine is the build's");
    const auto extracted = [&](const smt::Routine& routine) -> const Extracted& {
        for (std::size_t i = named_routines; i < fixture.size(); ++i)
            if (fixture[i].rva == routine.rva) {
                check(smt::routine_matches(routine, fixture[i].code.data(), fixture[i].code.size()), "each site routine is the build's");
                return fixture[i];
            }
        check(false, "the fixture holds every site's routine");
        std::abort();
    };
    check(reviewed.cached_site_count == 2 && reviewed.group_site_count == 3, "two cached-value sites and three pop group sites");
    const Extracted& add_pops_code = extracted(reviewed.cached_sites[0].routine);
    const Extracted& remove_pops_code = extracted(reviewed.cached_sites[1].routine);
    const Extracted& add_size_code = extracted(reviewed.group_sites[0].routine);
    const Extracted& move_size_code = extracted(reviewed.group_sites[1].routine);
    check(reviewed.group_sites[2].routine.rva == reviewed.group_sites[1].routine.rva, "move-size holds two pop group sites");
    check(reviewed.colony_modifier == reviewed.colony_node + node_modifier, "the colony's modifier is its node's");

    // ---- Fingerprints through the production check: every routine at its own offset in a fake image ----
    int refused = 0;
    {
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(image, "image");
        smt::BuildAdapter local = *build;
        smt::ColonyBatchLayout& placed = local.colony_monthly_batch;
        std::vector<smt::GuiCallSite> cached(reviewed.cached_sites, reviewed.cached_sites + reviewed.cached_site_count);
        std::vector<smt::GuiCallSite> group(reviewed.group_sites, reviewed.group_sites + reviewed.group_site_count);
        smt::Routine* local_named[named_routines] = {&placed.monthly_pass, &placed.rebuild, &placed.cached_values, &placed.flush,
                                                      &placed.clear, &placed.invalidate, &placed.pass_caller};
        std::vector<std::size_t> offsets;
        std::size_t next = 0x100;
        for (std::size_t i = 0; i < fixture.size(); ++i) {
            std::memcpy(image + next, fixture[i].code.data(), fixture[i].code.size());
            if (i < named_routines) local_named[i]->rva = next;
            for (auto& site : cached) if (site.routine.rva == fixture[i].rva && i >= named_routines) site.routine.rva = next;
            for (auto& site : group) if (site.routine.rva == fixture[i].rva && i >= named_routines) site.routine.rva = next;
            offsets.push_back(next);
            next += (fixture[i].code.size() + 0xff) & ~static_cast<std::size_t>(0xff);
        }
        placed.cached_sites = cached.data();
        placed.group_sites = group.data();
        check(smt::colony_batch_routines_match(image, local), "every reviewed routine is accepted");
        for (std::size_t i = 0; i < fixture.size(); ++i) {
            image[offsets[i] + fixture[i].code.size() / 2] ^= 0x01;
            check(!smt::colony_batch_routines_match(image, local), "a changed routine is refused");
            image[offsets[i] + fixture[i].code.size() / 2] ^= 0x01;
            ++refused;
        }
        check(smt::colony_batch_routines_match(image, local), "the restored image is accepted again");
        smt::BuildAdapter broken = local;
        broken.colony_monthly_batch.call_length = 0;
        check(!smt::colony_batch_routines_match(image, broken), "a build without a call length is refused"); ++refused;
        broken = local; broken.colony_monthly_batch.cached_site_count = 0;
        check(!smt::colony_batch_routines_match(image, broken), "a build without cached-value sites is refused"); ++refused;
        broken = local; broken.colony_monthly_batch.group_site_count = 0;
        check(!smt::colony_batch_routines_match(image, broken), "a build without pop group sites is refused"); ++refused;
        // One site more than the hooks hold, every one of them valid: only the count can refuse it.
        std::vector<smt::GuiCallSite> crowd(smt::colony_batch_max_sites + 1, group[0]);
        broken = local; broken.colony_monthly_batch.group_sites = crowd.data(); broken.colony_monthly_batch.group_site_count = crowd.size();
        check(!smt::colony_batch_routines_match(image, broken), "more sites than the hooks hold are refused"); ++refused;
        broken.colony_monthly_batch.group_site_count = smt::colony_batch_max_sites;
        check(smt::colony_batch_routines_match(image, broken), "as many sites as the hooks hold are accepted");
        VirtualFree(image, 0, MEM_RELEASE);
    }

    // ---- The engine routines, each in its own space ----
    modifier_table[0x68 / 8] = reinterpret_cast<const void*>(&modifier_reset);
    carrier_table[0x20 / 8] = reinterpret_cast<const void*>(&carrier_no);
    carrier_table[0x58 / 8] = reinterpret_cast<const void*>(&carrier_id);
    carrier_table[object_slot(0x368) / 8] = reinterpret_cast<const void*>(&carrier_tail);
    carrier_table[object_slot(0x370) / 8] = reinterpret_cast<const void*>(&carrier_invalidate);
    put(null_group + object_validity, static_cast<const void*>(invalid_table));
    put(fallback_object + 0x18, static_cast<const void*>(invalid_table));

    relocated::Routine rebuild_space, clear_space, invalidate_space, add_pops_space, remove_pops_space, add_size_space, move_size_space;
    {
        // The rebuild routine's two imports: the slim lock, taken and released.
        const auto imports = [&](std::uint32_t kind_rip) {
            std::vector<std::uint64_t> targets;
            for (const auto& e : fixture[rebuild_routine].externals) if (e.kind == kind_rip) targets.push_back(e.target);
            return targets;
        }(2);
        check(imports.size() == 2, "the rebuild routine reads two imports");
        put(rebuild_space.data(imports[0]), reinterpret_cast<const void*>(&AcquireSRWLockExclusive));
        put(rebuild_space.data(imports[1]), reinterpret_cast<const void*>(&ReleaseSRWLockExclusive));
    }
    const auto load = [](relocated::Routine& space, const Extracted& code) {
        return space.load(code.code.data(), code.code.size(), code.rva, code.externals);
    };
    unsigned char* rebuild_entry = load(rebuild_space, fixture[rebuild_routine]);
    engine_rebuild = reinterpret_cast<void (*)(void*)>(rebuild_entry);
    // What the routines call, by the address the build's own manifest gives each. The cascade, the enqueue and the
    // other colony routines are named by the fixture's externals: every one not bound here fails the test when called.
    const auto external = [&](const Extracted& code, std::uint32_t offset) {
        for (const auto& e : code.externals) if (e.offset == offset) return e.target;
        check(false, "a fixture external the test expects"); return std::uint64_t{0};
    };
    const std::uint64_t cascade_target = external(fixture[clear_routine], 0x2b), enqueue_target = external(fixture[clear_routine], 0x46),
                        modifier_clear_target = external(fixture[clear_routine], 0xd), carrier_target = external(fixture[invalidate_routine], 0x4f);
    check(external(fixture[invalidate_routine], 0x2d) == cascade_target && external(fixture[invalidate_routine], 0x43) == enqueue_target,
          "the clear and invalidate routines call one cascade and one enqueue routine");
    for (relocated::Routine* space : {&clear_space, &invalidate_space}) {
        space->bind(cascade_target, reinterpret_cast<const void*>(&fake_cascade));
        space->bind(enqueue_target, reinterpret_cast<const void*>(&fake_enqueue));
        space->bind(modifier_clear_target, reinterpret_cast<const void*>(&fake_modifier_clear));
        space->bind(carrier_target, reinterpret_cast<const void*>(&resolve_carrier));
    }
    unsigned char* clear_entry = load(clear_space, fixture[clear_routine]);
    unsigned char* invalidate_entry = load(invalidate_space, fixture[invalidate_routine]);
    engine_invalidate = reinterpret_cast<void (*)(void*)>(invalidate_entry);
    for (relocated::Routine* space : {&add_pops_space, &remove_pops_space, &add_size_space, &move_size_space}) {
        space->bind(reviewed.rebuild.rva, rebuild_entry);
        space->bind(reviewed.clear.rva, clear_entry);
        space->bind(reviewed.invalidate.rva, invalidate_entry);
        space->bind(reviewed.cached_values.rva, reinterpret_cast<const void*>(&fake_cached));
    }
    remove_pops_space.bind(external(remove_pops_code, 0x68), reinterpret_cast<const void*>(&colony_number));
    remove_pops_space.bind(external(remove_pops_code, 0x7a), reinterpret_cast<const void*>(&resolve_carrier));
    remove_pops_space.bind(external(remove_pops_code, 0x85), reinterpret_cast<const void*>(&colony_number));
    put(remove_pops_space.data(external(remove_pops_code, 0x17b)), static_cast<const void*>(fallback_object));
    for (relocated::Routine* space : {&add_size_space, &move_size_space}) {
        const Extracted& code = space == &add_size_space ? add_size_code : move_size_code;
        space->bind(external(code, 0x26), reinterpret_cast<const void*>(&find_group));
        space->bind(external(code, space == &add_size_space ? 0x53 : 0x6c), reinterpret_cast<const void*>(&create_group));
        for (const std::uint32_t offset : space == &add_size_space ? std::vector<std::uint32_t>{0x46} : std::vector<std::uint32_t>{0x4c, 0x5f})
            space->bind(external(code, offset), reinterpret_cast<const void*>(&group_work));
    }
    unsigned char* add_pops_entry = load(add_pops_space, add_pops_code);
    unsigned char* remove_pops_entry = load(remove_pops_space, remove_pops_code);
    unsigned char* add_size_entry = load(add_size_space, add_size_code);
    unsigned char* move_size_entry = load(move_size_space, move_size_code);
    add_pops_chunk = add_pops_entry;
    engine_remove_pops = reinterpret_cast<void (*)(void*, void*, std::uint32_t)>(remove_pops_entry);
    engine_add_size = reinterpret_cast<void* (*)(void*, void*, std::uint32_t, void*)>(add_size_entry);
    engine_move_size = reinterpret_cast<void* (*)(void*, void*, void*, std::uint32_t, void*, std::uint32_t)>(move_size_entry);
    {
        // push rdi ; push r15 ; sub rsp, 0x38 ; mov rdi, rcx ; mov r15, rdx ; jmp r8. The chunk pops that frame.
        const unsigned char enter[] = {0x57, 0x41, 0x57, 0x48, 0x83, 0xec, 0x38, 0x48, 0x89, 0xcf, 0x49, 0x89, 0xd7, 0x41, 0xff, 0xe0};
        auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        check(code, "entry code");
        std::memcpy(code, enter, sizeof enter);
        const unsigned char leaves[] = {0x48, 0x83, 0xc4, 0x38, 0x41, 0x5f, 0x5f};  // add rsp, 0x38 ; pop r15 ; pop rdi
        bool pops = false;
        for (std::size_t i = 0; i + sizeof leaves <= add_pops_code.code.size(); ++i)
            pops |= !std::memcmp(add_pops_code.code.data() + i, leaves, sizeof leaves);
        check(pops, "the OnAddPops tail pops the frame the test enters it with");
        engine_add_pops_tail = reinterpret_cast<void (*)(void*, void*, const void*)>(code);
    }

    // ---- The hooks' view of the image: every address relative to the rebuild routine's entry ----
    smt::ColonyBatchLayout bound = reviewed;
    const auto base = reinterpret_cast<std::uintptr_t>(rebuild_entry);
    const auto site_in = [&](const unsigned char* entry, const Extracted& code, const smt::GuiCallSite& site) {
        return smt::GuiCallSite{reinterpret_cast<std::uintptr_t>(entry) + (site.site - code.rva) - base, site.routine};
    };
    const smt::GuiCallSite bound_cached[] = {site_in(add_pops_entry, add_pops_code, reviewed.cached_sites[0]),
                                             site_in(remove_pops_entry, remove_pops_code, reviewed.cached_sites[1])};
    const smt::GuiCallSite bound_group[] = {site_in(add_size_entry, add_size_code, reviewed.group_sites[0]),
                                            site_in(move_size_entry, move_size_code, reviewed.group_sites[1]),
                                            site_in(move_size_entry, move_size_code, reviewed.group_sites[2])};
    bound.cached_sites = bound_cached;
    bound.group_sites = bound_group;
    bound.clear.rva = reinterpret_cast<std::uintptr_t>(clear_entry) - base;
    bound.invalidate.rva = reinterpret_cast<std::uintptr_t>(invalidate_entry) - base;
    smt::configure_colony_batch(rebuild_entry, bound);

    // ---- Plain: the engine's own flow, and the model of it ----
    const Script anchor{{{Op::read, 0, 0}, {Op::invalidate, 0, 0}, {Op::add_pops, 0, 0}, {Op::add_new, 0, 0}, {Op::flush, 0, 0},
                         {Op::read, colonies, 0}}, {}};
    const int made = first_things;  // the index of the first pop group a pass creates in a fresh world
    const auto anchor_world = [] {
        reset_world();
        at(0).node[node_dirty] = 1;
        at(colonies).node[node_dirty] = 1;
        events.clear();
    };
    anchor_world();
    check(run_pass(0, anchor) == pass_answer, "plain: the pass returns its value");
    check(same_events({{Kind::calc, 0}, {Kind::cascade, 0}, {Kind::enqueue, 0}, {Kind::carrier, 0}, {Kind::calc, 0}, {Kind::cached, 0},
                       {Kind::tail, 0}, {Kind::calc, made}, {Kind::flush, -1}, {Kind::calc, colonies}},
                      "plain: every read rebuilds a dirty node, the forced refresh and the new group's rebuild run in place, the flush runs"),
          "plain anchor");
    check(at(0).node[node_dirty] == 0 && at(made).node[node_dirty] == 0, "plain: the pass leaves the colony's node and the new group's clean");
    std::mt19937 random(20261126);
    reset_world();
    const int rounds = 4000;
    std::size_t plain_flushes = 0;
    for (int round = 0; round < rounds; ++round) {
        if (things.size() > 600) reset_world();
        const Script script = random_script(random);
        const Script before = random_script(random);
        if (!agrees(false, before.nested, static_cast<int>(random() % colonies), script, "plain differential round")) return 1;
        plain_flushes += count_of(Kind::flush);
    }
    check(tally.passes == 0, "the model counts nothing for plain passes");

    // ---- Hooked ----
    check(MH_Initialize() == MH_OK, "MinHook");
    void* const pass_target = reinterpret_cast<void*>(&fake_pass);
    void* const cached_target = reinterpret_cast<void*>(&fake_cached);
    void* const flush_target = reinterpret_cast<void*>(&fake_flush);
    check(MH_CreateHook(rebuild_entry, reinterpret_cast<void*>(&smt::node_rebuild_entry), reinterpret_cast<void**>(&smt::original_node_rebuild)) == MH_OK &&
          MH_CreateHook(cached_target, reinterpret_cast<void*>(&smt::colony_cached_values_entry), reinterpret_cast<void**>(&smt::original_colony_cached_values)) == MH_OK &&
          MH_CreateHook(pass_target, reinterpret_cast<void*>(&smt::colony_monthly_pass_entry), reinterpret_cast<void**>(&smt::original_colony_monthly_pass)) == MH_OK &&
          MH_CreateHook(flush_target, reinterpret_cast<void*>(&smt::modifier_flush_entry), reinterpret_cast<void**>(&smt::original_modifier_flush)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on the pass, the rebuild, the cached values and the flush");
    const smt::ColonyBatchCounts start = smt::colony_batch_counts();
    check(start.passes == 0 && start.frozen_rebuilds == 0 && start.flushes_held == 0, "nothing counted before the first hooked pass");

    anchor_world();
    check(run_pass(0, anchor) == pass_answer, "hooked: the pass returns the engine's value");
    check(same_events({{Kind::calc, 0}, {Kind::cascade, 0}, {Kind::enqueue, 0}, {Kind::carrier, 0}, {Kind::tail, 0}, {Kind::calc, made},
                       {Kind::calc, colonies}, {Kind::calc, 0}, {Kind::cached, 0}, {Kind::cascade, 0}, {Kind::enqueue, 0}, {Kind::carrier, 0}},
                      "hooked: the node is rebuilt once at the start and frozen; the new group is rebuilt in place; the colony, its "
                      "cached values and its invalidation come once at the end; the flush is held"),
          "hooked anchor");
    check(at(0).node[node_dirty] == 1 && at(made).node[node_dirty] == 0, "hooked: the pass leaves the colony invalidated and the new group clean");
    smt::ColonyBatchCounts counts = smt::colony_batch_counts();
    check(counts.passes == 1 && counts.refreshed == 1 && counts.frozen_rebuilds == 4 && counts.cached_skipped == 1 &&
          counts.flushes_held == 1, "hooked: the anchor pass is counted");

    // A pass that drops nothing ends without a refresh: no cached values, no invalidation.
    anchor_world();
    const Script quiet{{{Op::read, colonies + 1, 0}, {Op::invalidate, 1, 0}, {Op::remove_pops, 1, 0}}, {}};
    run_pass(0, quiet);
    check(same_events({{Kind::calc, 0}, {Kind::cascade, 1}, {Kind::enqueue, 1}, {Kind::carrier, 1}, {Kind::calc, 1}, {Kind::cached, 1}},
                      "hooked: another colony's forced refresh runs in place, and a pass that dropped nothing adds nothing at its end"),
          "hooked quiet pass");
    check(smt::colony_batch_counts().refreshed == counts.refreshed, "hooked: a pass that dropped nothing is not counted as refreshed");

    // Many new pop groups: each is rebuilt in place, in the order asked, however many there are.
    anchor_world();
    Script crowded;
    const int new_groups = 70;
    for (int i = 0; i < new_groups; ++i) crowded.steps.push_back({Op::add_new, 0, 0});
    run_pass(0, crowded);
    {
        std::vector<Event> expected{{Kind::calc, 0}};
        for (int i = 0; i < new_groups; ++i) expected.push_back({Kind::calc, made + i});
        // Each group's rebuild asked for the frozen colony node, so the pass ends with the colony's refresh.
        for (const Kind kind : {Kind::cached, Kind::cascade, Kind::enqueue, Kind::carrier}) expected.push_back({kind, 0});
        check(same_events(expected, "hooked: every new group is rebuilt in place, in the order asked"), "hooked crowded pass");
    }

    // I11: a pop group created inside the pass and freed before it ends. Its node is rebuilt in place, while it lives,
    // and nothing touches it after it is freed: the colony's own refresh at the end names only the colony.
    check(AddVectoredExceptionHandler(1, &freed_group_touched) != nullptr, "the freed-group handler");
    anchor_world();
    const Script freed{{{Op::add_guarded, 0, 0}, {Op::free_guarded, 0, 0}, {Op::add_pops, 0, 0}}, {}};
    run_pass(0, freed);
    check(same_events({{Kind::calc, 0}, {Kind::calc, made}, {Kind::tail, 0}, {Kind::cached, 0}, {Kind::cascade, 0}, {Kind::enqueue, 0},
                       {Kind::carrier, 0}},
                      "hooked: a group freed inside the pass was rebuilt in place and never touched again"),
          "hooked freed-group pass");
    {
        DWORD old = 0;
        check(VirtualProtect(guarded_page, guarded_bytes, PAGE_READWRITE, &old) && VirtualFree(guarded_page, 0, MEM_RELEASE),
              "the guarded page returned");
        guarded_page = nullptr;
        anchor_world();
    }

    // A colony whose clear-node flag is set when its pass ends is cleared, not rebuilt.
    anchor_world();
    const Script cleared{{{Op::set_clear, 0, 1}, {Op::dirty, 0, 0}, {Op::add_pops, 0, 0}}, {}};
    run_pass(0, cleared);
    check(same_events({{Kind::calc, 0}, {Kind::modifier_clear, 0}, {Kind::cascade, 0}, {Kind::enqueue, 0}, {Kind::tail, 0},
                       {Kind::modifier_clear, 0}, {Kind::cascade, 0}, {Kind::enqueue, 0}, {Kind::cached, 0}, {Kind::cascade, 0},
                       {Kind::enqueue, 0}, {Kind::carrier, 0}},
                      "hooked: with the flag set the node is cleared in place and again at the end, never rebuilt"),
          "hooked cleared pass");

    // The differential run: the same scripts as plain, each compared with the model of the hooked behaviour.
    random.seed(20261126);
    reset_world();
    tally = {};
    const smt::ColonyBatchCounts before_run = smt::colony_batch_counts();
    std::size_t hooked_flushes = 0;
    for (int round = 0; round < rounds; ++round) {
        if (things.size() > 600) reset_world();
        const Script script = random_script(random);
        const Script before = random_script(random);
        if (!agrees(true, before.nested, static_cast<int>(random() % colonies), script, "hooked differential round")) return 1;
        hooked_flushes += count_of(Kind::flush);
    }
    counts = smt::colony_batch_counts();
    check(counts.passes - before_run.passes == tally.passes && counts.refreshed - before_run.refreshed == tally.refreshed &&
          counts.frozen_rebuilds - before_run.frozen_rebuilds == tally.frozen_rebuilds &&
          counts.cached_skipped - before_run.cached_skipped == tally.cached_skipped &&
          counts.flushes_held - before_run.flushes_held == tally.flushes_held, "the hooks' counters equal the model's");
    check(hooked_flushes + tally.flushes_held == plain_flushes, "every flush the scripts ask for is made or held");
    check(tally.passes >= static_cast<std::uint64_t>(rounds) && tally.refreshed > 1000 && tally.frozen_rebuilds > 1000 &&
          tally.cached_skipped > 1000 && tally.flushes_held > 300, "the differential run covers every hook");

    // ---- Restored ----
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    anchor_world();
    run_pass(0, anchor);
    check(count_of(Kind::flush) == 1 && count_of(Kind::cached) == 1 && events.size() == 10, "restored: the pass runs as the engine's again");
    std::printf("colony_batch_test: the engine's rebuild, clear, invalidate and four site routines on %s; %d passes plain and %d hooked "
                "equal an independent model; hooked, %llu rebuild requests for a frozen node dropped, %llu cached-value computations "
                "put off, %llu of %zu flushes held; every pop group rebuilt in place; a group freed inside the pass is never "
                "touched (I11); clear flag, other colonies, nested passes, another thread and restore pass; %d fingerprint "
                "refusals\n",
                argv[1], rounds, rounds, static_cast<unsigned long long>(tally.frozen_rebuilds),
                static_cast<unsigned long long>(tally.cached_skipped), static_cast<unsigned long long>(tally.flushes_held),
                plain_flushes, refused);
    return 0;
}
