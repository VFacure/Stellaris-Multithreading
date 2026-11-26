// The pulse spread (Feature2::pulse_spread, backlog C7). Usage:
//     pulse_spread_test <build-id> <pulse_spread.bin>
//
// The ten reviewed routines are laid out at their own RVAs in a reserved fake image, so the production checks run on the
// engine's bytes and the three call sites are the engine's own `call` instructions. After those checks the hooked
// routines' entries become jumps to the production hooks (what MinHook makes of them) with recorders behind them, the
// scope routines and the random routine become recorders too, and each site's return address jumps back to the test.
// A tiny driver enters a site with the stack the engine has there, so every hook call below comes from the engine's own
// call instruction and sees the engine's return address.
//
// Over three game years of days, with a galaxy of AI and human countries (ids with a generation byte, some without
// pulse events, one destroyed and one created mid-year), the engine's order is driven: each day every country's daily
// site, on a month's first day every country's monthly site, on a year's first day the yearly site. The recorded fires
// must equal the model: each country with pulse events gets exactly one monthly pulse a month and one yearly pulse a
// year; a human country on the first, an AI country on its own day; each fire the feature makes has the engine's root,
// a fresh random seed, a constructed and destroyed scope and the pulse's own on_action. Multiplayer, a call from any
// other return address, a scope that names no country, and the feature unbound change nothing. Deliberate mutations of
// the layout must each break the model.
#include <windows.h>
#include "build_adapter.hpp"
#include "parallel_guard.hpp"
#include "pulse_spread.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

static void check(bool ok, const char* why) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); } }

namespace {
constexpr std::size_t page = 0x1000;
struct Image {
    unsigned char* base = nullptr;
    explicit Image(std::size_t size) {
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "reserve the fake image");
    }
    unsigned char* commit(std::uintptr_t rva, std::size_t bytes) {
        const std::uintptr_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
        check(VirtualAlloc(base + low, high - low, MEM_COMMIT, PAGE_EXECUTE_READWRITE) == base + low, "commit fake image pages");
        return base + rva;
    }
    template <class T> T& at(std::uintptr_t rva) { return *reinterpret_cast<T*>(base + rva); }
};
Image* image = nullptr;

void jump(unsigned char* at, const void* target) {
    unsigned char code[14] = {0xff, 0x25, 0, 0, 0, 0};
    const auto address = reinterpret_cast<std::uint64_t>(target);
    std::memcpy(code + 6, &address, 8);
    std::memcpy(at, code, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof code);
}

// ---- the driver: enter a site with the engine's stack, come back from its return address -------------------------
// driver(rcx, rdx, r8, r9, extra): push rbx ; sub rsp,30h ; mov rax,[rsp+60h] ; mov [rsp+20h],rax ;
//                                  mov rax,[rip+target] ; jmp rax
// back:                            add rsp,30h ; pop rbx ; ret
// At the site rsp is 16-byte aligned with the fifth argument at [rsp+20h], as in the engine, so the site's own call
// enters the callee exactly as the engine would.
using Driver = std::uintptr_t (*)(void* rcx, void* rdx, void* r8, std::uint64_t r9, void* extra);
Driver driver = nullptr;
unsigned char* driver_back = nullptr;
std::uint64_t* driver_target = nullptr;
void build_driver() {
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, page, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    check(code != nullptr, "allocate the driver");
    const unsigned char enter[] = {0x53, 0x48, 0x83, 0xec, 0x30, 0x48, 0x8b, 0x44, 0x24, 0x60, 0x48, 0x89, 0x44, 0x24, 0x20,
                                   0x48, 0x8b, 0x05, 0, 0, 0, 0, 0xff, 0xe0};
    std::memcpy(code, enter, sizeof enter);
    driver_target = reinterpret_cast<std::uint64_t*>(code + 0x100);
    const std::int32_t rel = static_cast<std::int32_t>(reinterpret_cast<unsigned char*>(driver_target) - (code + 22));
    std::memcpy(code + 18, &rel, 4);
    driver_back = code + 0x40;
    const unsigned char back[] = {0x48, 0x83, 0xc4, 0x30, 0x5b, 0xc3};
    std::memcpy(driver_back, back, sizeof back);
    FlushInstructionCache(GetCurrentProcess(), code, page);
    driver = reinterpret_cast<Driver>(code);
}
std::uintptr_t enter_site(std::uintptr_t site_rva, void* rcx, void* rdx, void* r8, std::uint64_t r9, void* extra) {
    *driver_target = reinterpret_cast<std::uint64_t>(image->base + site_rva);
    return driver(rcx, rdx, r8, r9, extra);
}

// ---- recorders -----------------------------------------------------------------------------------------------------
struct Fire { std::int32_t day; std::uint32_t id; const void* on_action; bool by_feature; std::uint32_t seed; };
std::vector<Fire> fires;
std::int32_t current_day = 0;
bool in_feature_fire = false;
std::uint32_t last_seed = 0, random_draws = 0, random_counter = 0x1234;
int scopes_alive = 0;
std::set<const void*> live_scopes;
const smt::PulseSpreadLayout* L = nullptr;  // the reviewed layout: what the engine does, never mutated
std::string failure;

void fail(const std::string& why) { if (failure.empty()) failure = why; }

std::uint32_t random_recorder(const void* file, std::uint32_t line) {
    if (file != image->base + L->random_file_rva || line != L->random_line) fail("random: the engine's file and line");
    ++random_draws;
    random_counter = random_counter * 1664525u + 1013904223u;
    last_seed = random_counter;
    in_feature_fire = true;
    return random_counter;
}
constexpr std::uint64_t ctor_marker = 0x5c0be5c0be5c0beull;
void* ctor_recorder(void* scope, std::uint32_t seed) {
    if (seed != last_seed) fail("ctor: seeded with the fresh random number");
    auto* s = static_cast<unsigned char*>(scope);
    std::memset(s, 0xcd, L->scope_size);
    std::memcpy(s, &ctor_marker, 8);
    std::memcpy(s + 0x68, &seed, 4);
    live_scopes.insert(scope);
    ++scopes_alive;
    return scope;
}
void dtor_recorder(void* scope) {
    std::uint64_t marker; std::memcpy(&marker, scope, 8);
    if (marker != ctor_marker || !live_scopes.erase(scope)) fail("dtor: destroys a scope the ctor built");
    --scopes_alive;
    in_feature_fire = false;
}
bool runner_recorder(void* type, void* on_action, void* scope, std::uint32_t mode, void* extra) {
    const auto* s = static_cast<const unsigned char*>(scope);
    std::uint64_t kind; std::uint32_t id;
    std::memcpy(&kind, s + L->scope_type_offset, 8);
    std::memcpy(&id, s + L->scope_id_offset, 4);
    if (kind != L->scope_country_type) fail("runner: a country scope");
    if (mode != 0 || extra != nullptr) fail("runner: mode 0 and no extra");
    if (in_feature_fire) {
        std::uint64_t z1, z2; std::memcpy(&z1, s + L->scope_id_offset + 4, 8); std::memcpy(&z2, s + L->scope_id_offset + 12, 8);
        std::uint32_t seed; std::memcpy(&seed, s + 0x68, 4);
        if (z1 || z2) fail("feature fire: the root's other fields are zero");
        if (!live_scopes.count(scope)) fail("feature fire: the scope was constructed");
        (void)type;
        fires.push_back({current_day, id, on_action, true, seed});
    } else {
        fires.push_back({current_day, id, on_action, false, 0});
    }
    return true;
}
int daily_calls = 0;
std::uintptr_t daily_recorder(void*) { ++daily_calls; return 0x77; }

// ---- the galaxy ----------------------------------------------------------------------------------------------------
constexpr std::size_t country_size = 0x3c60;
struct Galaxy {
    std::vector<std::vector<unsigned char>> countries;
    std::vector<unsigned char> entries, registry, state, db;
    std::vector<bool> human, events, alive;
    unsigned char type_with[0x100]{}, type_without[0x100]{};
    unsigned char on_monthly[8]{}, on_yearly[8]{};
};
std::uint32_t country_id(std::uint32_t index) { return index | ((index * 7u + 3u) << 24); }

void set_day(Galaxy& g, const smt::WeeklyAiLayout& w, std::int32_t day) {
    const std::int32_t date = w.date_epoch + day * w.hours_per_day + 5;
    std::memcpy(g.state.data() + w.date_offset, &date, 4);
    current_day = day;
}

Galaxy make_galaxy(const smt::WeeklyAiLayout& w, const smt::PulseSpreadLayout& l, std::uint32_t count) {
    Galaxy g;
    g.countries.assign(count, std::vector<unsigned char>(country_size));
    g.human.assign(count, false); g.events.assign(count, true); g.alive.assign(count, true);
    g.entries.assign((count + 8) * w.registry_entry_stride, 0);
    g.registry.assign(0x40, 0);
    g.state.assign(w.date_offset + 8, 0);
    g.db.assign(l.yearly_slot + 8, 0);
    g.type_with[l.country_type_flags_offset] = static_cast<unsigned char>(1u << l.pulse_flag_shift) | 0x81;
    g.type_without[l.country_type_flags_offset] = static_cast<unsigned char>(~(1u << l.pulse_flag_shift));
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t id = country_id(i);
        auto* c = g.countries[i].data();
        std::memcpy(c + w.country_id_offset, &id, 4);
        g.human[i] = i == 3 || i == 40;
        g.events[i] = i % 11 != 5;
        const std::int32_t players = g.human[i] ? 1 : 0;
        std::memcpy(c + w.human_players_offset, &players, 4);
        unsigned char* type = g.events[i] ? g.type_with : g.type_without;
        std::memcpy(c + l.country_type_offset, &type, 8);
        std::memcpy(g.entries.data() + i * w.registry_entry_stride + w.registry_entry_object_offset, &c, 8);
    }
    auto* entries = g.entries.data();
    std::memcpy(g.registry.data() + w.registry_entries_offset, &entries, 8);
    std::memcpy(g.registry.data() + w.registry_count_offset, &count, 4);
    image->at<unsigned char*>(w.country_registry_global_rva) = g.registry.data();
    image->at<unsigned char*>(w.game_state_global_rva) = g.state.data();
    auto* m = g.on_monthly; auto* y = g.on_yearly;
    std::memcpy(g.db.data() + l.monthly_slot, &m, 8);
    std::memcpy(g.db.data() + l.yearly_slot, &y, 8);
    image->at<unsigned char*>(l.on_action_db_global_rva) = g.db.data();
    return g;
}
void kill(Galaxy& g, const smt::WeeklyAiLayout& w, std::uint32_t i) {
    g.alive[i] = false;
    std::memset(g.entries.data() + i * w.registry_entry_stride + w.registry_entry_object_offset, 0, 8);
}

// One engine-built scope at a site: the root {country, id, 0, 0}, the rest as the engine leaves it.
struct EngineScope { alignas(16) unsigned char bytes[0x200]{}; };
EngineScope engine_scope(std::uint32_t id) {
    EngineScope s;
    const std::uint64_t type = L->scope_country_type;
    std::memcpy(s.bytes + L->scope_type_offset, &type, 8);
    std::memcpy(s.bytes + L->scope_id_offset, &id, 4);
    return s;
}

// The engine's order for one day: the daily country loop, then the monthly and yearly updates on their first days.
void run_day(Galaxy& g, const smt::WeeklyAiLayout& w, const smt::PulseSpreadLayout& l, std::int32_t day) {
    set_day(g, w, day);
    for (std::size_t i = 0; i < g.countries.size(); ++i) {
        if (!g.alive[i]) continue;
        const auto r = enter_site(l.daily.site, g.countries[i].data() + l.daily_argument_offset, nullptr, nullptr, 0, nullptr);
        if (r != 0x77) fail("daily site: the callee's value comes back");
    }
    const auto site_fire = [&](const smt::PulseSite& site, const unsigned char* on_action) {
        for (std::size_t i = 0; i < g.countries.size(); ++i) {
            if (!g.alive[i] || !g.events[i]) continue;  // the engine's own flag test sits in front of the site
            EngineScope s = engine_scope(country_id(static_cast<std::uint32_t>(i)));
            void* type = g.type_with;
            enter_site(site.site, type, const_cast<unsigned char*>(on_action), s.bytes, 0, nullptr);
        }
    };
    if (day % 30 == 0) site_fire(l.monthly, g.on_monthly);
    if (day % 360 == 0) site_fire(l.yearly, g.on_yearly);
}

struct Outcome { bool ok; std::string why; std::size_t feature_fires, engine_fires; };

// Runs `years` years from first_day and compares the fires with the model of the feature (spread) or of the engine.
Outcome simulate(const smt::BuildAdapter& build, const smt::PulseSpreadLayout& l, bool spread, std::int32_t first_day, int years,
                 bool kill_and_create) {
    const auto& w = build.weekly_ai;
    fires.clear(); failure.clear(); random_draws = 0; daily_calls = 0;
    smt::configure_pulse_spread(image->base, w, l);
    constexpr std::uint32_t count = 61;
    Galaxy g = make_galaxy(w, *L, count);  // the world and the engine's sites follow the reviewed layout; only the feature gets `l`
    const std::uint32_t late = count - 1;  // created mid-year
    g.alive[late] = false;
    std::memset(g.entries.data() + late * w.registry_entry_stride + w.registry_entry_object_offset, 0, 8);
    const std::int32_t days = years * 360;
    for (std::int32_t d = 0; d < days; ++d) {
        const std::int32_t day = first_day + d;
        if (kill_and_create && d == 360 + 47) kill(g, w, 7);
        if (kill_and_create && d == 360 + 75) {
            g.alive[late] = true;
            auto* c = g.countries[late].data();
            std::memcpy(g.entries.data() + late * w.registry_entry_stride + w.registry_entry_object_offset, &c, 8);
        }
        run_day(g, w, *L, day);
    }
    if (scopes_alive != 0) fail("every scope built was destroyed");
    // The model: per country with events, per month (year), one monthly (yearly) pulse on the expected day.
    std::map<std::pair<std::uint32_t, std::int32_t>, std::vector<std::int32_t>> monthly, yearly;
    std::size_t by_feature = 0, by_engine = 0;
    for (const auto& f : fires) {
        if (f.on_action == g.on_monthly) monthly[{f.id, f.day / 30}].push_back(f.day);
        else if (f.on_action == g.on_yearly) yearly[{f.id, f.day / 360}].push_back(f.day);
        else fail("a fire of another on_action");
        (f.by_feature ? by_feature : by_engine)++;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t id = country_id(i);
        const bool ai = !g.human[i];
        for (std::int32_t month = first_day / 30; month < (first_day + days) / 30; ++month) {
            const std::int32_t start = month * 30;
            const std::int32_t expect = spread && ai ? start + static_cast<std::int32_t>(smt::monthly_pulse_day(id)) : start;
            if (expect < first_day) {  // its day passed before the run began: fired before the save, not again
                if (monthly.count({id, month})) { fail("a pulse whose day passed before the start fires again"); break; }
                continue;
            }
            const auto it = monthly.find({id, month});
            const std::size_t got = it == monthly.end() ? 0 : it->second.size();
            const bool exists = !kill_and_create || ((i != 7 || expect < first_day + 360 + 47) && (i != late || expect >= first_day + 360 + 75));
            const std::size_t want = g.events[i] && exists ? 1 : 0;
            if (got != want) { fail("monthly pulses per month: country " + std::to_string(i) + " month " + std::to_string(month) +
                                    " got " + std::to_string(got) + " want " + std::to_string(want)); break; }
            if (got && it->second[0] != expect) { fail("monthly pulse on the wrong day: country " + std::to_string(i)); break; }
        }
        for (std::int32_t year = first_day / 360; year < (first_day + days) / 360; ++year) {
            const std::int32_t start = year * 360;
            const std::int32_t expect = spread && ai ? start + static_cast<std::int32_t>(smt::yearly_pulse_day(id)) : start;
            if (expect < first_day) {
                if (yearly.count({id, year})) { fail("a yearly pulse whose day passed before the start fires again"); break; }
                continue;
            }
            const auto it = yearly.find({id, year});
            const std::size_t got = it == yearly.end() ? 0 : it->second.size();
            const bool exists = !kill_and_create || ((i != 7 || expect < first_day + 360 + 47) && (i != late || expect >= first_day + 360 + 75));
            const std::size_t want = g.events[i] && exists ? 1 : 0;
            if (got != want) { fail("yearly pulses per year: country " + std::to_string(i) + " got " + std::to_string(got)); break; }
            if (got && it->second[0] != expect) { fail("yearly pulse on the wrong day: country " + std::to_string(i)); break; }
        }
    }
    if (spread && random_draws != by_feature) fail("one random draw per feature fire");
    if (!spread && by_feature) fail("no feature fire when not spread");
    const bool ok = failure.empty();
    return {ok, failure, by_feature, by_engine};
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: pulse_spread_test <build-id> <pulse_spread.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::pulse_spread)) != 0, "the build offers pulse_spread");
    const smt::PulseSpreadLayout& l = build->pulse_spread;
    const auto& w = build->weekly_ai;
    L = &l;
    check(smt::monthly_pulse_day(0x05000000u | 31) == 1 && smt::yearly_pulse_day(13) == 1 * 30 + 13 &&
          smt::yearly_pulse_day(29) == 5 * 30 + 29, "the day rules");

    std::ifstream file(argv[2], std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTPLS01", 8) == 0, "fixture header");
    std::uint32_t routines; std::memcpy(&routines, data.data() + 8, 4);
    std::uintptr_t span = 0;
    for (std::uintptr_t r : {l.on_action_db_global_rva, w.game_state_global_rva, w.country_registry_global_rva, build->multiplayer.global_rva})
        span = r > span ? r : span;
    Image fake(span + 2 * page);
    image = &fake;
    std::size_t at = 12, blocks = 0;
    while (at < data.size()) {
        std::uint32_t rva, size;
        std::memcpy(&rva, data.data() + at, 4); std::memcpy(&size, data.data() + at + 4, 4);
        at += 8;
        check(at + size <= data.size(), "fixture block inside the file");
        std::memcpy(fake.commit(rva, size), data.data() + at, size);
        at += size; ++blocks;
    }
    check(blocks == routines + 1, "fixture: the routines and the source file string");
    for (std::uintptr_t r : {l.on_action_db_global_rva, w.game_state_global_rva, w.country_registry_global_rva, build->multiplayer.global_rva})
        fake.commit(r, 8);
    const std::uint64_t feature = smt::bit(smt::Feature2::pulse_spread);

    // 1. Production checks on the engine's bytes.
    check(smt::pulse_spread_match(fake.base, l, feature), "the routines and the three call sites hold their reviewed bytes");
    check(smt::pulse_spread_match(fake.base, l, 0), "no feature, nothing checked");
    check(!smt::pulse_spread_match(fake.base + 1, l, feature), "a moved image is refused");
    int refused = 0;
    for (const smt::Routine* r : {&l.monthly_update, &l.yearly_update, &l.daily_update, &l.runner, &l.scope_ctor, &l.scope_reset,
                                  &l.scope_deleting_dtor, &l.scope_dtor, &l.random, &l.daily_callee}) {
        unsigned char* b = fake.base + r->rva + r->size / 2;
        *b ^= 0x40;
        refused += !smt::pulse_spread_match(fake.base, l, feature);
        *b ^= 0x40;
    }
    check(refused == 10, "a changed byte in any of the ten routines is refused");
    {
        smt::PulseSpreadLayout wrong = l; wrong.monthly.resume += 1;
        check(!smt::pulse_spread_match(fake.base, wrong, feature), "a return address that does not follow the call is refused");
        wrong = l; wrong.daily.site -= 1; wrong.daily.resume -= 1;
        check(!smt::pulse_spread_match(fake.base, wrong, feature), "a site that does not hold its call is refused");
        wrong = l; wrong.yearly = l.daily;
        check(!smt::pulse_spread_match(fake.base, wrong, feature), "a site outside its routine is refused");
        wrong = l; wrong.monthly.original[1] ^= 1;
        check(!smt::pulse_spread_match(fake.base, wrong, feature), "a call that does not reach the runner is refused");
        wrong = l; wrong.scope_size = 0x400;
        check(!smt::pulse_spread_match(fake.base, wrong, feature), "a scope larger than the fire's buffer is refused");
    }

    // 2. The hooks behind the engine's own call sites.
    build_driver();
    for (const smt::PulseSite* s : {&l.monthly, &l.yearly, &l.daily}) jump(fake.base + s->resume, driver_back);
    jump(fake.base + l.runner.rva, reinterpret_cast<const void*>(&smt::on_action_runner_entry));
    jump(fake.base + l.daily_callee.rva, reinterpret_cast<const void*>(&smt::pulse_daily_callee_entry));
    jump(fake.base + l.random.rva, reinterpret_cast<const void*>(&random_recorder));
    jump(fake.base + l.scope_ctor.rva, reinterpret_cast<const void*>(&ctor_recorder));
    jump(fake.base + l.scope_dtor.rva, reinterpret_cast<const void*>(&dtor_recorder));
    smt::original_on_action_runner = &runner_recorder;
    smt::original_pulse_daily_callee = &daily_recorder;
    fake.at<unsigned char*>(build->multiplayer.global_rva) = nullptr;  // single player
    smt::arm_multiplayer_guard(fake.base, build->multiplayer);
    check(smt::parallel_work_allowed(), "the guard reads single player");

    const std::int32_t first_day = 2200 * 360;
    const Outcome spread = simulate(*build, l, true, first_day, 3, true);
    if (!spread.ok) std::fprintf(stderr, "%s\n", spread.why.c_str());
    check(spread.ok, "spread: every country with pulse events gets one pulse a month and a year, AI on its own day");
    check(spread.feature_fires > 1000 && spread.engine_fires > 0, "spread: most AI pulses fire on their own day");

    // A start mid-month and mid-year (a loaded save): no pulse is lost or repeated from that day on.
    const Outcome mid = simulate(*build, l, true, first_day + 360 + 137, 2, false);
    if (!mid.ok) std::fprintf(stderr, "%s\n", mid.why.c_str());
    check(mid.ok, "a start mid-month and mid-year (a loaded save): every pulse still due fires once, none twice");

    // 3. Multiplayer: the engine's timing, no fire by the feature.
    std::vector<unsigned char> session(0x200);
    session[0x180] = 1;
    fake.at<unsigned char*>(build->multiplayer.global_rva) = session.data();
    check(!smt::parallel_work_allowed(), "the guard reads multiplayer");
    const Outcome multiplayer = simulate(*build, l, false, first_day, 1, false);
    if (!multiplayer.ok) std::fprintf(stderr, "%s\n", multiplayer.why.c_str());
    check(multiplayer.ok && multiplayer.feature_fires == 0, "multiplayer: every pulse on the first, as the engine fires it");
    fake.at<unsigned char*>(build->multiplayer.global_rva) = nullptr;

    // 4. Calls from anywhere else, and scopes that name no country, go to the engine's runner.
    {
        smt::configure_pulse_spread(fake.base, w, l);
        Galaxy g = make_galaxy(w, l, 8);
        set_day(g, w, first_day + 30 * 4);  // a month's first day: AI country 1's monthly pulse is held at the site
        fires.clear(); failure.clear();
        EngineScope s = engine_scope(country_id(1));
        enter_site(l.monthly.site, g.type_with, g.on_monthly, s.bytes, 0, nullptr);
        check(fires.empty(), "the monthly site holds an AI country's pulse off its day");
        check(smt::on_action_runner_entry(g.type_with, g.on_monthly, s.bytes, 0, nullptr) && fires.size() == 1,
              "the same call from another return address runs the engine's runner");
        EngineScope stale = engine_scope(country_id(1) ^ 0x01000000u);
        enter_site(l.monthly.site, g.type_with, g.on_monthly, stale.bytes, 0, nullptr);
        check(fires.size() == 2, "a scope whose id is stale runs the engine's runner");
        EngineScope planet = engine_scope(country_id(1));
        const std::uint64_t other = 2; std::memcpy(planet.bytes + l.scope_type_offset, &other, 8);
        enter_site(l.monthly.site, g.type_with, g.on_monthly, planet.bytes, 0, nullptr);
        check(fires.size() == 3, "a scope of another type runs the engine's runner");
        failure.clear();  // the recorder notes the non-country scope; that was the point
        EngineScope human = engine_scope(country_id(3));
        enter_site(l.monthly.site, g.type_with, g.on_monthly, human.bytes, 0, nullptr);
        check(fires.size() == 4, "a human country's pulse fires at once");
        set_day(g, w, first_day + 30 * 4 + static_cast<std::int32_t>(smt::monthly_pulse_day(country_id(1))));
        daily_calls = 0;
        smt::fire_due_pulses(g.countries[1].data() + 1);
        check(fires.size() == 4, "an object that is not the registry's country fires nothing");
        enter_site(l.daily.site, g.countries[1].data() + l.daily_argument_offset, nullptr, nullptr, 0, nullptr);
        check(fires.size() == 5 && fires.back().by_feature && daily_calls == 1, "the daily site fires the held pulse on its day");
        smt::pulse_daily_callee_entry(g.countries[1].data() + l.daily_argument_offset);
        check(fires.size() == 5 && daily_calls == 2, "the daily callee from another return address fires nothing");
        check(failure.empty(), "no recorder complaint");
    }

    // 5. Mutations of the layout, each run against the spread model, must break it.
    struct Mutation { const char* what; void (*apply)(smt::PulseSpreadLayout&); };
    const Mutation mutations[] = {
        {"the two pulse slots swapped", [](smt::PulseSpreadLayout& m) { std::swap(m.monthly_slot, m.yearly_slot); }},
        {"the daily return address", [](smt::PulseSpreadLayout& m) { m.daily.resume += 1; }},
        {"the monthly return address", [](smt::PulseSpreadLayout& m) { m.monthly.resume = m.yearly.resume; }},
        {"the scope id field", [](smt::PulseSpreadLayout& m) { m.scope_id_offset += 4; }},
        {"the scope country type", [](smt::PulseSpreadLayout& m) { m.scope_country_type = 3; }},
        {"the country type flags field", [](smt::PulseSpreadLayout& m) { m.country_type_flags_offset += 1; }},
        {"the pulse flag bit", [](smt::PulseSpreadLayout& m) { m.pulse_flag_shift = 3; }},
        {"the daily argument offset", [](smt::PulseSpreadLayout& m) { m.daily_argument_offset += 8; }},
        {"the on_action database global", [](smt::PulseSpreadLayout& m) { m.on_action_db_global_rva += 8; }},
    };
    int caught = 0;
    for (const auto& m : mutations) {
        smt::PulseSpreadLayout mutated = l;
        m.apply(mutated);
        const Outcome o = simulate(*build, mutated, true, first_day, 1, false);
        if (!o.ok) ++caught; else std::fprintf(stderr, "mutation survived: %s\n", m.what);
        live_scopes.clear(); scopes_alive = 0;
    }
    smt::configure_pulse_spread(fake.base, w, l);
    const int total = static_cast<int>(sizeof mutations / sizeof mutations[0]);
    check(caught == total, "every mutation is caught");

    std::printf("pulse_spread_test: passed (3 years x 61 countries: %zu pulses on their own day, %zu at the engine's time; "
                "multiplayer and other callers left to the engine; %d of %d mutations caught)\n",
                spread.feature_fires, spread.engine_fires, caught, total);
    return 0;
}
