// The AI threat day cache (Feature2::ai_threat_day_cache, backlog C8). Usage:
//     threat_cache_test <build-id> <threat_cache.bin>
//
// The engine's system threat sum and the nine routines that hold its AI call sites are laid out at their own RVAs in a
// reserved fake image. After the production checks, the threat sum's two callees (the per-system lookup and the hostile
// fleet estimate) become recorders, its two globals (the fleet registry and the null fleet) point at the test's fleets,
// and the production hook is installed on it with MinHook, as the DLL does. Every query enters one of the engine's call
// sites with a small driver and comes back from the site's return address, so the hook sees the engine's own callers;
// the trigger's site is entered the same way.
//
// Over 40 game days, with systems holding fleets in both of their lists and AI and human countries, queries in random
// order must answer:
// - from an AI call site for an AI country: the engine's answer as it stood at that thread's first query of the same
//   (system, country, mode) that day, even after the fleets change later that day; the next day, the new answer;
// - from the trigger, from any other caller, for a human country, or in multiplayer: always the engine's answer now.
// Cached answers make no fleet estimate. Four threads at once each keep their own answers. Deliberate mutations of the
// layout must each break that model.
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "game_epoch.hpp"
#include "parallel_guard.hpp"
#include "smt_api.hpp"
#include "threat_cache.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <tuple>
#include <string>
#include <thread>
#include <vector>
#include "ported.hpp"
#include "engine_layout.hpp"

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

// The driver (see pulse_spread_test.cpp): enter a site with the engine's stack, come back from its return address.
using Driver = std::uintptr_t (*)(void* rcx, void* rdx, void* r8, std::uint64_t r9, void* extra);
Driver driver = nullptr;
unsigned char* driver_back = nullptr;
void build_driver() {
    auto* code = static_cast<unsigned char*>(VirtualAlloc(nullptr, page, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    check(code != nullptr, "allocate the driver");
    // push rbx ; sub rsp,30h ; mov rax,[rsp+60h] ; mov [rsp+20h],rax ; mov rax,r10 ; jmp rax   (r10 = the site)
    const unsigned char enter[] = {0x53, 0x48, 0x83, 0xec, 0x30, 0x48, 0x8b, 0x44, 0x24, 0x60, 0x48, 0x89, 0x44, 0x24, 0x20,
                                   0x4c, 0x89, 0xd0, 0xff, 0xe0};
    std::memcpy(code, enter, sizeof enter);
    driver_back = code + 0x40;
    const unsigned char back[] = {0x48, 0x83, 0xc4, 0x30, 0x5b, 0xc3};
    std::memcpy(driver_back, back, sizeof back);
    // The front door takes the site as a sixth argument, so threads never share a slot: mov r10,[rsp+30h] ; jmp driver.
    unsigned char* front = code + 0x80;
    const unsigned char load[] = {0x4c, 0x8b, 0x54, 0x24, 0x30, 0xe9, 0, 0, 0, 0};
    std::memcpy(front, load, sizeof load);
    const std::int32_t rel = static_cast<std::int32_t>(code - (front + sizeof load));
    std::memcpy(front + 6, &rel, 4);
    FlushInstructionCache(GetCurrentProcess(), code, page);
    driver = reinterpret_cast<Driver>(front);
}
using Front = std::int64_t* (*)(void* out, void* system, void* country, std::uint64_t mode, void* extra, void* site);
std::int64_t query(std::uintptr_t site_rva, void* system, void* country, std::int32_t mode) {
    std::int64_t out = -1;
    reinterpret_cast<Front>(reinterpret_cast<void*>(driver))(&out, system, country,
        static_cast<std::uint32_t>(mode), nullptr, image->base + site_rva);
    return out;
}

// ---- the world ---------------------------------------------------------------------------------------------------
// Fields the engine's threat sum reads, from its instructions (the routine is hash-checked against the manifest):
const std::size_t country_ai = country_field(0x3888);
constexpr std::size_t ai_ratio = 0x250, system_fleets = 0x1268, system_fleets_count = 0x1274,
                      system_incoming = 0x12b0, system_incoming_count = 0x12bc, fleet_id_field = 0x30;
const std::uintptr_t fleet_registry_rva = P(0x333e920), null_fleet_rva = P(0x333eea0);

struct Fleet { unsigned char bytes[0x40]{}; };
std::vector<Fleet> fleets;
std::vector<std::atomic<std::int64_t>>* power = nullptr;  // per fleet index, changed between and within days
std::atomic<std::uint64_t> estimates{0};
thread_local std::int64_t estimate_sum = 0;
std::uint32_t fleet_index(const void* fleet) {
    std::uint32_t id; std::memcpy(&id, static_cast<const unsigned char*>(fleet) + fleet_id_field, 4);
    return id & 0xffffffu;
}
std::int64_t* fleet_estimate(std::int64_t* out, void* fleet, void*, void* country, std::int32_t mode, std::int64_t* ratio, std::int32_t looked) {
    estimates.fetch_add(1);
    std::uint32_t cid; std::memcpy(&cid, static_cast<unsigned char*>(country) + 0x20, 4);
    *out = (*power)[fleet_index(fleet)].load() * (mode + 3) + (cid & 7) + (*ratio & 1) + looked;
    estimate_sum += *out;
    return out;
}
std::int32_t lookup(void*, std::int32_t system_id) { return static_cast<std::int32_t>(system_id & 3); }

struct System { unsigned char bytes[0x1300]{}; std::vector<std::uint32_t> a, b; };
std::vector<System> systems;
std::vector<std::vector<unsigned char>> countries;
std::vector<std::vector<unsigned char>> ais;
std::vector<bool> human;
std::vector<unsigned char> fleet_entries, fleet_registry, country_entries, country_registry, state;
Fleet null_fleet;

std::uint32_t make_id(std::uint32_t index, std::uint32_t gen) { return index | (gen << 24); }

void build_world(const smt::WeeklyAiLayout& w, const smt::ThreatCacheLayout& l, std::uint32_t nsystems, std::uint32_t ncountries) {
    static std::vector<std::atomic<std::int64_t>> powers(256);
    power = &powers;
    fleets.assign(200, Fleet{});
    fleet_entries.assign(256 * 16, 0);
    for (std::uint32_t i = 0; i < fleets.size(); ++i) {
        const std::uint32_t id = make_id(i, 5 + i % 3);
        std::memcpy(fleets[i].bytes + fleet_id_field, &id, 4);
        auto* f = fleets[i].bytes;
        std::memcpy(fleet_entries.data() + i * 16 + 8, &f, 8);
        powers[i] = 100 + i * 7;
    }
    fleet_registry.assign(0x40, 0);
    auto* fe = fleet_entries.data();
    const std::uint32_t fcount = static_cast<std::uint32_t>(fleets.size());
    std::memcpy(fleet_registry.data() + 0x18, &fe, 8);
    std::memcpy(fleet_registry.data() + 0x20, &fcount, 4);
    image->at<unsigned char*>(fleet_registry_rva) = fleet_registry.data();
    image->at<unsigned char*>(null_fleet_rva) = null_fleet.bytes;
    systems.assign(nsystems, System{});
    std::mt19937 rng(7);
    for (std::uint32_t s = 0; s < nsystems; ++s) {
        System& sys = systems[s];
        const std::uint32_t sid = make_id(s + 1, 2);
        std::memcpy(sys.bytes + l.system_id_offset, &sid, 4);
        for (int k = rng() % 5; k > 0; --k) { const std::uint32_t f = rng() % fcount; sys.a.push_back(make_id(f, 5 + f % 3)); }
        for (int k = rng() % 3; k > 0; --k) { const std::uint32_t f = rng() % fcount; sys.b.push_back(make_id(f, 5 + f % 3)); }
        if (s % 9 == 4) sys.b.push_back(make_id(250, 1));  // a stale id: the engine reads the null fleet
        auto* a = sys.a.data(); auto* b = sys.b.data();
        const std::int32_t na = static_cast<std::int32_t>(sys.a.size()), nb = static_cast<std::int32_t>(sys.b.size());
        std::memcpy(sys.bytes + system_fleets, &a, 8); std::memcpy(sys.bytes + system_fleets_count, &na, 4);
        std::memcpy(sys.bytes + system_incoming, &b, 8); std::memcpy(sys.bytes + system_incoming_count, &nb, 4);
    }
    countries.assign(ncountries, std::vector<unsigned char>(0x3900));
    ais.assign(ncountries, std::vector<unsigned char>(0x300));
    human.assign(ncountries, false);
    country_entries.assign((ncountries + 4) * w.registry_entry_stride, 0);
    for (std::uint32_t c = 0; c < ncountries; ++c) {
        const std::uint32_t id = make_id(c, 9);
        std::memcpy(countries[c].data() + w.country_id_offset, &id, 4);
        human[c] = c == 2;
        const std::int32_t players = human[c] ? 1 : 0;
        std::memcpy(countries[c].data() + w.human_players_offset, &players, 4);
        auto* ai = ais[c].data();
        const std::int64_t ratio = 100000 + c * 25000;
        std::memcpy(ai + ai_ratio, &ratio, 8);
        std::memcpy(countries[c].data() + country_ai, &ai, 8);
        auto* object = countries[c].data();
        std::memcpy(country_entries.data() + c * w.registry_entry_stride + w.registry_entry_object_offset, &object, 8);
    }
    country_registry.assign(0x40, 0);
    auto* ce = country_entries.data();
    std::memcpy(country_registry.data() + w.registry_entries_offset, &ce, 8);
    std::memcpy(country_registry.data() + w.registry_count_offset, &ncountries, 4);
    image->at<unsigned char*>(w.country_registry_global_rva) = country_registry.data();
    state.assign(w.date_offset + 8, 0);
    image->at<unsigned char*>(w.game_state_global_rva) = state.data();
}
void set_day(const smt::WeeklyAiLayout& w, std::int32_t day) {
    const std::int32_t date = w.date_epoch + day * w.hours_per_day + 7;
    std::memcpy(state.data() + w.date_offset, &date, 4);
}

std::int64_t engine_now(void* system, void* country, std::int32_t mode) {
    std::int64_t out = -1;
    smt::original_threat_sum(&out, system, country, mode);
    return out;
}

struct Key { std::uint32_t s, c; std::int32_t m; bool operator<(const Key& o) const { return std::tie(s, c, m) < std::tie(o.s, o.c, o.m); } };

// The model run: `days` days of random queries through the reviewed sites (mutated layout bound to the hook), with a
// world change in the middle of each day. True when every answer matches the model.
std::string run(const smt::BuildAdapter& build, const smt::ThreatCacheLayout& real, const smt::ThreatCacheLayout& bound,
                std::int32_t first_day, int days, std::uint64_t& cached_answers) {
    const auto& w = build.weekly_ai;
    smt::configure_threat_cache(image->base, w, bound);
    std::mt19937 rng(11);
    cached_answers = 0;
    std::uint64_t evicted = 0;
    const std::int32_t modes[] = {-1, 0, 1, 3};
    for (int d = 0; d < days; ++d) {
        const std::int32_t day = first_day + d * 1;
        set_day(w, day);
        std::map<Key, std::int64_t> morning;  // what this thread's table should hold today, by key
        for (int half = 0; half < 2; ++half) {
            if (half == 1)  // the fleets move during the day
                for (std::size_t f = 0; f < fleets.size(); f += 3) (*power)[f] = (*power)[f].load() + 13 + d;
            for (int q = 0; q < 400; ++q) {
                const std::uint32_t si = rng() % systems.size(), ci = rng() % countries.size();
                const std::int32_t mode = modes[rng() % 4];
                void* system = systems[si].bytes;
                void* country = countries[ci].data();
                const int pick = static_cast<int>(rng() % (real.site_count + 2));
                const std::int64_t now = engine_now(system, country, mode);
                std::int64_t got;
                bool may_cache = false;
                if (pick < static_cast<int>(real.site_count)) {
                    const std::uint64_t before = estimates.load(), hits_before = smt::threat_cache_hits();
                    got = query(real.sites[pick].site, system, country, mode);
                    const bool hit = smt::threat_cache_hits() != hits_before;
                    may_cache = !human[ci];
                    const Key k{si, ci, mode};
                    const auto first = morning.find(k);
                    if (may_cache) {
                        if (hit && first != morning.end() && got == first->second && estimates.load() == before) {
                            ++cached_answers;  // the day's first answer, with no fleet estimate
                        } else if (!hit && got == now) {
                            // Computed: the key's first query today, or its entry was taken by another key's (direct-mapped).
                            if (first != morning.end()) ++evicted;
                            morning[k] = got;
                        } else {
                            return "an AI site answers the day's first answer, or computes the engine's answer now";
                        }
                    } else if (got != now) return "a human country gets the engine's answer now";
                } else if (pick == static_cast<int>(real.site_count)) {
                    got = query(real.trigger_site, system, country, mode);
                    if (got != now) return "the trigger gets the engine's answer now";
                } else {
                    std::int64_t out = -1;
                    smt::threat_sum_entry(&out, system, country, mode);
                    if (out != now) return "another caller gets the engine's answer now";
                }
            }
        }
    }
    if (evicted * 10 > cached_answers) return "recomputations of a key already asked today stay rare";
    return {};
}
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: threat_cache_test <build-id> <threat_cache.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::ai_threat_day_cache)) != 0, "the build offers ai_threat_day_cache");
    const smt::ThreatCacheLayout& l = build->ai_threat_day_cache;
    const auto& w = build->weekly_ai;
    check(l.site_count >= 1 && l.site_count <= smt::threat_site_capacity, "the reviewed AI call sites");

    std::ifstream file(argv[2], std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTTHR01", 8) == 0, "fixture header");
    std::uintptr_t span = 0;
    for (std::uintptr_t r : {fleet_registry_rva, null_fleet_rva, w.game_state_global_rva, w.country_registry_global_rva, build->multiplayer.global_rva})
        span = r > span ? r : span;
    Image fake(span + 2 * page);
    image = &fake;
    std::uint32_t blocks; std::memcpy(&blocks, data.data() + 8, 4);
    std::size_t at = 12;
    for (std::uint32_t i = 0; i < blocks; ++i) {
        std::uint32_t rva, size;
        std::memcpy(&rva, data.data() + at, 4); std::memcpy(&size, data.data() + at + 4, 4);
        at += 8;
        check(at + size <= data.size(), "fixture block inside the file");
        std::memcpy(fake.commit(rva, size), data.data() + at, size);
        at += size;
    }
    for (std::uintptr_t r : {fleet_registry_rva, null_fleet_rva, w.game_state_global_rva, w.country_registry_global_rva, build->multiplayer.global_rva})
        fake.commit(r, 8);
    const std::uint64_t feature = smt::bit(smt::Feature2::ai_threat_day_cache);

    // 1. Production checks on the engine's bytes.
    check(smt::threat_cache_match(fake.base, l, feature), "the threat sum and every AI call site hold their reviewed bytes");
    check(smt::threat_cache_match(fake.base, l, 0), "no feature, nothing checked");
    check(!smt::threat_cache_match(fake.base + 1, l, feature), "a moved image is refused");
    {
        int refused = 0;
        unsigned char* b = fake.base + l.threat.rva + l.threat.size / 2;
        *b ^= 0x20; refused += !smt::threat_cache_match(fake.base, l, feature); *b ^= 0x20;
        for (std::uint32_t i = 0; i < l.site_count; ++i) {
            unsigned char* r = fake.base + l.sites[i].routine.rva + 3;
            *r ^= 0x20; refused += !smt::threat_cache_match(fake.base, l, feature); *r ^= 0x20;
        }
        check(refused == static_cast<int>(l.site_count) + 1, "a changed byte in the threat sum or any site's routine is refused");
        smt::ThreatCacheLayout wrong = l; wrong.sites[0].site = l.trigger_site;
        check(!smt::threat_cache_match(fake.base, wrong, feature), "the trigger listed as an AI site is refused");
        wrong = l; wrong.sites[1].original[2] ^= 1;
        check(!smt::threat_cache_match(fake.base, wrong, feature), "a call that does not reach the threat sum is refused");
        wrong = l; wrong.site_count = 0;
        check(!smt::threat_cache_match(fake.base, wrong, feature), "no site is refused");
        wrong = l; wrong.sites[2].site += 1;
        check(!smt::threat_cache_match(fake.base, wrong, feature), "a site that does not hold its call is refused");
    }

    // 2. The engine's routine behind the production hook.
    build_world(w, l, 14, 6);
    jump(fake.commit(P(0xbf99e0), 14), reinterpret_cast<const void*>(&lookup));
    jump(fake.commit(P(0xcb0bc0), 14), reinterpret_cast<const void*>(&fleet_estimate));
    // The trigger's site lies in a routine the fixture does not carry: give it the engine's call bytes.
    {
        unsigned char* t = fake.commit(l.trigger_site, 5);
        const std::int32_t rel = static_cast<std::int32_t>(static_cast<std::int64_t>(l.threat.rva) - static_cast<std::int64_t>(l.trigger_site + 5));
        t[0] = 0xe8; std::memcpy(t + 1, &rel, 4);
    }
    build_driver();
    for (std::uint32_t i = 0; i < l.site_count; ++i) jump(fake.base + l.sites[i].site + 5, driver_back);
    jump(fake.commit(l.trigger_site + 5, 14), driver_back);
    void* target = fake.base + l.threat.rva;
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(target, reinterpret_cast<void*>(&smt::threat_sum_entry), reinterpret_cast<void**>(&smt::original_threat_sum)) == MH_OK &&
          MH_EnableHook(target) == MH_OK, "hook the engine's threat sum");
    fake.at<unsigned char*>(build->multiplayer.global_rva) = nullptr;
    smt::arm_multiplayer_guard(fake.base, build->multiplayer);
    check(smt::parallel_work_allowed(), "the guard reads single player");

    // The engine's own routine sums one fleet estimate per id of both lists (a stale id gets the null fleet).
    set_day(w, 2200 * 360);
    for (std::size_t si = 0; si < systems.size(); ++si) {
        estimate_sum = 0;
        const std::uint64_t before = estimates.load();
        std::int64_t out = -1;
        smt::original_threat_sum(&out, systems[si].bytes, countries[1].data(), 1);
        check(out == estimate_sum && estimates.load() - before == systems[si].a.size() + systems[si].b.size(),
              "the engine routine sums one fleet estimate per fleet id of both lists");
    }

    std::uint64_t cached = 0;
    const std::string result = run(*build, l, l, 2200 * 360, 40, cached);
    if (!result.empty()) std::fprintf(stderr, "%s\n", result.c_str());
    check(result.empty(), "the day cache answers as the model says");
    check(cached > 1000, "most repeated AI queries of a day are answered from the table");
    const std::uint64_t hits = smt::threat_cache_hits();
    check(hits >= cached, "the hook counts its hits");

    // 2b. Keys that share a table entry: each must get its own answer (the entry holds the full key).
    {
        set_day(w, 2200 * 360 + 50);
        auto id_of = [](const unsigned char* object, std::size_t offset) { std::uint32_t v; std::memcpy(&v, object + offset, 4); return v; };
        std::size_t with_fleets = 0;
        while (systems[with_fleets].a.empty()) ++with_fleets;
        void* s1 = systems[with_fleets].bytes;
        const std::uint32_t sid = id_of(systems[with_fleets].bytes, l.system_id_offset);
        void* c1 = countries[1].data(); void* c3 = countries[3].data();
        const std::uint32_t cid1 = id_of(countries[1].data(), w.country_id_offset), cid3 = id_of(countries[3].data(), w.country_id_offset);
        int collisions = 0;
        // The same system and country, two modes.
        std::int32_t m2 = 1;
        while (smt::threat_cache_slot(sid, cid1, m2) != smt::threat_cache_slot(sid, cid1, 0)) check(++m2 < (1 << 20), "find a colliding mode");
        check(engine_now(s1, c1, 0) != engine_now(s1, c1, m2), "two modes with different answers");
        query(l.sites[0].site, s1, c1, 0);
        check(query(l.sites[1].site, s1, c1, m2) == engine_now(s1, c1, m2), "a mode sharing the entry gets its own answer");
        ++collisions;
        // The same system and mode, two countries.
        std::int32_t m = 0;
        while (smt::threat_cache_slot(sid, cid1, m) != smt::threat_cache_slot(sid, cid3, m)) check(++m < (1 << 20), "find a mode where two countries collide");
        check(engine_now(s1, c1, m) != engine_now(s1, c3, m), "two countries with different answers");
        query(l.sites[2].site, s1, c1, m);
        check(query(l.sites[3].site, s1, c3, m) == engine_now(s1, c3, m), "a country sharing the entry gets its own answer");
        ++collisions;
        // The same country and mode, two systems.
        std::size_t other = with_fleets + 1;
        while (other < systems.size() && engine_now(systems[other].bytes, c1, 0) == engine_now(s1, c1, 0)) ++other;
        check(other < systems.size(), "a second system with another answer");
        const std::uint32_t sid2 = id_of(systems[other].bytes, l.system_id_offset);
        m = 0;
        while (smt::threat_cache_slot(sid, cid1, m) != smt::threat_cache_slot(sid2, cid1, m) ||
               engine_now(systems[other].bytes, c1, m) == engine_now(s1, c1, m)) check(++m < (1 << 20), "find a mode where two systems collide");
        query(l.sites[4].site, s1, c1, m);
        check(query(l.sites[5].site, systems[other].bytes, c1, m) == engine_now(systems[other].bytes, c1, m),
              "a system sharing the entry gets its own answer");
        ++collisions;
        check(collisions == 3, "three forced collisions");
    }

    // 3. Four threads at once, each with its own answers (the world does not change while they run).
    {
        set_day(w, 2200 * 360 + 100);
        std::atomic<int> bad{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&, t] {
                std::mt19937 rng(100 + t);
                for (int q = 0; q < 3000; ++q) {
                    const std::uint32_t si = rng() % systems.size(), ci = rng() % countries.size();
                    const std::int32_t mode = static_cast<std::int32_t>(rng() % 3);
                    std::int64_t now = -1;
                    smt::original_threat_sum(&now, systems[si].bytes, countries[ci].data(), mode);
                    if (query(l.sites[rng() % l.site_count].site, systems[si].bytes, countries[ci].data(), mode) != now) ++bad;
                }
            });
        for (auto& t : threads) t.join();
        check(bad == 0, "four threads at once get the engine's answers");
    }

    // 3b. A load in the same process: the same day count, the same system and country objects and ids, another
    // world. Within one game the table answers what it kept for the day, as designed; once the game epoch has moved
    // (the load's key handler ran), the same question asks the engine.
    {
        set_day(w, 2200 * 360 + 200);
        std::size_t si = 0;
        while (systems[si].a.empty()) ++si;
        void* s = systems[si].bytes;
        void* c = countries[1].data();
        const std::int64_t old_game = query(l.sites[0].site, s, c, 0);
        check(old_game == engine_now(s, c, 0), "the old game's answer");
        for (std::size_t f = 0; f < power->size(); ++f) (*power)[f] = (*power)[f].load() + 1000;
        check(engine_now(s, c, 0) != old_game, "the new game answers otherwise");
        check(query(l.sites[0].site, s, c, 0) == old_game, "within one game the day's answer is kept");
        smt::note_game_replaced();
        check(query(l.sites[0].site, s, c, 0) == engine_now(s, c, 0), "after a load, the same day, objects and ids ask the engine");
    }

    // 4. Multiplayer: every caller gets the engine's answer now.
    {
        std::vector<unsigned char> session(0x200);
        session[0x180] = 1;
        fake.at<unsigned char*>(build->multiplayer.global_rva) = session.data();
        check(!smt::parallel_work_allowed(), "the guard reads multiplayer");
        set_day(w, 2200 * 360 + 200);
        const std::uint64_t before = smt::threat_cache_hits();
        for (int q = 0; q < 200; ++q) {
            void* s = systems[q % systems.size()].bytes; void* c = countries[q % countries.size()].data();
            query(l.sites[q % l.site_count].site, s, c, 0);
            if (q % 50 == 49) for (std::size_t f = 0; f < fleets.size(); ++f) (*power)[f] = (*power)[f].load() + 1;
            const std::int64_t now = engine_now(s, c, 0);
            check(query(l.sites[q % l.site_count].site, s, c, 0) == now, "multiplayer: the engine's answer now");
        }
        check(smt::threat_cache_hits() == before, "multiplayer: no answer from the table");
        fake.at<unsigned char*>(build->multiplayer.global_rva) = nullptr;
    }

    // 5. Mutations of the layout the hook is given; each must break the model.
    struct Mutation { const char* what; void (*apply)(smt::ThreatCacheLayout&); };
    const Mutation mutations[] = {
        {"the system id field", [](smt::ThreatCacheLayout& m) { m.system_id_offset = 0x10; }},
        {"the trigger among the AI sites", [](smt::ThreatCacheLayout& m) { m.sites[m.site_count++].site = m.trigger_site; }},
        {"every AI site moved by a byte", [](smt::ThreatCacheLayout& m) { for (std::uint32_t i = 0; i < m.site_count; ++i) m.sites[i].site += 1; }},
    };
    int caught = 0, day = 2200 * 360 + 300;
    for (const auto& m : mutations) {
        smt::ThreatCacheLayout mutated = l;
        m.apply(mutated);
        std::uint64_t c = 0;
        const std::string r = run(*build, l, mutated, day, 6, c);
        day += 10;
        if (!r.empty()) ++caught; else std::fprintf(stderr, "mutation survived: %s\n", m.what);
    }
    smt::configure_threat_cache(fake.base, w, l);
    const int total = static_cast<int>(sizeof mutations / sizeof mutations[0]);
    check(caught == total, "every mutation is caught");
    MH_DisableHook(target);
    MH_Uninitialize();
    std::printf("threat_cache_test: passed (%u AI call sites and the trigger, 40 days x 800 queries: %llu answers from the "
                "table; 3 forced entry collisions; 4 threads; multiplayer computes; %d of %d mutations caught)\n",
                l.site_count, static_cast<unsigned long long>(cached), caught, total);
    return 0;
}
