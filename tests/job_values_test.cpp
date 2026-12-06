// Feature job_values (second word, bit 14): the AI's construction-currency guard, extracted from the installed
// executable and run for real at its own RVA in a fake image, with its own unwind data registered, over a model empire:
// a minister, its country (the stock of the currency, its income and balance), the AI it queues on, planets and jobs in
// their registries (with ids that are not there: the null planet and the null job), job types and the resource
// database. The job routine is a model that only reads the type, the planet, the country and the multiplier and adds
// its values into the record the guard built; the table constructor is a model over a counting allocator whose slot 2
// frees; the command check and the queue log the commands; the reduced-slots routine sums each planet's lowered jobs.
// When the guard frees a record's second table, the allocator's free hashes the whole record (three counters, both
// tables, the fourth counter and the flag) into the trace, so a served record is compared whole, not only the value
// the guard reads.
//
// The same seeded world runs the same guard calls with the engine alone and behind the feature (the two forks' runs
// and the two redirected calls). After every call the commands checked and queued, the records and the AI's flag must
// be the same:
//   - both loops (lowering and raising), the planets left at their first queued command;
//   - serving every pass, with the lean passes, and every pass engine-checked (nothing served; every record compared);
//   - outside a country's AI update and with the script profiler's flag set: each guard is the engine's alone;
//   - below the fork's minimum: the engine's alone;
//   - under sabotage: the command check changes a later planet's values inside the loop, which no rule of the feature
//     expects; the engine check sees it, the feature ends with a line naming the job, and the guards still equal the
//     engine's;
//   - eight threads planning at once, each inside its own AI update with its own minister and AI: each thread's guard
//     calls equal the engine's.
// Every table built is freed: the allocator's count of live tables returns to zero after each guard.
// Usage: job_values_test.exe <build-id> <job_values.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_weight_cache.hpp"
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "job_values.hpp"
#include "mid_hook.hpp"
#include "offload.hpp"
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

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
using namespace smt::job_values_shape;

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code {
    std::uint64_t rva = 0;
    std::vector<unsigned char> bytes, unwind;
    std::uint32_t begin = 0, end = 0, unwind_rva = 0;
    std::vector<External> externals;
};
enum { guard_code, value_code, init_code, reduced_code, code_count };

static const smt::JobValuesLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;
static Code code[code_count];

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page ----------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000;
static int stubs_placed = 0;
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    unsigned char* p = image + rva;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    p[0] = 0xe9; std::memcpy(p + 1, &rel, 4);
}
// The callee, or the global, of the instruction at `offset` of the guard (the offsets are the reviewed shape's).
static std::uint64_t external_at(std::uint32_t offset, std::uint32_t kind) {
    for (const auto& e : code[guard_code].externals)
        if (e.offset == offset && (kind == 2 ? e.kind == 2 : e.kind <= 1)) return e.target;
    check(false, "the guard has the external the test names");
    return 0;
}

// ---- the world: one arena, laid out again from the same seed for every run, so every run meets the same addresses ---
constexpr std::size_t arena_size = 8u << 20;
static unsigned char* arena = nullptr;
static std::size_t arena_used = 0;
static unsigned char* take(std::size_t size) {
    size = (size + 15) & ~std::size_t{15};
    check(arena_used + size <= arena_size, "room in the arena");
    unsigned char* p = arena + arena_used;
    arena_used += size;
    std::memset(p, 0, size);
    return p;
}

constexpr std::int32_t resources = 12, currency = 3;    // the tables' length, and the currency's index in them
constexpr int planet_capacity = 48, type_count = 9;
constexpr std::size_t planet_size = 0x200, planet_salt = 0x100, planet_ok = 0x104;
constexpr std::size_t job_size = 0x120, job_cap = 0x100, job_level = 0x110;
constexpr std::size_t type_size = 0x100, type_seed = 0x80, type_lowerable = 0x84;
static std::mt19937_64 rng;
static std::int64_t pick(std::int64_t lo, std::int64_t hi) { return std::uniform_int_distribution<std::int64_t>(lo, hi)(rng); }

static unsigned char* planets[planet_capacity];
static unsigned char* types[type_count];
static std::vector<unsigned char*> jobs;
static unsigned char *country = nullptr, *planet_ids = nullptr, *planet_registry = nullptr, *job_registry = nullptr,
                     *null_planet = nullptr, *null_job = nullptr, *null_type = nullptr, *resource_db = nullptr,
                     *currency_object = nullptr, *stock_vector = nullptr, *stock_data = nullptr, *gate = nullptr,
                     *balance_source = nullptr;
static std::int32_t planets_listed = 0;
static std::int64_t income = 0, balance = 0;
static bool sabotage = false;

// Per planning thread: its minister and AI (the guard writes the AI's flags), its trace, its commands' arena.
struct Planner {
    unsigned char minister[0x40]{};
    unsigned char ai[0x600]{};
    void* ai_vtable[8]{};
};
static thread_local Planner* me = nullptr;
static thread_local std::uint64_t log_hash = 0;
static void note(std::uint64_t value) { log_hash = (log_hash ^ value) * 0x100000001b3ull; }

static std::atomic<std::uint64_t> calls{0}, cache_window_calls{0}, live_tables{0};

static std::uint32_t mix(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
    std::uint32_t h = a * 0x9e3779b1u ^ b * 0x85ebca77u ^ c * 0xc2b2ae3du ^ d * 0x27d4eb2fu;
    h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12;
    return h;
}

// ---- the allocator: slot 1 allocates, slot 2 frees. A table's data carries its table's address and which of the
// record's two tables it is, so the free can find the record. --------------------------------------------------------
struct Block { unsigned char* table; std::uint64_t which; };
static void* allocator_vtable[4];
static unsigned char allocator_object[16];
static void* table_alloc(void*, std::size_t bytes) {
    auto* block = static_cast<unsigned char*>(std::calloc(1, bytes + sizeof(Block)));
    check(block != nullptr, "the allocator allocates");
    live_tables.fetch_add(1, std::memory_order_relaxed);
    return block + sizeof(Block);
}
static void hash_record(const unsigned char* record) {
    note(get<std::uint64_t>(record + out_first));
    note(get<std::uint64_t>(record + out_second));
    note(get<std::uint64_t>(record + out_third));
    note(get<std::uint64_t>(record + out_fourth));
    note(record[out_flag]);
    for (const std::size_t table : {out_table1, out_table2}) {
        const unsigned char* header = get<const unsigned char*>(record + table);
        const auto* data = get<const std::int64_t*>(header + header_data);
        const std::int32_t length = get<std::int32_t>(header + header_length);
        note(static_cast<std::uint64_t>(length));
        for (std::int32_t k = 0; k < length; ++k) note(static_cast<std::uint64_t>(data[k]));
    }
}
// Slot 2. Called by the guard after every job (its second table first), and by the feature's workers for their own
// records. When the guard frees a record's second table, the whole record goes into the trace.
static void __attribute__((noinline)) table_free(void*, void* data) {
    check(data != nullptr, "the guard frees only a table that holds data");
    const auto from = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
    const auto guard = reinterpret_cast<std::uintptr_t>(image + L->guard.rva);
    auto* block = static_cast<unsigned char*>(data) - sizeof(Block);
    const Block b = get<Block>(block);
    if (from >= guard && from < guard + L->guard.size && b.which == 2) {
        const unsigned char* record = b.table - out_table2;
        check(get<std::int32_t>(get<const unsigned char*>(record + out_table1) + header_length) == resources,
              "the guard's first table is still whole when it frees the second");
        hash_record(record);
    }
    live_tables.fetch_sub(1, std::memory_order_relaxed);
    std::free(block);
}
// The table constructor: [table] points to its header at table + 8 (data, capacity, length, allocator), the data
// zeroed to the resource database's count. Which table of the guard's record it builds is told by the guard's call
// site (its first at +0x45c and +0x755, its second right after); a table the feature's workers build is neither.
static unsigned char* __attribute__((noinline)) model_table_init(unsigned char* table) {
    const auto from = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0)) -
                      reinterpret_cast<std::uintptr_t>(image + L->guard.rva);
    const std::uint64_t which = from == 0x461 || from == 0x75a ? 1 : from == 0x46a || from == 0x763 ? 2 : 0;
    unsigned char* header = table + 8;
    const std::int32_t length = get<std::int32_t>(get<const unsigned char*>(image + L->resource_database_global_rva) + 0x64);
    auto* data = static_cast<unsigned char*>(table_alloc(nullptr, sizeof(std::int64_t) * length));
    put<Block>(data - sizeof(Block), Block{table, which});
    put<unsigned char*>(table, header);
    put<unsigned char*>(header + header_data, data);
    put<std::int32_t>(header + header_capacity, length);
    put<std::int32_t>(header + header_length, length);
    put<unsigned char*>(header + header_allocator, allocator_object);
    return table;
}

// ---- the job routine: a model that reads the type, the planet's salt and the country, and adds into the record ------
static std::int64_t value_of(std::uint32_t h, int k) {
    const std::uint32_t g = mix(h, static_cast<std::uint32_t>(k), 0x51, 0x77);
    if (k == currency) {
        switch (g % 5) {
        case 0: return -static_cast<std::int64_t>(g % 300000);       // earns the currency
        case 1: return 0;
        case 2: return 1000000 + static_cast<std::int64_t>(g % 900000);   // costs more than the raising loop allows
        default: return 1 + static_cast<std::int64_t>(g % 600000);   // costs it
        }
    }
    return static_cast<std::int64_t>(g % 2000000) - 1000000;
}
static void* model_value(const unsigned char* type, std::int64_t multiplier_asked, const unsigned char* who,
                         const unsigned char* planet, const unsigned char* scope, unsigned char* record) {
    calls.fetch_add(1, std::memory_order_relaxed);
    if (smt::ai_cache_update()) cache_window_calls.fetch_add(1, std::memory_order_relaxed);
    check(multiplier_asked == multiplier && scope == planet + planet_scope && who == country,
          "the guard asks a job at 1.0, for its country, on the planet's scope");
    for (const std::size_t table : {out_table1, out_table2})
        check(get<std::int32_t>(get<unsigned char*>(record + table) + header_length) == resources,
              "a record's tables are the database's length");
    const std::uint32_t h = mix(get<std::uint32_t>(type + type_seed), get<std::uint32_t>(planet + planet_salt),
                                get<std::uint32_t>(who + 0x20), get<std::uint32_t>(planet + planet_id));
    put<std::int64_t>(record + out_first, get<std::int64_t>(record + out_first) + (h % 1000));
    put<std::int64_t>(record + out_second, get<std::int64_t>(record + out_second) + (h % 777) * 100);
    put<std::int64_t>(record + out_third, get<std::int64_t>(record + out_third) - static_cast<std::int64_t>(h % 51));
    put<std::int64_t>(record + out_fourth, get<std::int64_t>(record + out_fourth) + (h >> 20));
    record[out_flag] = static_cast<unsigned char>(record[out_flag] | ((h >> 7) & 1));
    for (const std::size_t table : {out_table1, out_table2}) {
        auto* data = get<std::int64_t*>(get<unsigned char*>(record + table) + header_data);
        for (int k = 0; k < resources; ++k) data[k] += value_of(h + (table == out_table2 ? 0x1000u : 0u), k);
    }
    return record;
}

// ---- the guard's other callees ---------------------------------------------------------------------------------------
[[noreturn]] static void stub_trap() { check(false, "the guard called a routine the model world does not answer"); std::_Exit(1); }
static unsigned char* stub_country(const unsigned char* minister) {
    check(minister == me->minister, "the guard asks its minister's country");
    return country;
}
static unsigned char* stub_currency(const unsigned char* database, const void*) {
    check(database == resource_db, "the currency is looked up in the resource database");
    return currency_object;
}
static std::int64_t* stub_income(const unsigned char* resource, std::int64_t* out, const unsigned char* who) {
    check(resource == currency_object && who == country, "the income of the currency");
    *out = income;
    return out;
}
static std::int64_t* stub_balance(const void*, std::int64_t* out, const unsigned char* resource) {
    check(resource == currency_object, "the balance of the currency");
    *out = balance;
    return out;
}
static std::uint8_t gate_open(const void*) { return 1; }
static void* ai_of(const void*) { return me->ai; }
// The command check: reads the command, logs it, answers by its job. Under sabotage it changes the salt of a planet
// later in the list, inside the loop, which no rule of the feature expects.
static std::uint8_t stub_check(const unsigned char* command, std::uint8_t why) {
    check(why == 0, "the guard checks a command without a reason");
    const std::uint32_t job = get<std::uint32_t>(command + 0x24);
    note(0xc0000000ull | job);
    note(get<std::uint64_t>(command + 0x28));
    if (sabotage) {
        unsigned char* later = planets[(job * 7 + 5) % planet_capacity];
        put<std::uint32_t>(later + planet_salt, get<std::uint32_t>(later + planet_salt) + 1);
    }
    return mix(job, 0x0c, 0x4e, get<std::uint32_t>(command + 0x20)) % 5 != 0;
}
static void* stub_new(std::size_t size) { return std::calloc(1, size); }     // the planning threads allocate at once
static void stub_queue(const unsigned char* ai, const unsigned char* command) {
    check(ai == me->ai, "the command is queued on the minister's AI");
    note(0x9000000000ull | get<std::uint32_t>(command + 0x24));
    note(get<std::uint64_t>(command + 0x28));
    note(get<std::uint32_t>(command + 0x20));
}
// The reduced-slots routine: the planet's lowered jobs, summed (it only reads).
static std::int64_t* stub_reduced(const unsigned char* planet, std::int64_t* out) {
    *out = 0;
    const auto* ids = get<const std::uint32_t*>(planet + planet_jobs);
    const std::int32_t n = get<std::int32_t>(planet + planet_job_count);
    for (std::int32_t j = 0; j < n; ++j)
        for (unsigned char* job : jobs)
            if (get<std::uint32_t>(job + job_id) == ids[j] &&
                get<std::uint32_t>(get<unsigned char*>(job + job_type) + type_lowerable))
                *out += get<std::int64_t>(job + job_cap) - get<std::int64_t>(job + job_level);
    return out;
}

static void* planet_vtable[4];
static std::uint8_t planet_valid_model(const unsigned char* object) { return object[planet_ok - planet_valid]; }
static void* gate_vtable[24];

// A registry: 16-byte entries at +0x18 (the object at +8), their count at +0x20.
static unsigned char* new_registry(std::uint32_t capacity) {
    unsigned char* r = take(0x40);
    put<unsigned char*>(r + registry_entries, take(16 * capacity));
    put<std::uint32_t>(r + registry_count, capacity);
    return r;
}
static void enter(unsigned char* registry, std::uint32_t id, unsigned char* object) {
    put<unsigned char*>(get<unsigned char*>(registry + registry_entries) + 16 * (id & id_mask) + 8, object);
}

static void build_world(std::uint64_t seed, int planet_count) {
    arena_used = 0;
    rng.seed(seed);
    log_hash = 0;
    jobs.clear();
    resource_db = take(0x100);
    put<std::int32_t>(resource_db + 0x64, resources);
    currency_object = take(0x40);
    put<std::int32_t>(currency_object + 8, currency);
    put<unsigned char*>(image + L->resource_database_global_rva, resource_db);
    null_type = take(type_size);
    put<std::uint32_t>(null_type + type_seed, 0x7777);
    std::memcpy(null_type + type_key, "job_null", 8);
    put<std::uint64_t>(null_type + type_key + 0x10, 8);
    put<std::uint64_t>(null_type + type_key + 0x18, 15);
    for (int t = 0; t < type_count; ++t) {
        types[t] = take(type_size);
        put<std::uint32_t>(types[t] + type_seed, 0x1000u + static_cast<std::uint32_t>(t) * 31u);
        put<std::uint32_t>(types[t] + type_lowerable, t % 3 != 0);
        std::memcpy(types[t] + type_key, "job_model", 9);
        put<std::uint64_t>(types[t] + type_key + 0x10, 9);
        put<std::uint64_t>(types[t] + type_key + 0x18, 15);
    }
    planet_registry = new_registry(0x400);
    job_registry = new_registry(0x2000);
    null_planet = take(planet_size);
    put<void**>(null_planet + planet_valid, planet_vtable);
    null_planet[planet_ok] = 0;
    null_job = take(job_size);
    put<unsigned char*>(null_job + job_type, null_type);
    std::uint32_t next_job = 0x10;
    for (int k = 0; k < planet_capacity; ++k) {
        unsigned char* p = take(planet_size);
        put<void**>(p + planet_valid, planet_vtable);
        const std::uint32_t id = 0x20u + static_cast<std::uint32_t>(k);
        put<std::uint32_t>(p + planet_id, id);
        put<std::uint32_t>(p + planet_salt, static_cast<std::uint32_t>(pick(0, 1 << 20)));
        p[planet_ok] = k % 11 != 7;                               // a few planets are not valid
        put<std::int32_t>(p + planet_populated, k % 13 == 5 ? 0 : static_cast<std::int32_t>(pick(1, 40)));
        const int n = static_cast<int>(pick(3, 9));
        auto* ids = reinterpret_cast<std::uint32_t*>(take(4 * 12));
        for (int j = 0; j < n; ++j) {
            if (j == 2 && k % 5 == 1) { ids[j] = 0x1ffe; continue; }     // a job id the registry does not hold
            unsigned char* job = take(job_size);
            const std::uint32_t jid = next_job++;
            put<std::uint32_t>(job + job_id, jid);
            put<unsigned char*>(job + job_type, types[pick(0, type_count - 1)]);
            put<std::int64_t>(job + job_cap, 100000 * pick(2, 6));
            put<std::int64_t>(job + job_level, 100000 * pick(0, 6));
            enter(job_registry, jid, job);
            jobs.push_back(job);
            ids[j] = jid;
        }
        put<std::uint32_t*>(p + planet_jobs, ids);
        put<std::int32_t>(p + planet_job_count, n);
        enter(planet_registry, id, p);
        planets[k] = p;
    }
    put<unsigned char*>(image + L->planet_registry_global_rva, planet_registry);
    put<unsigned char*>(image + L->null_planet_global_rva, null_planet);
    put<unsigned char*>(image + L->job_registry_global_rva, job_registry);
    put<unsigned char*>(image + L->null_job_global_rva, null_job);
    country = take(0x3500);
    put<std::uint32_t>(country + 0x20, 0x31);
    put<std::int32_t>(country + 0x3400, 10);
    stock_data = take(8 * resources);
    stock_vector = take(0x20);
    put<unsigned char*>(stock_vector, stock_data);
    put<std::int32_t>(stock_vector + 0xc, resources);
    put<unsigned char*>(country + 0x2790, stock_vector);
    gate = take(0x20);
    put<void**>(gate, gate_vtable);
    put<unsigned char*>(country + 0x2f00, gate);
    planet_ids = take(4 * (planet_capacity + 8));
    planets_listed = planet_count;
    for (int k = 0; k < planet_count; ++k)
        put<std::uint32_t>(planet_ids + 4 * k, k % 17 == 9 ? 0x3ff : 0x20u + static_cast<std::uint32_t>(k));   // 0x3ff: not there
    put<unsigned char*>(country + country_planets, planet_ids);
    put<std::int32_t>(country + country_planet_count, planet_count);
}

// The guard's inputs for one call: the lowering loop when `lower`, else the raising loop.
static void set_economy(bool lower) {
    // The target is the minimum target (the empire size multiplier is zero): 10.0.
    put<std::int64_t>(stock_data + 8 * currency, lower ? 500000 : 2000000);
    income = 400000;                       // three quarters of it: 3.0
    balance = lower ? 100000 : 500000;
}

static void between_calls(int pass) {
    if (pass % 2 == 1) put<std::uint32_t>(planets[pick(0, planet_capacity - 1)] + planet_salt, static_cast<std::uint32_t>(pick(0, 1 << 20)));
    if (pass % 5 == 2) put<std::uint32_t>(country + 0x20, static_cast<std::uint32_t>(pick(0x30, 0x40)));
    if (pass % 7 == 3) {                    // the planets' order changes
        for (int k = planets_listed - 1; k > 0; --k) {
            const int j = static_cast<int>(pick(0, k));
            const std::uint32_t a = get<std::uint32_t>(planet_ids + 4 * k), b = get<std::uint32_t>(planet_ids + 4 * j);
            put<std::uint32_t>(planet_ids + 4 * k, b);
            put<std::uint32_t>(planet_ids + 4 * j, a);
        }
    }
    if (pass % 4 == 1) {                    // lowered jobs come and go
        unsigned char* job = jobs[static_cast<std::size_t>(pick(0, static_cast<std::int64_t>(jobs.size()) - 1))];
        put<std::int64_t>(job + job_level, 100000 * pick(0, 6));
    }
    // Below the fork's minimum, right after a loop that forked: the country lists its first three planets, and every
    // planet's values change. A pass kept from the last loop would serve them stale.
    if (pass == 50 && planets_listed >= 24) {
        put<std::int32_t>(country + country_planet_count, 3);
        for (int k = 0; k < planet_capacity; ++k)
            put<std::uint32_t>(planets[k] + planet_salt, get<std::uint32_t>(planets[k] + planet_salt) + 1);
    }
    if (pass == 51 && planets_listed >= 24) put<std::int32_t>(country + country_planet_count, planets_listed);
}

using Guard = void (*)(unsigned char* minister);
static void guard_once() { reinterpret_cast<Guard>(image + L->guard.rva)(me->minister); }
static std::uintptr_t guard_in_update(void*) { guard_once(); return 0; }

static void new_planner(Planner& p) {
    std::memset(&p, 0, sizeof p);
    for (auto& slot : p.ai_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    p.ai_vtable[6] = reinterpret_cast<void*>(&ai_of);
    put<void**>(p.minister + 0x30, p.ai_vtable);              // the object at [minister + 8]: its vtable
    put<unsigned char*>(p.minister + 8, p.minister + 0x30);
}

// One guard call, inside a country's AI update or outside every update; then the AI's flags into the trace. The
// lowering loop needs the AI's flag 0x1000 set; the raising loop clears it. `loop` -1 sets the economy for the pass
// (two lowering calls, then a raising one); 0 and 1 keep the economy as it is set (threads at once) and say which loop.
static std::uint64_t run_one(bool in_update, int pass, int loop = -1) {
    const bool lower = loop < 0 ? pass % 3 != 2 : loop == 0;
    if (loop < 0) set_economy(lower);
    put<std::uint32_t>(me->ai + 0x560, lower ? 0x1000u : 0x1003u);
    const std::uint64_t before = live_tables.load();
    if (in_update) {
        smt::country_ai_update_entry(nullptr);      // the window's engine routine is guard_in_update
    } else {
        guard_once();
    }
    note(get<std::uint32_t>(me->ai + 0x560));
    check(live_tables.load() == before, "every table built during the guard is freed");
    return log_hash;
}

static std::vector<std::uint64_t> run_guards(std::uint64_t seed, int planet_count, int count, bool in_update = true) {
    build_world(seed, planet_count);
    std::vector<std::uint64_t> trace;
    for (int pass = 0; pass < count; ++pass) {
        between_calls(pass);
        trace.push_back(run_one(in_update, pass));
    }
    return trace;
}
static void same(const std::vector<std::uint64_t>& engine, const std::vector<std::uint64_t>& feature, const char* what) {
    check(engine.size() == feature.size(), "the runs have the same number of guard calls");
    for (std::size_t pass = 0; pass < engine.size(); ++pass)
        if (engine[pass] != feature[pass]) {
            std::fprintf(stderr, "guard call %zu differs from the engine's (%s)\n", pass, what);
            check(false, "a guard behind the hooks ends in another state than the engine's");
        }
}

static std::vector<std::string> lines;
static void keep_line(const char* line) noexcept { try { lines.emplace_back(line); } catch (...) {} }
static bool logged(const char* text) {
    for (const std::string& line : lines)
        if (line.find(text) != std::string::npos) return true;
    return false;
}

static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
        info->ExceptionRecord->ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    std::fprintf(stderr, "FAIL: fault %#lx at %s %#llx\n", info->ExceptionRecord->ExceptionCode,
                 image && at >= base && at < base + image_size ? "RVA" : "address",
                 static_cast<unsigned long long>(image && at >= base && at < base + image_size ? at - base : at));
    std::fflush(stderr);
    std::_Exit(1);
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(0, &report_fault);
    check(argc == 3, "usage: job_values_test <build-id> <job_values.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::job_values)) != 0, "the build offers job_values");
    L = &build->job_values;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private job values fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTJOB01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == code_count, "fixture header");
    for (auto& c : code) {
        std::uint32_t size = 0, unwind_size = 0, externals = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size, "routine bytes");
        check(std::fread(&c.begin, 4, 1, input) == 1 && std::fread(&c.end, 4, 1, input) == 1 &&
              std::fread(&c.unwind_rva, 4, 1, input) == 1 && std::fread(&unwind_size, 4, 1, input) == 1, "unwind entry");
        c.unwind.resize(unwind_size);
        check(std::fread(c.unwind.data(), 1, unwind_size, input) == unwind_size && std::fread(&externals, 4, 1, input) == 1,
              "unwind data");
        c.externals.resize(externals);
        for (auto& e : c.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
                  "external");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[code_count] = {&L->guard, &L->job_value, &L->table_init, &L->reduced_slots};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()) &&
              code[k].begin == code[k].rva, "fixture routines are the build's routines, each with its own unwind entry");
    check(code[guard_code].end == code[guard_code].rva + code[guard_code].bytes.size(), "the guard is one chunk");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    arena = static_cast<unsigned char*>(VirtualAlloc(nullptr, arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image != nullptr && arena != nullptr, "allocate the fake image and the world");
    for (const auto& c : code) {
        std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
        std::memcpy(image + c.unwind_rva, c.unwind.data(), c.unwind.size());
    }
    check(external_at(0x490, 0) == L->job_value.rva && external_at(0x791, 0) == L->job_value.rva &&
          external_at(0x45c, 0) == L->table_init.rva && external_at(0x6e0, 0) == L->reduced_slots.rva,
          "the guard calls the reviewed job routine, constructor and reduced-slots routine");
    check(smt::job_values_routines_match(image, *L), "the fake image holds the reviewed routines, the runs and the calls");

    // Every direct callee is a trap, except the ones the model world answers.
    const std::uint64_t get_country = external_at(0x20, 0), get_currency = external_at(0x3a, 0),
                        get_income = external_at(0x1b1, 0), get_balance = external_at(0x268, 0),
                        check_command = external_at(0x50a, 0), new_command = external_at(0x584, 0),
                        queue_command = external_at(0x5c9, 0);
    std::vector<std::uint64_t> stubbed;
    for (const auto& e : code[guard_code].externals) {
        if (e.kind > 1) continue;
        bool seen = false;
        for (const auto s : stubbed) seen |= s == e.target;
        if (seen) continue;
        stubbed.push_back(e.target);
        const void* function = e.target == L->job_value.rva ? reinterpret_cast<const void*>(&model_value)
                             : e.target == L->table_init.rva ? reinterpret_cast<const void*>(&model_table_init)
                             : e.target == L->reduced_slots.rva ? reinterpret_cast<const void*>(&stub_reduced)
                             : e.target == get_country ? reinterpret_cast<const void*>(&stub_country)
                             : e.target == get_currency ? reinterpret_cast<const void*>(&stub_currency)
                             : e.target == get_income ? reinterpret_cast<const void*>(&stub_income)
                             : e.target == get_balance ? reinterpret_cast<const void*>(&stub_balance)
                             : e.target == check_command ? reinterpret_cast<const void*>(&stub_check)
                             : e.target == new_command ? reinterpret_cast<const void*>(&stub_new)
                             : e.target == queue_command ? reinterpret_cast<const void*>(&stub_queue)
                             : reinterpret_cast<const void*>(&stub_trap);
        place_stub(e.target, function);
    }
    planet_vtable[1] = reinterpret_cast<void*>(&planet_valid_model);
    for (auto& slot : gate_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    gate_vtable[0x88 / 8] = reinterpret_cast<void*>(&gate_open);
    allocator_vtable[1] = reinterpret_cast<void*>(&table_alloc);
    allocator_vtable[2] = reinterpret_cast<void*>(&table_free);
    put<void**>(allocator_object, allocator_vtable);
    // The defines: the empire size multiplier zero, so the target is the minimum target, 10.0; the months of cover; the
    // default stock; the balance's other source.
    put<std::int64_t>(image + external_at(0x55, 2), 0);
    put<std::int64_t>(image + external_at(0xf7, 2), 1000000);
    put<std::int64_t>(image + external_at(0x280, 2), 300000);
    put<std::int64_t>(image + external_at(0x19d, 2), 0);
    balance_source = static_cast<unsigned char*>(std::calloc(1, 0x40));
    put<unsigned char*>(image + external_at(0x250, 2), balance_source);
    static RUNTIME_FUNCTION table_entry;
    table_entry = {code[guard_code].begin, code[guard_code].end, code[guard_code].unwind_rva};
    check(RtlAddFunctionTable(&table_entry, 1, reinterpret_cast<DWORD64>(image)) != FALSE, "register the fake image's unwind data");
    FlushInstructionCache(GetCurrentProcess(), image, image_size);

    static Planner main_planner;
    new_planner(main_planner);
    me = &main_planner;
    constexpr std::uint64_t seed = 0x10b5;
    constexpr int planet_count = 40, passes = 120;
    smt::set_offload_log(&keep_line);
    smt::allow_offload_without_guard_for_tests(true);
    smt::start_offload(0);
    smt::original_country_ai_update = &guard_in_update;

    // 1. The engine alone.
    calls = 0;
    cache_window_calls = 0;
    const std::vector<std::uint64_t> engine = run_guards(seed, planet_count, passes);
    const std::uint64_t engine_calls = calls.load();
    check(cache_window_calls.load() == engine_calls, "inside the update the engine's calls are where the caches answer");
    std::printf("engine alone: %llu job values over %d guard calls\n", static_cast<unsigned long long>(engine_calls), passes);
    check(engine_calls > static_cast<std::uint64_t>(passes) * 20, "the engine's guards ask many jobs");
    check(run_guards(seed, planet_count, passes, false) == engine, "the window does not change the engine's guards");
    const std::vector<std::uint64_t> engine_short = run_guards(seed + 1, 3, 30);
    sabotage = true;
    const std::vector<std::uint64_t> engine_sabotaged = run_guards(seed, planet_count, passes);
    sabotage = false;
    check(engine_sabotaged != engine, "the sabotage changes the engine's own guards");

    // 2. The feature: the two forks' runs and the two redirected calls.
    smt::configure_job_values(image, *L);
    smt::MidHookSpec specs[smt::job_values_runs];
    smt::MidHook hooks[smt::job_values_runs];
    check(smt::job_values_specs(image, *L, specs) == smt::job_values_runs, "two runs");
    check(smt::prepare_mid_hooks(specs, smt::job_values_runs, hooks), "prepare the runs");
    smt::CallRedirect redirects[smt::job_values_sites];
    check(smt::prepare_job_values(image, *L, redirects) == smt::job_values_sites, "prepare the two calls");
    check(smt::apply_mid_hooks(hooks, smt::job_values_runs), "write the runs");
    check(smt::apply_call_redirects(redirects, smt::job_values_sites), "write the calls");

    // Serving every pass.
    smt::reset_job_values_for_tests(0, 0);
    calls = 0;
    cache_window_calls = 0;
    same(engine, run_guards(seed, planet_count, passes), "serving");
    smt::JobValuesTotals t = smt::job_values_totals();
    check(t.mismatches == 0 && t.no_entry == 0 && smt::job_values_active(), "nothing differed");
    check(t.loops == passes && t.passes == passes - 1 && t.declined == 1, "every guard call forks but the one below the minimum");
    check(t.served > 0 && t.passed_over > 0 && t.served + t.passed_over <= t.jobs,
          "the guard's calls came from the pass, and the planets left at a command passed jobs over");
    // Only the loop below the minimum (three planets, nine jobs at most each) is the engine's, inside its update.
    check(cache_window_calls.load() <= 27, "no job of a served guard was valued where the caches answer");
    std::printf("serving: %llu passes, %llu jobs, %llu served, %llu passed over, at most %llu in one\n",
                static_cast<unsigned long long>(t.passes), static_cast<unsigned long long>(t.jobs),
                static_cast<unsigned long long>(t.served), static_cast<unsigned long long>(t.passed_over),
                static_cast<unsigned long long>(t.largest));

    // Serving with the offload framework's lean passes on: the workers put each job's record in its slot.
    smt::set_offload_lean(true);
    smt::reset_job_values_for_tests(0, 0);
    const std::uint64_t lean_before = smt::offload_lean_totals().items;
    same(engine, run_guards(seed, planet_count, passes), "serving, lean");
    t = smt::job_values_totals();
    check(t.mismatches == 0 && t.passes == passes - 1 && t.served > 0 && smt::job_values_active(),
          "the lean passes serve the same records");
    check(smt::offload_lean_totals().items > lean_before, "the workers applied the records");
    smt::set_offload_lean(false);

    // Every pass engine-checked and checked both ways by the framework: nothing served, every engine record compared,
    // and the guard thread's serial compute made with the caches suspended.
    smt::reset_job_values_for_tests(1u << 30, 0);
    cache_window_calls = 0;
    same(engine, run_guards(seed, planet_count, passes), "engine-checked");
    t = smt::job_values_totals();
    check(t.served == 0 && t.engine_checked < engine_calls && t.engine_checked + 27 >= engine_calls,
          "an engine-checked pass serves nothing and compares every record of a forked loop");
    check(t.mismatches == 0 && smt::job_values_active(), "the workers' records equal the engine's");
    check(cache_window_calls.load() == engine_calls, "only the engine's own calls were made where the caches answer");

    // Outside a country's AI update: the engine's alone.
    smt::reset_job_values_for_tests(0, 0);
    same(engine, run_guards(seed, planet_count, passes, false), "outside an AI update");
    t = smt::job_values_totals();
    check(t.passes == 0 && t.served == 0 && t.outside_update == passes, "a guard outside an AI update is the engine's");
    check(smt::ai_update_open() == 0, "the AI update's window closes with the update");

    // Below the fork's minimum: the engine's alone.
    smt::reset_job_values_for_tests(0, 0);
    same(engine_short, run_guards(seed + 1, 3, 30), "few jobs");
    t = smt::job_values_totals();
    check(t.passes == 0 && t.declined == 30 && t.served == 0, "a loop below the minimum is the engine's");

    // The profiler's flag set: the engine's alone (the job routine's profiler path writes the profiler's globals).
    smt::reset_job_values_for_tests(0, 0);
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 1);
    same(engine, run_guards(seed, planet_count, passes), "profiler on");
    put<std::uint8_t>(image + L->profiler_flag_global_rva, 0);
    t = smt::job_values_totals();
    check(t.passes == 0 && t.served == 0 && t.declined == passes, "with the profiler on every guard is the engine's");
    static_assert(passes > 51, "the pass below the minimum is inside the run");

    // Eight threads at once, each inside its own AI update with its own minister and AI, on a world that does not change
    // while they plan: every thread's guard calls equal the same calls on one thread.
    {
        build_world(seed + 2, planet_count);
        smt::reset_job_values_for_tests(0, 0);
        constexpr int threads = 8, rounds = 5;
        for (int loop = 0; loop < 2; ++loop) {
            set_economy(loop == 0);
            std::vector<std::uint64_t> alone;
            log_hash = 0;
            for (int pass = 0; pass < rounds; ++pass) alone.push_back(run_one(true, pass, loop));
            std::vector<std::vector<std::uint64_t>> got(threads);
            std::atomic<bool> go{false};
            std::vector<std::thread> pool;
            for (int k = 0; k < threads; ++k)
                pool.emplace_back([&, k] {
                    Planner mine;
                    new_planner(mine);
                    me = &mine;
                    while (!go.load()) std::this_thread::yield();
                    log_hash = 0;
                    for (int pass = 0; pass < rounds; ++pass) got[k].push_back(run_one(true, pass, loop));
                });
            go = true;
            for (auto& th : pool) th.join();
            for (int k = 0; k < threads; ++k) same(alone, got[k], "eight threads");
        }
        t = smt::job_values_totals();
        check(t.no_entry == 0 && t.mismatches == 0 && t.served > 0 && smt::job_values_active(),
              "every thread's guards were served");
        std::printf("eight threads: %llu passes, %llu values served\n", static_cast<unsigned long long>(t.passes),
                    static_cast<unsigned long long>(t.served));
    }

    // Sabotage, checked on the first passes as in the game: the check sees it, the feature ends, the game is the engine's.
    sabotage = true;
    lines.clear();
    smt::reset_job_values_for_tests(smt::job_check_first, smt::job_check_every);
    same(engine_sabotaged, run_guards(seed, planet_count, passes), "sabotaged");
    t = smt::job_values_totals();
    check(t.mismatches > 0 && !smt::job_values_active(), "a change no rule expects is seen by the check and ends the feature");
    check(logged("offload job_values: failed") && logged("job_values: an engine-checked loop (job job_"),
          "the end is logged, naming the job");
    const std::uint64_t served_before = t.served;
    same(engine_sabotaged, run_guards(seed, planet_count, passes), "after the feature ended");
    check(smt::job_values_totals().served == served_before, "an ended feature serves nothing");
    sabotage = false;

    // 3. The runs and the calls restored: the engine's bytes again.
    check(smt::apply_mid_hooks(hooks, smt::job_values_runs, true), "restore the runs");
    check(smt::apply_call_redirects(redirects, smt::job_values_sites, true), "restore the calls");
    check(std::memcmp(image + L->fork_lower.site, L->fork_lower.original, L->fork_lower.length) == 0 &&
          std::memcmp(image + L->fork_raise.site, L->fork_raise.original, L->fork_raise.length) == 0,
          "the runs hold their original bytes again");
    same(engine, run_guards(seed, planet_count, passes), "restored");
    std::printf("PASS job_values: %d planets, %d guard calls, %llu engine job values; game was not launched\n", planet_count,
                passes, static_cast<unsigned long long>(engine_calls));
    return 0;
}
