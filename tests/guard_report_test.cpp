// The race guards' 30-day report (guard_report.hpp): a line once a window of 30 game days closes, with the window's counts,
// nothing before, a new window after a load into an earlier day, nothing without a game.
#include "guard_report.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

int main() {
    smt::GuardReport report;
    char line[400] = {};
    smt::GuardTotals t{10, 1, 0, 1, 500, 3, 0};
    check(!report.tick(-1, t, line, sizeof line), "no game, no line");
    check(!report.tick(100, t, line, sizeof line), "the first day starts the window");
    t = {40, 2, 0, 1, 500, 3, 2};
    check(!report.tick(129, t, line, sizeof line), "29 days: no line yet");
    check(report.tick(130, t, line, sizeof line), "30 days: a line");
    check(std::strstr(line, "race guards: 30 days to day 130") != nullptr, "the window in the line");
    check(std::strstr(line, "trigger instances: 30 calls under the lock (1 waited, 0 timed out)") != nullptr, "instance counts");
    check(std::strstr(line, "modifier links: 0 passes, 0 links, 0 cleared") != nullptr, "link counts for the window");
    check(std::strstr(line, "id set end markers: 2 repaired") != nullptr, "end markers");
    check(!report.tick(131, t, line, sizeof line), "the next window starts at once");
    check(!report.tick(20, t, line, sizeof line), "a load into an earlier day starts a new window");
    t.instance_calls = 45;
    check(report.tick(50, t, line, sizeof line) && std::strstr(line, "30 days to day 50") && std::strstr(line, "5 calls"),
          "the new window counts from the load");
    smt::guard_installed_line(true, true, false, line, sizeof line);
    check(!std::strcmp(line, "race guards: installed: trigger instance lock on, modifier links on, id set end markers off"),
          "the installed line");
    std::printf("guard_report_test: the race guards' 30-day line, its windows and the installed line\n");
    return 0;
}
