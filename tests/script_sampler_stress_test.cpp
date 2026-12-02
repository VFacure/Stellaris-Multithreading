// Stress for the script watch's sampled section (script_sampler.hpp, script_mark.hpp, the report in script_watch.cpp)
// against the Windows heap, which the game uses when mimalloc_heap is off. Twelve threads run stand-in events, scripted
// trigger call sites and on_actions laid out as the engine's (pools made once and kept, as the engine keeps its script
// objects for the life of the loaded scripts), through the real event hook and nested marks, churning the heap as they
// go; the main thread does the same while the 1 ms sampler watches it; a ticker moves
// the game day every few milliseconds and runs the report each day (windows, the sampled section, names read from
// objects that may already be freed). A checker validates the process heap every 20 ms. Any heap damage, any failed
// report, or a report that never shows the sampled section fails the test.
// With `free`, the threads instead make fresh objects and free them right after use, so the sampler may hold a freed
// object's word and a report may name a freed object: the report's guarded reads must neither crash nor damage the heap.
// Usage: script_sampler_stress_test.exe [seconds] [free]   (or SMT_STRESS_FREE=1 for the freeing mode)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "game_epoch.hpp"
#include "script_sampler.hpp"
#include "script_watch.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

static void fail(const char* message) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }

// The engine's string: an MSVC std::string (inline buffer or heap pointer, size at +0x10, capacity at +0x18).
struct Name { union { char inline_text[16]; char* heap; }; std::uint64_t size, capacity; };
static void set_name(Name& n, const std::string& id) {
    if (id.size() < 16) { std::memcpy(n.inline_text, id.data(), id.size()); n.capacity = 15; }
    else { n.heap = static_cast<char*>(std::malloc(id.size() + 1)); std::memcpy(n.heap, id.c_str(), id.size() + 1); n.capacity = id.size(); }
    n.size = id.size();
}
static void free_name(Name& n) { if (n.capacity >= 16) std::free(n.heap); }
// An event: the engine string's holder at +0x10, its MSVC string at +0x20; a call site with its name at +0x50; an
// on_action with its id at +0x20.
struct Event { char before[0x10]; std::uint32_t kind; char pad[0xc]; Name name; char rest[0x40]; };
struct CallSite { char before[0x50]; Name name; };
struct OnAction { char before[0x20]; Name name; };

static std::atomic<std::uint64_t> churned{0};
static void churn(std::mt19937& r) {
    // Heap traffic of the kind script runs cause: a few blocks of varied sizes, written and freed.
    void* blocks[4];
    for (auto& b : blocks) { const std::size_t n = 16 + r() % 2000; b = std::malloc(n); std::memset(b, 0x5a, n); }
    for (auto& b : blocks) std::free(b);
    churned.fetch_add(1, std::memory_order_relaxed);
}
static std::uintptr_t engine_trigger(void*, void*, void*, void*) {
    thread_local std::mt19937 r(GetCurrentThreadId());
    churn(r);
    return 1;
}
static std::uintptr_t engine_run(void*, void*, void*, void*) { return 0; }

// The game day: moved by the ticker.
static std::atomic<std::int32_t> today{100};
static std::int64_t day_key(void*) { return smt::game_day_key_of(today.load()); }
static std::mutex lines_lock;
static std::atomic<int> reports{0}, sampled_reports{0};
static void sink(const char* line) {
    std::lock_guard<std::mutex> hold(lines_lock);
    if (!std::strncmp(line, "script_watch: game days", 23)) reports.fetch_add(1);
    if (std::strstr(line, "sampled main thread")) sampled_reports.fetch_add(1);
}

static std::vector<Event*> events;
static std::vector<CallSite*> sites;
static std::vector<OnAction*> actions;
static void make_pools() {
    for (int i = 0; i < 64; ++i) { auto* e = new Event{}; set_name(e->name, "stress_event." + std::to_string(i) + (i % 2 ? std::string(20, 'x') : std::string())); events.push_back(e); }
    for (int i = 0; i < 32; ++i) { auto* s = new CallSite{}; set_name(s->name, "stress_trigger_" + std::to_string(i) + (i % 3 ? std::string() : std::string(24, 'y'))); sites.push_back(s); }
    for (int i = 0; i < 8; ++i) { auto* a = new OnAction{}; set_name(a->name, "on_stress_" + std::to_string(i)); actions.push_back(a); }
}

static std::atomic<bool> stop{false};
static bool free_mode = false;
static void work_freeing(std::mt19937& r) {
    auto* e = new Event{};
    set_name(e->name, "free_event." + std::to_string(r() % 64) + (r() % 2 ? std::string(20, 'x') : std::string()));
    auto* site = new CallSite{};
    set_name(site->name, "free_trigger_" + std::to_string(r() % 32) + (r() % 2 ? std::string(24, 'y') : std::string()));
    auto* oa = new OnAction{};
    set_name(oa->name, "on_free_" + std::to_string(r() % 8));
    {
        smt::ScriptMarkScope a(oa, smt::ScriptKind::on_action);
        smt::event_trigger_entry(e, nullptr, nullptr, nullptr);
        smt::ScriptMarkScope b(site, smt::ScriptKind::scripted_trigger);
        churn(r);
    }
    free_name(e->name); delete e;
    free_name(site->name); delete site;
    free_name(oa->name); delete oa;
}
static void work(unsigned seed) {
    std::mt19937 r(seed);
    while (!stop.load(std::memory_order_relaxed)) {
        if (free_mode) { work_freeing(r); continue; }
        Event* e = events[r() % events.size()];
        CallSite* site = sites[r() % sites.size()];
        OnAction* oa = actions[r() % actions.size()];
        smt::ScriptMarkScope a(oa, smt::ScriptKind::on_action);
        smt::event_trigger_entry(e, nullptr, nullptr, nullptr);
        smt::ScriptMarkScope b(site, smt::ScriptKind::scripted_trigger);
        churn(r);
    }
}

int main(int argc, char** argv) {
    const int seconds = argc > 1 ? std::atoi(argv[1]) : 6;
    // `free` as the second argument, or SMT_STRESS_FREE=1 (the suite's recorder takes arguments as input files).
    free_mode = (argc > 2 && !std::strcmp(argv[2], "free")) || (std::getenv("SMT_STRESS_FREE") && *std::getenv("SMT_STRESS_FREE") == '1');
    smt::ScriptWatchSettings settings;
    settings.top = 10;
    settings.every_days = 1;
    smt::ScriptWatchWorld world{};
    world.day_key = &day_key;
    world.sink = &sink;
    world.trigger_name_offset = 0x20;
    world.run_name_offset = -0x58;
    world.scripted_trigger_name_offset = 0x50;
    world.on_action_name_offset = 0x20;
    smt::original_event_trigger = &engine_trigger;
    smt::original_event_run = &engine_run;
    smt::configure_script_watch(settings, world);
    make_pools();
    if (!smt::start_script_sampler(1000)) fail("the sampler starts");   // watches this (the main) thread

    std::atomic<int> heap_faults{0}, heap_checks{0};
    std::thread checker([&] {
        while (!stop.load()) {
            if (!HeapValidate(GetProcessHeap(), 0, nullptr)) heap_faults.fetch_add(1);
            heap_checks.fetch_add(1);
            Sleep(20);
        }
    });
    std::thread ticker([&] {
        while (!stop.load()) {
            Sleep(4);
            today.fetch_add(1);
            smt::script_watch_tick();   // a report every game day
        }
    });
    std::vector<std::thread> workers;
    for (unsigned i = 0; i < 12; ++i) workers.emplace_back(work, 1000 + i);

    // The main thread works too, so the sampler finds marks.
    std::mt19937 r(7);
    const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
    while (GetTickCount64() < end) {
        CallSite* site = sites[r() % sites.size()];
        smt::ScriptMarkScope m(site, smt::ScriptKind::scripted_trigger);
        smt::event_trigger_entry(events[r() % events.size()], nullptr, nullptr, nullptr);
        for (int k = 0; k < 50; ++k) churn(r);
    }
    stop = true;
    for (auto& t : workers) t.join();
    ticker.join();
    checker.join();
    smt::stop_script_sampler();
    Sleep(20);
    if (!HeapValidate(GetProcessHeap(), 0, nullptr)) heap_faults.fetch_add(1);

    if (heap_faults.load()) fail("the process heap is damaged");
    if (reports.load() < 50) fail("the reports ran");
    if (sampled_reports.load() < 20) fail("the reports carry the sampled section");
    const smt::ScriptSample s = smt::script_sample_snapshot();
    std::printf("PASS: script sampler stress%s: %d s, 13 threads running script objects through the hooks and marks, %llu heap "
                "churns, %d reports (%d with the sampled section), %llu sampler ticks; the process heap valid in all %d "
                "checks\n", free_mode ? " (objects freed after use)" : "", seconds, static_cast<unsigned long long>(churned.load()), reports.load(), sampled_reports.load(),
                static_cast<unsigned long long>(s.total), heap_checks.load() + 1);
    return 0;
}
