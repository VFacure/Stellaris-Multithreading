// The script watch's sampled attribution: the per-thread mark (script_mark.hpp) and the sampler thread
// (script_sampler.hpp). Marks are written only while the sampler runs; nested marks restore their caller's; manual
// ticks are charged to exactly the marked object, or to "none"; a real run of the sampler thread on a stand-in main
// thread that spends known shares of its time inside nested objects gives those shares within tolerance; the sampler
// stops and joins. The cost of one mark is measured and must stay far below the cost of the shortest script call.
// Usage: script_sampler_test.exe
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "script_sampler.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

static std::uint64_t ticks_of(const smt::ScriptSample& s, const void* object, smt::ScriptKind kind) {
    for (const auto& t : s.objects)
        if (t.word == smt::script_mark_word(object, kind)) return t.ticks;
    return 0;
}

static void spin_for(double ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double, std::milli>(ms);
    while (std::chrono::steady_clock::now() < end) {}
}

int main() {
    static const char a = 'a', b = 'b', c = 'c';
    // Packing: the address and the kind come back whole.
    const std::uint64_t w = smt::script_mark_word(&a, smt::ScriptKind::on_action);
    check(smt::script_mark_object(w) == &a && smt::script_mark_kind(w) == smt::ScriptKind::on_action, "mark packing");

    // Off: a scope writes nothing.
    { smt::ScriptMarkScope off(&a, smt::ScriptKind::scripted_trigger);
      check(smt::script_mark_slot().load() == 0, "no mark while the sampler is off"); }

    // On, with manual ticks only: nested scopes restore the caller's mark, and each tick lands on the innermost.
    check(smt::script_sampler_counts_only(), "the counts without a thread");   // ticks by hand from here
    smt::script_marks_on.store(true);
    smt::script_sampler_watch(&smt::script_mark_slot());
    const auto before = smt::script_sample_snapshot();
    {
        smt::ScriptMarkScope outer(&a, smt::ScriptKind::event_run);
        smt::script_sampler_tick();
        {
            smt::ScriptMarkScope inner(&b, smt::ScriptKind::scripted_effect);
            smt::script_sampler_tick(); smt::script_sampler_tick();
            { smt::ScriptMarkScope innermost(&c, smt::ScriptKind::scripted_trigger); smt::script_sampler_tick(); }
            smt::script_sampler_tick();
        }
        check(smt::script_mark_slot().load() == smt::script_mark_word(&a, smt::ScriptKind::event_run), "the outer mark comes back");
    }
    check(smt::script_mark_slot().load() == 0, "no mark after the outermost scope");
    smt::script_sampler_tick();
    const auto after = smt::script_sample_snapshot();
    check(ticks_of(after, &a, smt::ScriptKind::event_run) - ticks_of(before, &a, smt::ScriptKind::event_run) == 1, "outer ticks");
    check(ticks_of(after, &b, smt::ScriptKind::scripted_effect) - ticks_of(before, &b, smt::ScriptKind::scripted_effect) == 3, "inner ticks");
    check(ticks_of(after, &c, smt::ScriptKind::scripted_trigger) - ticks_of(before, &c, smt::ScriptKind::scripted_trigger) == 1, "innermost ticks");
    check(after.none - before.none == 1 && after.total - before.total == 6, "none and total ticks");

    // A real sampler thread on this (the "main") thread: 300 ms in a, of which 150 ms in b, then 150 ms outside.
    smt::script_marks_on.store(false);
    check(smt::start_script_sampler(1000), "the sampler thread starts");
    check(smt::script_marks_on.load(), "marks start with the sampler");
    const auto start = smt::script_sample_snapshot();
    {
        smt::ScriptMarkScope outer(&a, smt::ScriptKind::on_action);
        spin_for(150);
        { smt::ScriptMarkScope inner(&b, smt::ScriptKind::event_trigger); spin_for(150); }
    }
    spin_for(150);
    smt::stop_script_sampler();
    check(!smt::script_marks_on.load(), "marks stop with the sampler");
    check(!smt::start_script_sampler(1000), "a stopped sampler does not start again");
    Sleep(20);   // the thread sees the stop and ends by itself
    const auto end = smt::script_sample_snapshot();
    const double total = static_cast<double>(end.total - start.total);
    const double in_a = static_cast<double>(ticks_of(end, &a, smt::ScriptKind::on_action) - ticks_of(start, &a, smt::ScriptKind::on_action));
    const double in_b = static_cast<double>(ticks_of(end, &b, smt::ScriptKind::event_trigger) - ticks_of(start, &b, smt::ScriptKind::event_trigger));
    const double outside = static_cast<double>(end.none - start.none);
    check(total > 100, "the sampler thread ticked");
    const auto within = [&](double part, double want) { return part / total > want - 0.12 && part / total < want + 0.12; };
    check(within(in_a, 1.0 / 3) && within(in_b, 1.0 / 3) && within(outside, 1.0 / 3), "sampled shares within tolerance");

    // The cost of one mark, on and off, against a budget well under any script call.
    smt::script_marks_on.store(true);
    constexpr int calls = 10'000'000;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < calls; ++i) { smt::ScriptMarkScope m(&a, smt::ScriptKind::scripted_trigger); asm volatile("" ::: "memory"); }
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / calls;
    smt::script_marks_on.store(false);
    check(ns < 20, "one mark costs under 20 ns");
    std::printf("PASS: script sampler: marks nest and restore, ticks land on the innermost object, a 1 ms sampler gives "
                "shares %.2f/%.2f/%.2f of 1/3 each over %.0f ticks, and one mark costs %.1f ns\n",
                in_a / total, in_b / total, outside / total, total, ns);
    return 0;
}
