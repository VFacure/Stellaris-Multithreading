"""One bench burst, per subsystem: where the main thread's time went each game day, against another run and the budget.

    python tools/bench_report.py <run dir> [--vs <run dir>] [--budget <budget.json>] [--warmup-days 60]
                                 [--last-date YYYY.MM.DD]

A run folder is what research/private/bench/burst.sh leaves in bench/runs/<label>/:
- watch/watch.csv (tools/run_watch.py): the in-game date every few seconds. Milliseconds per game day come from it,
  after the warm-up days that follow the first date read, up to --last-date (rows after it, such as a capture taken
  once the timed year is over, are dropped); the measured days bound every other figure.
- threads.csv (bench/thread_sampler.ps1): per-thread CPU. The busiest thread's median says whether one thread is pegged.
- stellaris_mt_clock.csv: the phase clock's daily file, read only through tools/subsystem_clock.py, whose docstring
  holds its format.
- stellaris_mt.log: every feature's 30-day activity lines.

What it prints, and writes to <run dir>/REPORT.md:
1. The run: ms per game day (wall), the main thread's day by the clock (wall, CPU, waiting), the clock's own cost, the
   busiest thread and the whole process, each against --vs.
2. Per subsystem, by cost: ms per game day, share of the main thread's day, the delta against --vs, and the distance
   to the budget (--budget: a JSON object of subsystem -> ms per game day, `total` for the whole day). Every row the
   clock reports is a part of the day except the waiting, which overlaps them: the time no span covers and the clock's
   own cost are parts too, and the parts add up to the main thread's day (a day that does not is reported). Then the
   top 5 by cost, and with --vs the top 5 by gain.
3. Per phase: its subsystem, ms and calls per game day, its share and its delta.
4. The features' work over the measured days, from their activity lines; a feature whose work is a state (a detour
   or a patch in place) shows its last window's state.
A figure that is missing reads "missing", never 0: a file, a day or a phase the clock did not arm.

The long month. On the canon save one monthly update in some runs takes about 5 s instead of about 0.4 s: a game event
(vanilla runs have it too) whose date varies from run to run, so it falls inside some one-year bursts and not others
and moves the day by about 17 ms. Any measured monthly update (the clock's tick/month) above three times the run's
median month is flagged by its day and size. The report then gives the wall time per day, the clock's day and
tick/month twice: as measured, and with the long month's excess over the median month spread over the measured days
(the day it would have cost as a typical month). The line that names it starts with "Long month:"; with --vs it says
which run holds one.

Standard library only. It reads the run's files and writes REPORT.md; it never starts or touches the game.
"""
from __future__ import annotations

import argparse
import csv
import json
import re
import statistics
import sys
from dataclasses import dataclass, field
from pathlib import Path

import subsystem_clock

CLOCK_FILE = "stellaris_mt_clock.csv"
# The clock writes its file every this many game days, so a burst's last days may not be in it yet; they are dropped
# like the warm-up (tools/subsystem_clock.py).
CLOCK_WRITE_DAYS = 5
# subsystem_clock.per_subsystem's rows that are not a part of the day: the waiting overlaps the parts. Every other row,
# the time no span covers and the clock's own cost included, is one, and the parts add up to the main thread's day.
NOT_PARTS = ("waiting",)
# How far the parts may miss the day's total, in ms per game day, before the report says so (rounding of the means).
IDENTITY_MS = 0.01
TOP = 5
# The long month (the docstring): the phase whose days are the monthly updates, the factor over the run's median month
# that flags one, and the fewest measured months a median is taken of.
MONTH_PHASE = "tick/month"
LONG_FACTOR = 3.0
MIN_MONTHS = 3
ACTIVITY = re.compile(r"^activity (\S+) days (-?\d+)-(-?\d+) \((\d+)\): (.*)$")
ITEM = re.compile(r"(.+?) (\d+)( now)?(?:, |$)")


def day_of_date(text: str) -> int | None:
    """The engine's day number of a game date YYYY.MM.DD (360-day years, 30-day months), or None."""
    m = re.fullmatch(r"(\d{3,4})\.(\d{2})\.(\d{2})", text.strip())
    if not m:
        return None
    year, month, day = map(int, m.groups())
    return year * 360 + (month - 1) * 30 + day - 1


def date_of_day(day: int) -> str:
    return f"{day // 360}.{(day % 360) // 30 + 1:02d}.{day % 30 + 1:02d}"


def number(text: str | None) -> float | None:
    try:
        return float(text)
    except (TypeError, ValueError):
        return None


def mean(days: list[dict], column: str) -> float | None:
    """A column's mean per game day over the given days; None when the clock never wrote it."""
    values = [d.get(column) for d in days]
    if all(v is None for v in values):
        return None
    return sum(v for v in values if v is not None) / len(days)


def mean_ms(days: list[dict], column: str) -> float | None:
    """A microseconds column as ms per game day."""
    value = mean(days, column)
    return None if value is None else value / 1000.0


@dataclass
class LongMonth:
    day: int
    ms: float          # the monthly update's time that day (the clock's tick/month)
    median_ms: float   # the run's median measured month

    @property
    def excess_ms(self) -> float:
        return self.ms - self.median_ms


@dataclass
class Run:
    folder: Path
    first_day: int | None = None       # the measured days (after the warm-up), from watch.csv
    last_day: int | None = None
    ms_per_day: float | None = None    # wall time per game day over the measured days
    busiest_thread: float | None = None
    process_cpu: float | None = None
    clock_days: int = 0
    total_ms: float | None = None      # the clock's main-thread day: wall, CPU, waiting, its own cost
    cpu_ms: float | None = None
    waiting_ms: float | None = None
    overhead_ms: float | None = None
    parts: dict[str, float | None] = field(default_factory=dict)   # subsystem (and frame) -> ms per game day
    phases: dict[str, tuple[str, float | None, float | None]] = field(default_factory=dict)  # phase -> subsystem, ms, calls
    # feature -> (work counted over the measured days, the last window's state for a feature that reports one "now")
    activity: dict[str, tuple[int, int | None]] = field(default_factory=dict)
    problems: list[str] = field(default_factory=list)
    months: int | None = None          # measured monthly updates; None when the clock has no tick/month
    month_median_ms: float | None = None
    long_months: list[LongMonth] = field(default_factory=list)

    @property
    def label(self) -> str:
        return self.folder.name

    def long_excess_ms(self) -> float:
        return sum(m.excess_ms for m in self.long_months)

    def spread_wall(self) -> float | None:
        """ms per game day (wall) with the long months' excess spread over the measured days."""
        if self.ms_per_day is None or self.first_day is None or self.last_day is None:
            return None
        return self.ms_per_day - self.long_excess_ms() / (self.last_day - self.first_day)

    def spread_clock(self, value: float | None) -> float | None:
        """A per-clock-day mean (the clock's day, tick/month) with the long months' excess spread over the clock days."""
        if value is None or not self.clock_days:
            return None
        return value - self.long_excess_ms() / self.clock_days

    def month_ms(self) -> float | None:
        return self.phases[MONTH_PHASE][1] if MONTH_PHASE in self.phases else None

    def day_ms(self) -> float | None:
        """The day the shares are taken of: the clock's main-thread day, else the wall time per day."""
        return self.total_ms if self.total_ms is not None else self.ms_per_day

    def subsystems(self) -> dict[str, float | None]:
        return dict(self.parts)


def read_watch(run: Run, warmup_days: int, last_day: int | None) -> None:
    path = run.folder / "watch" / "watch.csv"
    if not path.exists():
        run.problems.append("no watch/watch.csv")
        return
    rows = []
    with path.open(encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            day, seconds = day_of_date(row.get("date", "")), number(row.get("seconds"))
            if day is not None and seconds is not None:
                rows.append((day, seconds))
    if not rows:
        run.problems.append("watch.csv holds no game date")
        return
    start = rows[0][0] + warmup_days
    measured = [r for r in rows if r[0] >= start and (last_day is None or r[0] <= last_day)]
    if len(measured) < 2 or measured[-1][0] == measured[0][0]:
        run.problems.append(f"watch.csv does not reach past the warm-up ({date_of_day(start)})")
        return
    (d0, s0), (d1, s1) = measured[0], measured[-1]
    run.first_day, run.last_day = d0, d1
    run.ms_per_day = (s1 - s0) * 1000.0 / (d1 - d0)


def read_threads(run: Run) -> None:
    path = run.folder / "threads.csv"
    if not path.exists():
        run.problems.append("no threads.csv")
        return
    with path.open(encoding="utf-8", newline="") as f:
        rows = list(csv.DictReader(f))
    busiest = [v for v in (number(r.get("t1")) for r in rows) if v is not None]
    total = [v for v in (number(r.get("total_pct")) for r in rows) if v is not None]
    run.busiest_thread = statistics.median(busiest) if busiest else None
    run.process_cpu = statistics.median(total) if total else None


def read_clock(run: Run) -> None:
    path = run.folder / CLOCK_FILE
    if not path.exists():
        run.problems.append(f"no {CLOCK_FILE}")
        return
    try:
        clock = subsystem_clock.read_clock_csv(path)
    except ValueError as error:
        run.problems.append(str(error))
        return
    if run.first_day is None:
        run.problems.append(f"{CLOCK_FILE} is not read without the measured days from watch.csv")
        return
    end = min(run.last_day, max((d["day"] for d in clock.days), default=run.first_day - 1))
    days = [d for d in clock.days if run.first_day <= d["day"] <= end]
    run.clock_days = len(days)
    if not days:
        run.problems.append(f"{CLOCK_FILE} holds no measured day")
        return
    if run.last_day - end >= CLOCK_WRITE_DAYS:
        run.problems.append(f"{CLOCK_FILE} ends at {date_of_day(end)}, {run.last_day - end} days before the run's last date")
    run.total_ms, run.cpu_ms = mean_ms(days, "total_us"), mean_ms(days, "cpu_us")
    table = subsystem_clock.per_subsystem(clock, run.first_day, end)
    run.waiting_ms, run.overhead_ms = table.get("waiting"), table.get("clock")
    run.parts = {name: value for name, value in table.items() if name not in NOT_PARTS}
    known = sum(v for v in run.parts.values() if v is not None)
    if run.total_ms is not None and abs(known - run.total_ms) > IDENTITY_MS:
        run.problems.append(f"the clock's parts add up to {known:.2f} ms per game day, its day to {run.total_ms:.2f} ms")
    for phase, subsystem in clock.phases.items():
        run.phases[phase] = (subsystem, mean_ms(days, f"{phase}_us"), mean(days, f"{phase}_calls"))
    if MONTH_PHASE in clock.phases and run.phases[MONTH_PHASE][1] is not None:
        months = [(d["day"], d[f"{MONTH_PHASE}_us"] / 1000.0) for d in days if d.get(f"{MONTH_PHASE}_us")]
        run.months = len(months)
        if len(months) >= MIN_MONTHS:
            median = statistics.median(value for _, value in months)
            run.month_median_ms = median
            run.long_months = [LongMonth(day, value, median) for day, value in months
                               if median > 0 and value > LONG_FACTOR * median]
    unarmed = [p for p, (_, value, _) in run.phases.items() if value is None]
    if unarmed:
        run.problems.append(f"phases the clock did not arm: {', '.join(unarmed)} (stellaris_mt.log says why)")
    if len(days) < end - run.first_day + 1:
        run.problems.append(f"{CLOCK_FILE} has {len(days)} of the {end - run.first_day + 1} measured days "
                            "(a paused or loading day has no row)")


def read_activity(run: Run) -> None:
    path = run.folder / "stellaris_mt.log"
    if not path.exists():
        run.problems.append("no stellaris_mt.log")
        return
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = ACTIVITY.match(line.strip())
        if not m:
            continue
        name, first = m.group(1), int(m.group(2))
        if run.first_day is not None and first < run.first_day:
            continue
        body = m.group(5)
        if body.startswith("NO WORK: "):
            body = body[len("NO WORK: "):]
        work_part = re.split(r"; (?:other|declined): |^(?:other|declined): ", body)[0]
        items = ITEM.findall(work_part)
        work = sum(int(n) for _, n, now in items if not now)
        states = [int(n) for _, n, now in items if now]
        before, state = run.activity.get(name, (0, None))
        run.activity[name] = (before + work, sum(states) if states else state)


def read_run(folder: Path, warmup_days: int, last_day: int | None = None) -> Run:
    run = Run(folder)
    read_watch(run, warmup_days, last_day)
    read_threads(run)
    read_clock(run)
    read_activity(run)
    return run


def ms(value: float | None) -> str:
    return "missing" if value is None else f"{value:.1f}"


def signed(value: float | None) -> str:
    return "missing" if value is None else f"{value:+.1f}"


def percent(part: float | None, whole: float | None) -> str:
    return "missing" if part is None or not whole else f"{100.0 * part / whole:.1f}%"


def difference(a: float | None, b: float | None) -> float | None:
    return None if a is None or b is None else a - b


def long_month_line(run: Run) -> str:
    """One line on the run's long month: what it is, or why there is none."""
    if run.months is None:
        return f"Long month: not looked for in {run.label} (the clock has no {MONTH_PHASE})."
    if run.month_median_ms is None:
        return f"Long month: not looked for in {run.label} ({run.months} measured months, fewer than {MIN_MONTHS})."
    if not run.long_months:
        return (f"Long month: none in {run.label} (no monthly update above {LONG_FACTOR:g} times its median month, "
                f"{run.month_median_ms:.0f} ms, over {run.months} measured months).")
    months = "; ".join(f"{m.ms:.0f} ms on {date_of_day(m.day)}, {m.ms / m.median_ms:.1f} times the median month" for m in run.long_months)
    return (f"Long month: {run.label} holds {len(run.long_months)} ({months}; median {run.month_median_ms:.0f} ms over "
            f"{run.months} measured months). On the canon save such a month is a one-off of the game's (vanilla runs "
            f"have it too). Its excess, spread over the measured days, is {signed(difference(run.ms_per_day, run.spread_wall()))} ms per game day (wall) and "
            f"{signed(difference(run.total_ms, run.spread_clock(run.total_ms)))} ms of the clock's day. Compare the "
            "spread-out figures.")


def report(run: Run, other: Run | None, budget: dict[str, float]) -> list[str]:
    out = [f"# Bench run {run.label}", ""]
    out += ["| | This run" + (f" | {other.label} | Delta |" if other else " |"),
            "|---|---" + ("|---|---|" if other else "|")]

    def row(name: str, mine: float | None, theirs: float | None) -> None:
        line = f"| {name} | {ms(mine)}"
        if other:
            delta = difference(mine, theirs)
            ratio = "" if delta is None or not theirs else f" ({100.0 * delta / theirs:+.1f}%)"
            line += f" | {ms(theirs)} | {signed(delta)}{ratio}"
        out.append(line + " |")

    def theirs(attribute: str) -> float | None:
        return getattr(other, attribute) if other else None

    row("ms per game day (wall)", run.ms_per_day, theirs("ms_per_day"))
    row("main thread ms per game day (clock)", run.total_ms, theirs("total_ms"))
    long = bool(run.long_months or (other and other.long_months))
    if long:
        row("ms per game day (wall), the long month spread out", run.spread_wall(), other.spread_wall() if other else None)
        row("main thread ms per game day (clock), the long month spread out", run.spread_clock(run.total_ms),
            other.spread_clock(other.total_ms) if other else None)
    row("of which CPU", run.cpu_ms, theirs("cpu_ms"))
    row("of which waiting (mostly on the workers)", run.waiting_ms, theirs("waiting_ms"))
    row("the clock's own cost", run.overhead_ms, theirs("overhead_ms"))
    row("busiest thread, median %", run.busiest_thread, theirs("busiest_thread"))
    row("process CPU, median % of one core", run.process_cpu, theirs("process_cpu"))
    if "total" in budget:
        out.append(f"| budget, ms per game day | {ms(budget['total'])}" + (" | | |" if other else " |"))
    measured = (f"{date_of_day(run.first_day)} to {date_of_day(run.last_day)} ({run.last_day - run.first_day} days)"
                if run.first_day is not None and run.last_day is not None else "missing")
    out += ["", f"Measured days: {measured}. Clock days read: {run.clock_days}. The clock's own cost is "
            f"{percent(run.overhead_ms, run.day_ms())} of the main thread's day.", "", long_month_line(run)]
    if other:
        out.append(long_month_line(other))
        if long:
            holders = [r.label for r in (run, other) if r.long_months]
            out.append(f"Only {holders[0]} holds a long month: the measured delta carries its excess; the spread-out "
                       "rows compare like with like." if len(holders) == 1 else
                       "Both runs hold a long month: compare the spread-out rows.")
    out.append("")

    mine, then = run.subsystems(), (other.subsystems() if other else {})
    day = run.day_ms()
    out += ["## Subsystems by cost", ""]
    if not mine:
        out += ["No phase clock data: no subsystem figures.", ""]
    else:
        names = sorted(set(mine) | set(then), key=lambda n: (-(mine.get(n) or 0.0), n))
        head, rule = "| Subsystem | ms per game day | Share of the day |", "|---|---|---|"
        if other:
            head, rule = head + f" {other.label} | Delta |", rule + "---|---|"
        if budget:
            head, rule = head + " Budget | Over budget |", rule + "---|---|"
        out += [head, rule]
        for name in names:
            value = mine.get(name)
            line = f"| {name} | {ms(value)} | {percent(value, day)} |"
            if other:
                line += f" {ms(then.get(name))} | {signed(difference(value, then.get(name)))} |"
            if budget:
                line += f" {ms(budget.get(name))} | {signed(difference(value, budget.get(name)))} |"
            out.append(line)
        out.append("")
        measured_names = [n for n in names if mine.get(n) is not None]
        out.append(f"Top {TOP} by cost: " + "; ".join(f"{n} {ms(mine[n])} ms" for n in measured_names[:TOP]) + ".")
        if other:
            both = [n for n in measured_names if then.get(n) is not None]
            gains = sorted(both, key=lambda n: (mine[n] - then[n], n))[:TOP]
            out.append(f"Top {TOP} by gain against {other.label}: " +
                       "; ".join(f"{n} {signed(mine[n] - then[n])} ms" for n in gains) + ".")
        out.append("")
    if run.phases:
        out += ["## Phases", "", "| Phase | Subsystem | ms per game day | Calls per game day | Share of the day |" +
                (" Delta |" if other else ""), "|---|---|---|---|---|" + ("---|" if other else "")]
        for name, (subsystem, value, calls) in sorted(run.phases.items(), key=lambda kv: (-(kv[1][1] or 0.0), kv[0])):
            line = f"| {name} | {subsystem} | {ms(value)} | {'missing' if calls is None else f'{calls:.0f}'} | {percent(value, day)} |"
            if other:
                line += f" {signed(difference(value, other.phases[name][1] if name in other.phases else None))} |"
            out.append(line)
        out.append("")
        if long:
            mine_month = run.spread_clock(run.month_ms())
            line = f"{MONTH_PHASE} with the long month spread out: {ms(mine_month)} ms per game day"
            if other:
                theirs_month = other.spread_clock(other.month_ms())
                line += f" ({other.label}: {ms(theirs_month)}, delta {signed(difference(mine_month, theirs_month))})"
            out += [line + ".", ""]
    out += ["## The features' work over the measured days", ""]
    if not run.activity:
        out += ["No activity lines.", ""]
    else:
        days = (run.last_day - run.first_day) if run.first_day is not None and run.last_day is not None else None
        out += ["| Feature | Work | Per game day |", "|---|---|---|"]
        for name, (work, state) in sorted(run.activity.items(), key=lambda kv: (-kv[1][0], kv[0])):
            shown = work if work else (f'in place: {state}' if state is not None else 'NO WORK')
            out.append(f"| {name} | {shown} | {f'{work / days:.1f}' if days and work else '-'} |")
        out.append("")
    problems = [f"- {run.label}: {p}" for p in run.problems] + [f"- {other.label}: {p}" for p in (other.problems if other else [])]
    if problems:
        out += ["## Missing data", "", *problems, ""]
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("run", type=Path)
    parser.add_argument("--vs", type=Path)
    parser.add_argument("--budget", type=Path)
    parser.add_argument("--warmup-days", type=int, default=60)
    parser.add_argument("--last-date", help="the timed window's last game date, YYYY.MM.DD")
    args = parser.parse_args(argv)
    if not args.run.is_dir() or (args.vs and not args.vs.is_dir()):
        print("a run is a folder (research/private/bench/runs/<label>)", file=sys.stderr)
        return 2
    budget = {}
    if args.budget:
        budget = {str(k): float(v) for k, v in json.loads(args.budget.read_text(encoding="utf-8")).items()}
    last_day = day_of_date(args.last_date) if args.last_date else None
    if args.last_date and last_day is None:
        print(f"--last-date {args.last_date}: not a game date YYYY.MM.DD", file=sys.stderr)
        return 2
    run = read_run(args.run, args.warmup_days, last_day)
    other = read_run(args.vs, args.warmup_days, last_day) if args.vs else None
    text = "\n".join(report(run, other, budget)) + "\n"
    (args.run / "REPORT.md").write_text(text, encoding="utf-8", newline="\n")
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
