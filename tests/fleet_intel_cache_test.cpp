// Feature fleet_intel_cache (bit 2^29): the engine's intel lookup, extracted from the installed executable, runs here
// over fake countries laid out with the manifest's offsets, behind the production hook (MinHook on the relocated
// entry). Its trampoline gives the engine's own answers. Searches are the production scope entries around stand-in
// searches. A wrong offset in the manifest would make the cached answers differ from the engine's.
//
// Checked: inside a search every answer equals the engine's, to all 64 bits, for the country itself, listed owners,
// owners without a relation, shared and unshared intel, owners the database resolves and ones it does not, countries
// without intel of their own or whose intel expired, systems listed twice (the first wins), negative and empty
// sub-entries; the relation check and the expiry check run once per (country, owner) and per country; outside a search
// the engine runs every time; a nested search keeps the outer caches; the next search sees a changed world; two threads
// searching at once keep their own caches.
// Usage: fleet_intel_cache_test.exe <build-id> <fleet_intel_cache.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "fleet_intel_cache.hpp"
#include "relocated_routine.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok, const std::string& message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message.c_str()); std::exit(1); }
}
template <class T> static void put(unsigned char* object, std::size_t offset, T value) { std::memcpy(object + offset, &value, sizeof(value)); }
template <class T> static T get(const unsigned char* object, std::size_t offset) { T v; std::memcpy(&v, object + offset, sizeof(v)); return v; }

static smt::FleetIntelLayout L;
// Test-only fields, placed where the engine's layout leaves room: a relation's answer to its check, a country's index
// and its "intel expired" answer.
constexpr std::size_t relation_answer = 0x10, country_index = 0x3f00, country_expired = 0x3f04, country_size = 0x4000;
static std::atomic<long> relation_checks{0}, expiry_checks{0}, hash_finds{0};

static bool relation_check(unsigned char* relation) { ++relation_checks; return relation[relation_answer] != 0; }
static void* relation_vtable[32];
static bool expired(unsigned char* country) { ++expiry_checks; return country[country_expired] != 0; }
// The owner's intel table answers with its country's index in the high half, so all 64 bits are compared.
static std::uint64_t hash_find(unsigned char* table, std::int32_t system) {
    ++hash_finds;
    const unsigned char* country = table - L.owner_intel;
    return (std::uint64_t(get<std::uint32_t>(country, country_index)) << 32) | std::uint32_t(system * 3 + 1);
}

struct World {
    std::vector<std::vector<unsigned char>> countries, relations, systems, subs, selves, stale;
    std::vector<unsigned char> db, db_entries, null_country, default_relation;
    std::vector<std::uint32_t> ids;
    unsigned char* country(std::size_t i) { return countries[i].data(); }
};

static void relation_object(unsigned char* relation, bool check_answer, bool shared, std::mt19937_64& random) {
    void* vtable = relation_vtable;
    std::memcpy(relation, &vtable, 8);
    relation[relation_answer] = check_answer;
    std::uint32_t flags = static_cast<std::uint32_t>(random());
    flags = shared ? flags | (1u << L.shared_bit) : flags & ~(1u << L.shared_bit);
    put(relation, L.relation_flags, flags);
}

// `count` countries, each with relations to some of the others, its own per-system list, and a database entry
// (some countries are missing from the database, or listed under another generation).
static void build_world(World& w, std::size_t count, std::mt19937_64& random, unsigned char* self_relation, unsigned char** default_slot,
                  unsigned char** db_slot, unsigned char** null_slot) {
    w.countries.assign(count, std::vector<unsigned char>(country_size, 0));
    w.selves.assign(count, std::vector<unsigned char>(0x40, 0));
    w.relations.assign(count, {});
    w.systems.assign(count, {});
    w.subs.clear();
    w.stale.assign(count, std::vector<unsigned char>(country_size, 0));
    w.subs.reserve(count * 64);
    w.ids.resize(count);
    for (std::size_t i = 0; i < count; ++i) w.ids[i] = static_cast<std::uint32_t>(i + 1) | (std::uint32_t(random() % 3) << 24);
    w.db.assign(0x40, 0);
    w.db_entries.assign(16 * (count + 4), 0);
    put(w.db.data(), L.db_count, static_cast<std::uint32_t>(count + 2));
    put(w.db.data(), L.db_entries, w.db_entries.data());
    w.null_country.assign(country_size, 0);
    put(w.null_country.data(), country_index, 0xeeeeu);
    w.default_relation.assign(0x70, 0);
    relation_object(w.default_relation.data(), true, random() % 2, random);
    relation_object(self_relation, true, random() % 2, random);
    *default_slot = w.default_relation.data();
    *db_slot = w.db.data();
    *null_slot = w.null_country.data();
    for (std::size_t i = 0; i < count; ++i) {
        unsigned char* c = w.country(i);
        put(c, L.country_id, w.ids[i]);
        put(c, country_index, static_cast<std::uint32_t>(i + 1));
        put(w.selves[i].data(), L.self_id, w.ids[i]);
        put(c, L.self_object, w.selves[i].data());
        c[country_expired] = random() % 7 == 0;
        put(c, L.no_own_intel, std::int32_t(random() % 6 == 0));
        const std::size_t index = w.ids[i] & 0xffffff;
        // 0: missing from the database; 1: its slot holds a country of another generation; else listed.
        const auto roll = random() % 8;
        unsigned char* stale = w.stale[i].data();
        put(stale, L.country_id, w.ids[i] ^ (1u << 24));
        put(stale, country_index, static_cast<std::uint32_t>(0x500 + i));
        if (roll) put(w.db_entries.data(), index * 16 + 8, roll == 1 ? stale : c);
        // Relations: a random subset of the others, plus one owner id nobody has.
        auto& relations = w.relations[i];
        std::vector<std::uint32_t> owners;
        for (std::size_t j = 0; j < count; ++j) if (j != i && random() % 2) owners.push_back(w.ids[j]);
        owners.push_back(0x7abcdeu);
        relations.assign(0x70 * owners.size(), 0);
        for (std::size_t k = 0; k < owners.size(); ++k) {
            unsigned char* entry = relations.data() + 0x70 * k;
            put(entry, 0, owners[k]);
            relation_object(entry + L.relation_object, random() % 5 != 0, random() % 2, random);
        }
        put(c, L.relations_data, relations.data());
        put(c, L.relations_count, static_cast<std::int32_t>(owners.size()));
        // Systems 0..19, some listed twice with other values, some missing, some with no sub-entries or negative ones.
        auto& list = w.systems[i];
        std::vector<std::int32_t> keys;
        for (std::int32_t s = 0; s < 20; ++s) if (random() % 4) keys.push_back(s);
        for (int extra = 0; extra < 4; ++extra) keys.push_back(static_cast<std::int32_t>(random() % 20));
        list.assign(0x28 * keys.size(), 0);
        for (std::size_t k = 0; k < keys.size(); ++k) {
            unsigned char* entry = list.data() + 0x28 * k;
            put(entry, L.system_key, keys[k]);
            const int subs = static_cast<int>(random() % 4);
            w.subs.emplace_back(0x18 * (subs ? subs : 1), 0);
            for (int j = 0; j < subs; ++j) put(w.subs.back().data(), 0x18 * j + L.sub_value, static_cast<std::int32_t>(random() % 200) - 60);
            put(entry, L.subs_data, w.subs.back().data());
            put(entry, L.subs_count, std::int32_t(subs));
        }
        put(c, L.systems_data, list.data());
        put(c, L.systems_count, static_cast<std::int32_t>(keys.size()));
    }
}

struct Query { std::size_t country; std::int32_t system; std::uint32_t owner; };
static std::vector<Query> queries(const World& w, std::mt19937_64& random, std::size_t n) {
    std::vector<Query> out;
    for (std::size_t q = 0; q < n; ++q) {
        const std::size_t c = random() % w.countries.size();
        std::uint32_t owner;
        switch (random() % 5) {
        case 0: owner = w.ids[c]; break;                                        // itself
        case 1: owner = 0x7abcdeu; break;                                       // a relation, owner in no database
        case 2: owner = 0x123456u; break;                                       // no relation at all
        default: owner = w.ids[random() % w.ids.size()]; break;                 // another country
        }
        out.push_back({c, static_cast<std::int32_t>(random() % 24), owner});    // systems 20..23 are never listed
    }
    return out;
}

static unsigned char* hooked_entry = nullptr;
using Lookup = std::uint64_t (*)(unsigned char*, std::int32_t, std::uint32_t);
struct SearchWork { World* world; const std::vector<Query>* queries; std::vector<std::uint64_t>* answers; int nested; };
static thread_local SearchWork* current = nullptr;
static std::uint64_t stand_in_search(void* work, void*, void*, void*, void*, void*) {
    auto& job = *static_cast<SearchWork*>(work);
    const auto lookup = reinterpret_cast<Lookup>(hooked_entry);
    for (std::size_t i = 0; i < job.queries->size(); ++i) {
        const auto& q = (*job.queries)[i];
        (*job.answers)[i] = lookup(job.world->country(q.country), q.system, q.owner);
        if (job.nested && i == job.queries->size() / 2) {
            SearchWork inner{job.world, job.queries, new std::vector<std::uint64_t>(job.queries->size()), 0};
            smt::intel_search_entries[1](&inner, nullptr, nullptr, nullptr, nullptr, nullptr);
            delete inner.answers;
        }
    }
    return 0x5eac4;
}
static std::vector<std::uint64_t> engine_answers(World& w, const std::vector<Query>& qs) {
    std::vector<std::uint64_t> out;
    for (const auto& q : qs) out.push_back(smt::original_intel_lookup(w.country(q.country), q.system, q.owner));
    return out;
}

int main(int argc, char** argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: fleet_intel_cache_test <build-id> <fleet_intel_cache.bin>\n"); return 2; }
    const auto* build = smt::find_build_id(argv[1]);
    check(build && build->fleet_intel_cache.lookup.size, "the build offers fleet_intel_cache");
    L = build->fleet_intel_cache;
    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open fixture");
    char magic[8];
    std::uint32_t size = 0, count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && std::memcmp(magic, "SMTFIC01", 8) == 0, "fixture magic");
    check(std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size == L.lookup.size, "fixture header");
    std::vector<unsigned char> code(size);
    check(std::fread(code.data(), 1, size, input) == size && smt::routine_matches(L.lookup, code.data(), size), "the fixture is the reviewed lookup");
    std::vector<relocated::External> externals;
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
              std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1, "external");
        externals.push_back(e);
    }
    std::fclose(input);
    relation_vtable[L.relation_check_slot / 8] = reinterpret_cast<void*>(&relation_check);

    relocated::Routine routine;
    routine.bind(L.hash_find_rva, reinterpret_cast<const void*>(&hash_find));
    routine.bind(L.own_intel_expired_rva, reinterpret_cast<const void*>(&expired));
    unsigned char* self_relation = routine.data(L.self_relation_rva);
    auto** default_slot = reinterpret_cast<unsigned char**>(routine.data(L.default_relation_rva));
    auto** db_slot = reinterpret_cast<unsigned char**>(routine.data(L.country_db_rva));
    auto** null_slot = reinterpret_cast<unsigned char**>(routine.data(L.null_country_rva));
    hooked_entry = routine.load(code.data(), code.size(), L.lookup.rva, externals);
    smt::configure_fleet_intel_cache(L, {self_relation, default_slot, db_slot, null_slot, &hash_find, &expired});
    check(MH_Initialize() == MH_OK && MH_CreateHook(hooked_entry, reinterpret_cast<void*>(&smt::intel_lookup_entry),
                                                    reinterpret_cast<void**>(&smt::original_intel_lookup)) == MH_OK &&
          MH_EnableHook(hooked_entry) == MH_OK, "hook the relocated lookup");
    smt::original_intel_searches[0] = smt::original_intel_searches[1] = &stand_in_search;

    std::mt19937_64 random(20261126);
    World world;
    long total_queries = 0, engine_checks = 0, cached_checks = 0;
    for (int round = 0; round < 40; ++round) {
        build_world(world, 3 + random() % 6, random, self_relation, default_slot, db_slot, null_slot);
        const auto qs = queries(world, random, 400);
        relation_checks = 0;
        expiry_checks = 0;
        const auto expected = engine_answers(world, qs);
        const long engine_round = relation_checks;
        engine_checks += engine_round;
        // Outside a search the hook hands every call to the engine.
        relation_checks = 0;
        const auto lookup = reinterpret_cast<Lookup>(hooked_entry);
        for (std::size_t i = 0; i < qs.size(); ++i)
            check(lookup(world.country(qs[i].country), qs[i].system, qs[i].owner) == expected[i], "outside a search: the engine's answer");
        check(relation_checks == engine_round, "outside a search the engine runs for every call");
        // Inside a search: the engine's answers, with each check once.
        relation_checks = 0;
        expiry_checks = 0;
        std::vector<std::uint64_t> answers(qs.size());
        SearchWork work{&world, &qs, &answers, round % 4 == 0};
        check(smt::intel_search_entries[round % 2](&work, nullptr, nullptr, nullptr, nullptr, nullptr) == 0x5eac4,
              "the search's own return value comes back");
        for (std::size_t i = 0; i < qs.size(); ++i)
            check(answers[i] == expected[i], "round " + std::to_string(round) + " query " + std::to_string(i) + ": cached " +
                                             std::to_string(answers[i]) + " vs engine " + std::to_string(expected[i]));
        std::size_t pairs = 0;
        for (std::size_t c = 0; c < world.countries.size(); ++c) {
            std::vector<std::uint32_t> seen;
            for (const auto& q : qs) if (q.country == c && std::find(seen.begin(), seen.end(), q.owner) == seen.end()) seen.push_back(q.owner);
            pairs += seen.size();
        }
        check(static_cast<std::size_t>(relation_checks) <= pairs, "one relation check per (country, owner) in a search, nested or not");
        check(static_cast<std::size_t>(expiry_checks) <= world.countries.size(), "one expiry check per country in a search");
        cached_checks += relation_checks;
        total_queries += static_cast<long>(qs.size());
    }

    // The next search sees a changed world: every relation's shared bit flipped, every expiry answer flipped.
    {
        build_world(world, 6, random, self_relation, default_slot, db_slot, null_slot);
        const auto qs = queries(world, random, 300);
        std::vector<std::uint64_t> first(qs.size()), second(qs.size());
        SearchWork a{&world, &qs, &first, 0};
        smt::intel_search_entries[0](&a, nullptr, nullptr, nullptr, nullptr, nullptr);
        for (std::size_t i = 0; i < world.countries.size(); ++i) {
            world.country(i)[country_expired] ^= 1;
            for (std::size_t k = 0; k < world.relations[i].size() / 0x70; ++k) {
                unsigned char* relation = world.relations[i].data() + 0x70 * k + L.relation_object;
                put(relation, L.relation_flags, get<std::uint32_t>(relation, L.relation_flags) ^ (1u << L.shared_bit));
            }
        }
        const auto expected = engine_answers(world, qs);
        SearchWork b{&world, &qs, &second, 0};
        smt::intel_search_entries[0](&b, nullptr, nullptr, nullptr, nullptr, nullptr);
        check(second == expected && second != first, "the next search sees the changed world");
    }

    // Two threads searching at once, each over its own world.
    {
        // One world (the image's globals are one set), two threads with their own queries and caches.
        World two;
        std::mt19937_64 r1(1), r2(2);
        build_world(two, 5, r2, self_relation, default_slot, db_slot, null_slot);
        const auto q1 = queries(two, r1, 2000), q2 = queries(two, r2, 2000);
        const auto e1 = engine_answers(two, q1), e2 = engine_answers(two, q2);
        std::atomic<int> wrong{0};
        auto worker = [&](const std::vector<Query>* qs, const std::vector<std::uint64_t>* expected, int which) {
            for (int i = 0; i < 20; ++i) {
                std::vector<std::uint64_t> answers(qs->size());
                SearchWork work{&two, qs, &answers, 0};
                smt::intel_search_entries[which](&work, nullptr, nullptr, nullptr, nullptr, nullptr);
                if (answers != *expected) ++wrong;
            }
        };
        std::thread a(worker, &q1, &e1, 0), b(worker, &q2, &e2, 1);
        a.join();
        b.join();
        check(wrong == 0, "two threads searching at once get the engine's answers");
    }
    MH_DisableHook(hooked_entry);
    MH_Uninitialize();
    std::printf("fleet intel cache: %ld queries in 40 worlds equal the engine's; relation checks %ld in the engine, %ld cached; "
                "%llu searches, %llu cached answers\n", total_queries, engine_checks, cached_checks,
                static_cast<unsigned long long>(smt::fleet_intel_searches()), static_cast<unsigned long long>(smt::fleet_intel_cached_answers()));
    return 0;
}
