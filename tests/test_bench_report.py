"""tools/bench_report.py on two synthetic bench runs whose every figure is known.

Usage: test_bench_report.py

Run B (the extension) and run A (the baseline) each hold a year of watch rows, a thread CSV, a phase clock CSV in the
format tools/subsystem_clock.py reads, and a log with activity lines. The report must give: ms per game day over the
measured days only (the warm-up dropped), the clock's wall, CPU, waiting and own cost, each subsystem's ms per game day
and share of the day (the time no span covers and the clock's cost are parts, the waiting is not), a day whose parts do
not add up, the deltas against A, the distance to the budget,
the top 5 by cost and by gain, each phase with its calls, the features' work over the measured days (labels with
commas and digits), and "missing" where a file, a day or a phase is absent, never 0.
"""
from __future__ import annotations

import io
import sys
import tempfile
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import bench_report as br  # noqa: E402

START = br.day_of_date("2377.01.22")
DAYS = 360
PAUSED = 200  # a day the clock did not see: no row
UNWRITTEN = 3  # the last days the clock had not yet written to its file (it writes every 5 days)
PHASES = {"tick": "tick", "day/countries": "countries and diplomacy", "day/jobs": "pops and jobs",
          "modifiers/flush": "modifiers", "day/fleets": "fleets and movement", "fleets/paths": "fleets and movement",
          "textures": "texture loads", "frame": "GUI and outliner"}
OUTSIDE = "outside"  # tools/subsystem_clock.py's column for the main thread's time with no span open


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def check(ok: bool, message: str) -> None:
    if not ok:
        fail(message)


def write_run(folder: Path, warm_ms: float, ms_per_day: float, us: dict[str, int | None], day_us: dict[str, int],
              activity: list[str], tail: int = 0) -> None:
    (folder / "watch").mkdir(parents=True)
    rows = ["wall_time,seconds,date,date_source,newest_autosave,cpu_percent,working_set_mb,private_mb,responding",
            "2026-12-04T22:00:00,0,-1.12.25,memory,,,6000,13000,yes"]
    seconds = 0.0
    for d in range(DAYS + 1):
        if d:
            seconds += (warm_ms if d <= 60 else ms_per_day) / 1000.0
        rows.append(f"2026-12-04T22:00:00,{seconds:.3f},{br.date_of_day(START + d)},memory,,100,6000,13000,yes")
    for d in range(DAYS + 1, DAYS + 1 + tail):  # after the timed year: a capture slows these days ten times
        seconds += 10 * ms_per_day / 1000.0
        rows.append(f"2026-12-04T22:00:00,{seconds:.3f},{br.date_of_day(START + d)},memory,,100,6000,13000,yes")
    (folder / "watch" / "watch.csv").write_text("\n".join(rows) + "\n", encoding="utf-8")
    (folder / "threads.csv").write_text("time,total_pct,t1,t2,t3,t4,above50,above10,t1_id\n"
                                        "22:00:10,150.0,98.0,20.0,10.0,5.0,1,3,100\n"
                                        "22:00:20,170.0,99.0,30.0,10.0,5.0,1,3,100\n"
                                        "22:00:30,190.0,97.0,40.0,10.0,5.0,1,3,100\n", encoding="utf-8")
    header = ["day"] + [f"{p}_us" for p in PHASES] + [f"{k}_us" for k in day_us] + [f"{p}_calls" for p in PHASES]
    lines = ["# phase_clock 1; phases: " + ";".join(f"{p}={s}" for p, s in PHASES.items()), ",".join(header)]
    for d in range(DAYS + 1):
        if d == PAUSED or d > DAYS - UNWRITTEN:
            continue
        scale = 10 if d < 60 else 1  # a warm-up day costs ten times as much: it must not count
        values = ["" if us[p] is None else str(us[p] * scale) for p in PHASES] + [str(v * scale) for v in day_us.values()]
        values += ["" if us[p] is None else "24" for p in PHASES]
        lines.append(",".join([str(START + d)] + values))
    (folder / "stellaris_mt_clock.csv").write_text("\n".join(lines) + "\n", encoding="utf-8")
    (folder / "stellaris_mt.log").write_text("\n".join(activity) + "\n", encoding="utf-8")


def write_month_run(folder: Path, long_day: int | None) -> None:
    """A run whose clock has a monthly update (tick/month) on the last day of each month: 400 ms, or 5200 ms on
    `long_day` (an offset from START). Every day also costs 300 ms of tick and 10 outside; the wall time per day is the
    clock's day."""
    (folder / "watch").mkdir(parents=True)
    rows = ["wall_time,seconds,date,date_source,newest_autosave,cpu_percent,working_set_mb,private_mb,responding"]
    lines = ["# phase_clock 1; phases: tick=other;tick/month=other",
             "day,tick_us,tick/month_us,outside_us,total_us,cpu_us,wait_us,clock_us,tick_calls,tick/month_calls"]
    seconds = 0.0
    for d in range(DAYS + 1):
        month = (5200 if d == long_day else 400) if d % 30 == 29 else 0
        day_ms = 300 + 10 + month
        if d:
            seconds += day_ms / 1000.0
        rows.append(f"2026-12-04T22:00:00,{seconds:.3f},{br.date_of_day(START + d)},memory,,100,6000,13000,yes")
        lines.append(f"{START + d},300000,{month * 1000},10000,{day_ms * 1000},{day_ms * 1000},0,0,10,{1 if month else 0}")
    (folder / "watch" / "watch.csv").write_text("\n".join(rows) + "\n", encoding="utf-8")
    (folder / "stellaris_mt_clock.csv").write_text("\n".join(lines) + "\n", encoding="utf-8")


def check_long_month(temp: Path) -> None:
    """The long month: flagged by day and size, the figures given as measured and spread out, the --vs line naming the
    run that holds it, the line burst.sh copies."""
    held, clean = temp / "K", temp / "L"
    write_month_run(held, 209)
    write_month_run(clean, None)
    last = START + DAYS
    run, other = br.read_run(held, 60, last), br.read_run(clean, 60, last)
    check(run.months == 10 and run.month_median_ms == 400.0, f"ten measured months, median 400 ms: {run.months}, {run.month_median_ms}")
    check([(m.day, m.ms, m.excess_ms) for m in run.long_months] == [(START + 209, 5200.0, 4800.0)],
          f"the long month by day and size: {run.long_months}")
    check(other.long_months == [] and other.month_median_ms == 400.0, "a run without one flags none")
    # Measured: 300 wall days hold 300 x 310 ms and ten months, one of 5200 ms; spread out, the long one costs 400.
    check(abs(run.ms_per_day - (300 * 310 + 9 * 400 + 5200) / 300) < 0.01, f"wall as measured: {run.ms_per_day}")
    check(abs(run.spread_wall() - (300 * 310 + 10 * 400) / 300) < 0.01, f"wall spread out: {run.spread_wall()}")
    check(abs(run.spread_wall() - other.ms_per_day) < 0.01, "spread out, the run with the long month reads as the one without")
    check(run.clock_days == 301 and abs(run.spread_clock(run.month_ms()) - 4000 / 301) < 0.001,
          f"tick/month spread out over the clock days: {run.spread_clock(run.month_ms())}")
    check(abs(run.spread_clock(run.total_ms) - other.total_ms) < 0.001, "the clock's day spread out equals the clean run's")
    with redirect_stdout(io.StringIO()):
        check(br.main([str(held), "--vs", str(clean), "--last-date", br.date_of_day(last)]) == 0, "the report runs")
    text = (held / "REPORT.md").read_text(encoding="utf-8")
    for want in (f"Long month: K holds 1 (5200 ms on {br.date_of_day(START + 209)}, 13.0 times the median month; "
                 "median 400 ms over 10 measured months).",
                 "is +16.0 ms per game day (wall) and +15.9 ms of the clock's day.",
                 "Long month: none in L (no monthly update above 3 times its median month, 400 ms, over 10 measured months).",
                 "Only K holds a long month: the measured delta carries its excess; the spread-out rows compare like with like.",
                 "| ms per game day (wall) | 339.3 | 323.3 | +16.0 (+4.9%) |",
                 "| ms per game day (wall), the long month spread out | 323.3 | 323.3 | +0.0 (+0.0%) |",
                 "| main thread ms per game day (clock), the long month spread out | 323.3 | 323.3 | +0.0 (+0.0%) |",
                 "tick/month with the long month spread out: 13.3 ms per game day (L: 13.3, delta +0.0)."):
        check(want in text, f"REPORT.md lacks: {want}")
    lines = [line for line in text.splitlines() if line.startswith("Long month: K")]
    check(len(lines) == 1, "one line for burst.sh to copy")
    # Neither run holds one: no spread-out rows; a clock without tick/month says so.
    with redirect_stdout(io.StringIO()):
        br.main([str(clean), "--vs", str(clean), "--last-date", br.date_of_day(last)])
    text = (clean / "REPORT.md").read_text(encoding="utf-8")
    check("spread out" not in text and "Long month: none in L" in text, "no long month, no spread-out rows")


def main() -> int:
    first = START + 60
    with tempfile.TemporaryDirectory() as temp:
        a, b = Path(temp) / "A", Path(temp) / "B"
        write_run(a, 900.0, 300.0,
                  {"tick": 20000, "day/countries": 60000, "day/jobs": 40000, "modifiers/flush": 30000,
                   "day/fleets": 12000, "fleets/paths": 8000, "textures": 5000, "frame": 15000},
                  {OUTSIDE: 9400, "total": 200000, "cpu": 170000, "wait": 30000, "clock": 600}, [])
        log_b = [
            f"activity weekly_ai days {first - 30}-{first - 1} (30): planning days skipped 999; declined: planned: its own day 5 (1.0%)",
            f"activity weekly_ai days {first}-{first + 29} (30): planning days skipped 700; declined: planned: its own day 100 (12.5%)",
            f"activity weekly_ai days {first + 30}-{first + 59} (30): planning days skipped 800; declined: planned: its own day 100 (11.1%)",
            f"activity war_front_cadence days {first}-{first + 29} (30): at war, kept weekly (no front) 120; declined: at war, "
            f"daily (a front in the last 30 days) 30 (20.0%)",
            f"activity flag_simd days {first}-{first + 29} (30): NO WORK: scans 0; declined: short array 9 (100.0%)",
            f"activity byte_compare days {first}-{first + 29} (30): detour live 1 now",
            f"activity byte_compare days {first + 30}-{first + 59} (30): detour live 1 now",
            "an unrelated line, activity nothing",
        ]
        write_run(b, 600.0, 200.0,
                  {"tick": 15000, "day/countries": 30000, "day/jobs": 35000, "modifiers/flush": 30000,
                   "day/fleets": 6000, "fleets/paths": 4000, "textures": None, "frame": 10000},
                  {OUTSIDE: 9300, "total": 140000, "cpu": 120000, "wait": 20000, "clock": 700}, log_b, tail=12)

        check(br.read_run(b, 60).last_day == START + DAYS + 12, "without --last-date the tail is measured")
        run_b = br.read_run(b, 60, START + DAYS)
        check(run_b.first_day == first and run_b.last_day == START + DAYS, "the measured days start after the warm-up")
        check(abs(run_b.ms_per_day - 200.0) < 0.01, f"ms per game day over the measured days only: {run_b.ms_per_day}")
        check(run_b.clock_days == DAYS - 60 - UNWRITTEN,
              f"every measured clock day is read once, the paused one and the unwritten last ones absent: {run_b.clock_days}")
        check(run_b.parts["texture loads"] is None, "a phase the clock did not arm is missing, not 0")
        check(run_b.phases["day/fleets"] == ("fleets and movement", 6.0, 24.0), f"a phase's ms and calls: {run_b.phases['day/fleets']}")
        check(run_b.activity == {"weekly_ai": (1500, None), "war_front_cadence": (120, None), "flag_simd": (0, None),
                                 "byte_compare": (0, 1)},
              f"work counts only measured windows, labels with commas and digits keep their count, a state is not summed: "
              f"{run_b.activity}")
        check(any("did not arm: textures" in p for p in run_b.problems) and any("297 of the 298" in p for p in run_b.problems) and
              not any("ends at" in p for p in run_b.problems),
              f"the unarmed phase and the paused day are reported: {run_b.problems}")
        check(not any("add up" in p for p in run_b.problems), f"the parts add up to the day: {run_b.problems}")

        budget = Path(temp) / "budget.json"
        budget.write_text('{"total": 130, "countries and diplomacy": 25, "pops and jobs": 20}', encoding="utf-8")
        with redirect_stdout(io.StringIO()):
            code = br.main([str(b), "--vs", str(a), "--budget", str(budget), "--last-date", br.date_of_day(START + DAYS)])
        check(code == 0, "the report runs")
        text = (b / "REPORT.md").read_text(encoding="utf-8")
        for want in ("| ms per game day (wall) | 200.0 | 300.0 | -100.0 (-33.3%) |",
                     "| main thread ms per game day (clock) | 140.0 | 200.0 | -60.0 (-30.0%) |",
                     "| of which CPU | 120.0 | 170.0 | -50.0 (-29.4%) |",
                     "| of which waiting (mostly on the workers) | 20.0 | 30.0 | -10.0 (-33.3%) |",
                     "| the clock's own cost | 0.7 | 0.6 | +0.1 (+16.7%) |",
                     "The clock's own cost is 0.5% of the main thread's day.",
                     "| countries and diplomacy | 30.0 | 21.4% | 60.0 | -30.0 | 25.0 | +5.0 |",
                     "| pops and jobs | 35.0 | 25.0% | 40.0 | -5.0 | 20.0 | +15.0 |",
                     "| GUI and outliner | 10.0 | 7.1% | 15.0 | -5.0 | missing | missing |",
                     f"| {OUTSIDE} | 9.3 | 6.6% | 9.4 | -0.1 | missing | missing |",
                     "| clock | 0.7 | 0.5% | 0.6 | +0.1 | missing | missing |",
                     "| texture loads | missing | missing | 5.0 | missing | missing | missing |",
                     "Top 5 by cost: pops and jobs 35.0 ms; countries and diplomacy 30.0 ms; modifiers 30.0 ms; tick 15.0 ms; "
                     "GUI and outliner 10.0 ms.",
                     "Top 5 by gain against A: countries and diplomacy -30.0 ms; fleets and movement -10.0 ms; "
                     "GUI and outliner -5.0 ms; pops and jobs -5.0 ms; tick -5.0 ms.",
                     "| day/fleets | fleets and movement | 6.0 | 24 | 4.3% | -6.0 |",
                     "| textures | texture loads | missing | missing | missing | missing |",
                     "| weekly_ai | 1500 |", "| flag_simd | NO WORK |", "| byte_compare | in place: 1 |", "| budget, ms per game day | 130.0 |"):
            check(want in text, f"REPORT.md lacks: {want}")

        # Missing files read "missing", never 0; a clock file without its header line is refused by name.
        empty = Path(temp) / "C"
        empty.mkdir()
        with redirect_stdout(io.StringIO()):
            code = br.main([str(empty)])
        check(code == 0, "a run with no files still reports")
        text = (empty / "REPORT.md").read_text(encoding="utf-8")
        check("| ms per game day (wall) | missing |" in text and "No phase clock data" in text and "no threads.csv" in text and
              "no watch/watch.csv" in text, "absent data reads missing")
        bad = Path(temp) / "D"
        write_run(bad, 600.0, 200.0, {p: 1000 for p in PHASES}, {"total": 9000}, [])
        clock = bad / "stellaris_mt_clock.csv"
        clock.write_text("\n".join(clock.read_text(encoding="utf-8").splitlines()[1:]) + "\n", encoding="utf-8")
        check(any("not a phase_clock header" in p for p in br.read_run(bad, 60).problems), "a clock file without its header is reported")
        broken = Path(temp) / "F"
        write_run(broken, 600.0, 200.0, {p: 1000 for p in PHASES}, {OUTSIDE: 500, "total": 9000, "clock": 100}, [])
        check(any("add up to 8.60 ms per game day, its day to 9.00 ms" in p for p in br.read_run(broken, 60).problems),
              "a day whose parts do not add up is reported")
        late = Path(temp) / "E"
        write_run(late, 600.0, 200.0, {p: 1000 for p in PHASES}, {"total": 9000}, [])
        clock = late / "stellaris_mt_clock.csv"
        clock.write_text("\n".join(clock.read_text(encoding="utf-8").splitlines()[:-20]) + "\n", encoding="utf-8")
        check(any("ends at" in p and "23 days before" in p for p in br.read_run(late, 60).problems),
              "a clock file that stops well before the run is reported")
        check(br.main([str(Path(temp) / "nothing")]) == 2, "a run that is not a folder is refused")
        check(br.main([str(b), "--last-date", "2378-01-22"]) == 2, "a last date that is not a game date is refused")
        check("Long month: not looked for in B (the clock has no tick/month)." in (b / "REPORT.md").read_text(encoding="utf-8"),
              "a clock without tick/month says the long month was not looked for")
        check_long_month(Path(temp))
    print("bench report: ms per game day after the warm-up, the clock's day, subsystems as parts that add up to the day, "
          "deltas, budget, top 5, phases with calls, activity work and missing data, from two synthetic runs; the long "
          "month flagged and spread out")
    return 0


if __name__ == "__main__":
    sys.exit(main())
