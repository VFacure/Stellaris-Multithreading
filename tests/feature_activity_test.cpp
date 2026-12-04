// The per-feature activity summary (feature_activity.hpp): counters that register themselves, count from many threads
// without losing a count in their own slot, and a line per active feature once a window of 30 game days closes, with
// NO WORK when nothing was done, the decline shares, a reader's totals, and a line naming every active feature without
// a counter. Nothing before the first window, nothing without a game, a new window after a load.
#include "feature_activity.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

namespace {
smt::ActivityCounter flag_counter{"flag_simd", smt::flag_simd,
                                  {{smt::activity_work, "scans"}, {smt::activity_declined, "short array"},
                                   {smt::activity_other, "misses"}}};
std::uint64_t reader_total = 0, reader_declined = 0;
void read_ship(std::uint64_t (&totals)[smt::activity_slots]) noexcept {
    totals[0] = reader_total;
    totals[1] = reader_declined;
}
smt::ActivityCounter ship_counter{"ship_exp_idle", smt::ship_exp_idle,
                                  {{smt::activity_work, "days skipped"}, {smt::activity_declined, "in combat"}},
                                  &read_ship};
smt::ActivityCounter idle_counter{"spam_guard", smt::Feature2::spam_guard,
                                  {{smt::activity_work, "cut calls"}, {smt::activity_declined, "converged"}}};
smt::ActivityCounter off_counter{"render_cap", smt::render_cap, {{smt::activity_work, "frames held"}}};
std::uint64_t sites_now = 2;
void read_patch(std::uint64_t (&totals)[smt::activity_slots]) noexcept {
    totals[0] = sites_now;
    totals[1] = 2 - sites_now;
}
smt::ActivityCounter patch_counter{"combat_no_copy", smt::combat_no_copy,
                                   {{smt::activity_in_place, "sites patched"}, {smt::activity_missing, "sites reverted"}},
                                   &read_patch};
smt::ActivityCounter threads_counter{"weekly_ai", smt::weekly_ai,
                                     {{smt::activity_work, "a"}, {smt::activity_work, "b"}, {smt::activity_work, "c"},
                                      {smt::activity_work, "d"}}};

smt::ActivityCounter watch_counter{"economic_batch", smt::economic_batch,
                                   {{smt::activity_in_place, "detour live"}, {smt::activity_declined, "fell back"}}};
void detour_stand_in() {}

std::vector<std::string> lines;
void sink(const char* line) noexcept { lines.emplace_back(line); }

const std::string* find(const char* prefix) {
    for (const auto& l : lines)
        if (l.rfind(prefix, 0) == 0) return &l;
    return nullptr;
}
bool has(const std::string* line, const char* text) { return line && line->find(text) != std::string::npos; }
}

int main() {
    // Registration: all five counters, newest first, in the inline registry.
    std::size_t registered = 0;
    for (const smt::ActivityCounter* c = smt::activity_registry.load(); c; c = c->next()) ++registered;
    check(registered == 7, "every namespace-scope counter registers itself");

    // Many threads, each in its own slot: no slot loses a count, whatever shards the threads land on.
    {
        std::vector<std::thread> threads;
        for (std::size_t slot = 0; slot < 4; ++slot)
            threads.emplace_back([slot] {
                for (int i = 0; i < 200000; ++i) threads_counter.add(slot);
            });
        for (auto& t : threads) t.join();
        std::uint64_t totals[smt::activity_slots];
        threads_counter.totals(totals);
        for (std::size_t slot = 0; slot < 4; ++slot) check(totals[slot] == 200000, "a slot counted from its thread is exact");
        check(totals[4] == 0 && totals[7] == 0, "undeclared slots stay 0");
        threads_counter.add(9);  // out of range: lands in slot 1, never outside the shard
        threads_counter.totals(totals);
        check(totals[1] == 200001, "an out-of-range slot is masked into the shard");
    }

    // A watched detour: an entry that jumps (rel8, rel32) to a relay that jumps (jmp [rip+0]) to the detour reads 1;
    // an entry the engine wrote back reads 0. Counted slots add to it.
    {
        static unsigned char code[64]{};
        const void* detour = reinterpret_cast<const void*>(&detour_stand_in);
        code[0] = 0xeb;  // jmp rel8 to the rel32 jump at 8
        code[1] = 6;
        code[8] = 0xe9;  // jmp rel32 to the relay at 32
        const std::int32_t rel = 32 - 13;
        std::memcpy(code + 9, &rel, sizeof rel);
        code[32] = 0xff;  // jmp [rip+0]
        code[33] = 0x25;
        std::memcpy(code + 38, &detour, sizeof detour);
        check(smt::jump_destination(code) == detour, "the jumps are followed through the relay");
        watch_counter.watch(0, code, detour);
        watch_counter.add(1, 3);
        std::uint64_t totals[smt::activity_slots];
        watch_counter.totals(totals);
        check(totals[0] == 1 && totals[1] == 3, "a live detour reads 1 beside the counted slot");
        code[8] = 0x48;  // the entry no longer jumps on
        watch_counter.totals(totals);
        check(totals[0] == 0, "a detour that no longer reaches the function reads 0");
        unsigned char plain[4] = {0x48, 0x89, 0x5c, 0x24};
        check(smt::jump_destination(plain) == plain, "code without a jump is its own destination");
    }

    const smt::FeatureSet active{smt::flag_simd | smt::ship_exp_idle | smt::tick_batch | smt::weekly_ai | smt::combat_no_copy,
                                 smt::bit(smt::Feature2::spam_guard)};
    smt::ActivitySummary summary;
    check(!summary.tick(-1, active, &sink) && lines.empty(), "no game, no line");
    check(!summary.tick(100, active, &sink) && lines.empty(), "the first day starts the window");
    for (int i = 0; i < 90; ++i) flag_counter.add(0);
    flag_counter.add(1, 10);
    flag_counter.add(2, 100);
    reader_total = 500;
    reader_declined = 7;
    off_counter.add(0, 3);
    idle_counter.add(1, 4);
    check(!summary.tick(129, active, &sink) && lines.empty(), "29 days: no line yet");
    check(summary.tick(130, active, &sink), "30 days: the window closes");

    const std::string* flag = find("activity flag_simd ");
    check(has(flag, "activity flag_simd days 100-129 (30): scans 90; other: misses 100; declined: short array 10 (5.0%)"),
          "a counted feature's line: work, other chances, then declines with their share of every chance");
    const std::string* ship = find("activity ship_exp_idle ");
    check(has(ship, "days skipped 500; declined: in combat 7 (1.4%)"), "a reader's totals, counted from the window's start");
    const std::string* idle = find("activity spam_guard ");
    check(has(idle, "(30): NO WORK: cut calls 0; declined: converged 4 (100.0%)"), "a window without work says NO WORK");
    check(find("activity render_cap ") == nullptr, "an inactive feature writes no line even with counts");
    const std::string* missing = find("activity: no counter: ");
    check(has(missing, "tick_batch") && !has(missing, "flag_simd") && !has(missing, "render_cap"),
          "the active features without a counter are named, and only those");
    check(has(find("activity weekly_ai "), "(30): NO WORK: a 0, b 0, c 0, d 0"),
          "counts made before the window are its base, not its work; four work slots in their order");

    check(has(find("activity combat_no_copy "), "(30): sites patched 2 now; declined: sites reverted 0 now"),
          "a state slot prints its value now, not the window's change");

    lines.clear();
    check(!summary.tick(131, active, &sink) && lines.empty(), "the next window starts at once");
    flag_counter.add(0, 5);
    check(!summary.tick(20, active, &sink) && lines.empty(), "a load into an earlier day starts a new window");
    flag_counter.add(0, 2);
    check(summary.tick(50, active, &sink), "the new window closes 30 days after the load");
    check(has(find("activity flag_simd "), "days 20-49 (30): scans 2"), "the new window counts from the load only");
    check(has(find("activity ship_exp_idle "), "NO WORK: days skipped 0"), "a reader with no new work reads NO WORK");
    sites_now = 0;
    lines.clear();
    check(summary.tick(80, active, &sink), "the third window");
    check(has(find("activity combat_no_copy "), "(30): NO WORK: sites patched 0 now; declined: sites reverted 2 now"),
          "a state slot at 0 reads NO WORK, and the missing state is named");

    char start[700];
    smt::ActivitySummary::start_line(active, start, sizeof start);
    check(!std::strcmp(start, "activity: a summary every 30 game days for 6 active features, 5 with a counter; no counter: "
                              "tick_batch"),
          "the start line counts the active features and names those without a counter");
    std::printf("feature_activity_test: self-registered counters, exact per-slot counts across threads, the 30-day lines, "
                "NO WORK, the no-counter line, a load, and the start line\n");
    return 0;
}
