"""The README's speed charts, averaged over every timed run we have.

    python tools/make_evidence_charts.py [--runs FILE] [--out docs/img] [--stats FILE] [--no-png]

Four setups: an unmodded game (VF's Buildings only) without and with the mod, and a modded game (the owner's playset,
52 to 63 mods) without and with it. Every run is a Small galaxy (400 stars) with 10 AI empires on Admiral, in observer
mode at the fastest speed, on the same PC.

The run list (`research/private/evidence/runs.json`, not in git) names each timed run, how it was timed, its setup,
and whether the charts use it and why. A run with the mod counts only when its build was within 10% of 1.0's day
time on the same-save benchmark. No unmodded game was timed with such a build, so the unmodded line with the mod comes
from early development builds (November 2026) and is labelled that way: a lower bound for 1.0.

The timing files it reads, all under `research/private`:

- `days`: a year logger's CSV, one row per game day seen (`game_day`, wall `seconds`);
- `saves`: a save timer's CSV, one row per autosave (`date`, `wall_s` and `game_days` since the one before);
- `sitting`: a sitting kit's `result.json`, the wall time of every game day;
- `history`: a folder of saves named `<date>.sav`, timed by their file times;
- `bench`: a lettered run in `bench/RUNS.md`, one game year on the 2368 save (ms per day and days counted).

Each run's time is split into 5-year steps. A step is the run's mean ms per game day over the days it timed in those
five years, kept when it timed at least 50 of them. A setup's line is a chain-linked average of its runs: it starts
at their plain mean and moves from step to step by the mean change of the runs timed at both steps, so a heavier or
lighter galaxy joining or leaving doesn't make it jump. Each run is also drawn on its own, thin. Stellaris counts
360-day years of 30-day months.

It writes each chart as an SVG in a light and a dark variant, and a PNG of each at twice the size when Chrome or Edge
is installed (run headless, so no window opens). With --stats it also writes every number behind the charts as JSON.
Standard library only; it never starts or touches the game.
"""
import argparse
import csv
import json
import math
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path
from xml.sax.saxutils import escape

ROOT = Path(__file__).resolve().parent.parent
PRIVATE = ROOT / "research" / "private"
RUNS = PRIVATE / "evidence" / "runs.json"
DAYS_PER_YEAR = 360
STEP_YEARS = 5
STEP_DAYS = STEP_YEARS * DAYS_PER_YEAR
MIN_STEP_DAYS = 50
# No game day at the fastest speed takes a minute; a longer gap between two logged days is a pause or a load.
MAX_SECONDS_PER_DAY = 60.0
# The game keeps its date in memory as hours; hours // 24 minus this is the day number (tools/run_watch.py).
DAY_OFFSET = 63327312 // 24 - 813632
FONT = "-apple-system, BlinkMacSystemFont, 'Segoe UI', 'Noto Sans', Helvetica, Arial, sans-serif"

SETUPS = ("modded_on", "modded_off", "vanilla_off", "vanilla_on")
NAMES = {
    "modded_on": "Modded + Stellaris Multithreading 1.0",
    "modded_off": "Modded",
    "vanilla_off": "Unmodded",
    "vanilla_on": "Unmodded + early development builds",
}
# Light and dark variants for GitHub's two themes: the first four slots of a categorical palette checked for
# colour-blind separation on both surfaces, in a fixed order, one per setup.
THEMES = {
    "light": dict(surface="#ffffff", ink="#1f2328", muted="#59636e", grid="#e8ebef", axis="#c2c7cd",
                  modded_on="#257de0", modded_off="#f47230", vanilla_off="#00b894", vanilla_on="#f2a600"),
    "dark": dict(surface="#0d1117", ink="#e6edf3", muted="#9198a1", grid="#21262d", axis="#3d444d",
                 modded_on="#338ced", modded_off="#e76624", vanilla_off="#00a888", vanilla_on="#d28e05"),
}


def day_number(date: str) -> int:
    y, m, d = (int(p) for p in date.split("."))
    return y * DAYS_PER_YEAR + (m - 1) * 30 + d - 1


# ---- Reading the runs: each reader returns intervals (first day, end day, wall seconds) over days first..end-1 ----

def read_days(path: Path) -> list:
    intervals, last = [], None
    with open(path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            day, seconds = int(row["game_day"]), float(row["seconds"])
            if day < 2000 * DAYS_PER_YEAR:  # the loading screen's placeholder date
                continue
            if last is not None and day > last[0]:
                intervals.append((last[0], day, seconds - last[1]))
            last = (day, seconds)
    return intervals


def read_saves(path: Path) -> list:
    intervals = []
    with open(path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if row["wall_s"]:
                end = day_number(row["date"])
                intervals.append((end - int(row["game_days"]), end, float(row["wall_s"])))
    return intervals


def read_sitting(path: Path) -> list:
    run = json.loads(path.read_text(encoding="utf-8"))["run"]
    intervals = []
    day, seconds = run["start_hours"] // 24 - DAY_OFFSET, 0.0
    for t, hours in zip(run["day_times"], run["day_dates"]):
        d = hours // 24 - DAY_OFFSET
        if d > day:
            intervals.append((day, d, t - seconds))
        day, seconds = d, t
    return intervals


def read_history(folder: Path) -> list:
    saves = sorted((day_number(p.stem), p.stat().st_mtime) for p in folder.glob("*.sav")
                   if re.fullmatch(r"\d{4}\.\d\d\.\d\d", p.stem))
    return [(a[0], b[0], b[1] - a[1]) for a, b in zip(saves, saves[1:])]


def read_bench(path: Path, letter: str) -> list:
    """One lettered run of the 2368 benchmark: ms per day over the days it counted, from 2368.03.01 on."""
    for line in path.read_text(encoding="utf-8").splitlines():
        cells = [c.strip() for c in line.split("|")]
        if len(cells) > 5 and cells[1] == letter:
            ms = float(cells[3])
            days = int(re.search(r"(\d+) days", cells[6]).group(1)) if re.search(r"(\d+) days", cells[6]) else 280
            first = day_number("2368.03.01")
            return [(first, first + days, ms * days / 1000)]
    raise SystemExit(f"bench run {letter} not found in {path}")


def read_run(entry: dict) -> list:
    """The intervals of one run-list entry, without the gaps longer than a game day can take."""
    path = PRIVATE / entry["path"]
    kind = entry["kind"]
    if kind == "bench":
        intervals = read_bench(path, entry["letter"])
    else:
        intervals = {"days": read_days, "saves": read_saves, "sitting": read_sitting, "history": read_history}[kind](path)
    if kind in ("days", "sitting"):
        intervals = [i for i in intervals if i[2] <= MAX_SECONDS_PER_DAY * (i[1] - i[0])]
    return intervals


def steps(intervals: list) -> dict:
    """{step start year: (ms per day, days timed, mean day)} for every 5-year step with at least 50 days timed."""
    wall, days, daysum = {}, {}, {}
    for first, end, seconds in intervals:
        if end <= first:
            continue
        rate = seconds / (end - first)
        day = first
        while day < end:
            s = day // STEP_DAYS
            stop = min(end, (s + 1) * STEP_DAYS)
            wall[s] = wall.get(s, 0.0) + rate * (stop - day)
            days[s] = days.get(s, 0) + stop - day
            daysum[s] = daysum.get(s, 0.0) + (day + stop - 1) / 2 * (stop - day)
            day = stop
    return {s * STEP_YEARS: (wall[s] * 1000 / days[s], days[s], daysum[s] / days[s])
            for s in sorted(wall) if days[s] >= MIN_STEP_DAYS}


def linked(d: dict):
    """The setup's line: a chain-linked average. A stretch starts at the plain mean of its runs; each next step moves by
    the mean change of the runs timed at both steps. A run joining or leaving then changes the line's course only by
    its own trend, not by how heavy its galaxy is, so the line never jumps when the set of runs changes."""
    st = d["steps"]
    years = sorted(st)
    for i, y in enumerate(years):
        prev = years[i - 1] if i else None
        both = [r["steps"] for r in d["runs"] if prev in r["steps"] and y in r["steps"]] if prev == y - STEP_YEARS else []
        if both:
            st[y]["ms"] = st[prev]["ms"] * statistics.mean(r[y][0] / r[prev][0] for r in both)
        else:
            st[y]["ms"] = st[y]["mean"]


def setup_of(entry: dict) -> str:
    return f"{entry['setup']}_{'on' if entry['mod'] else 'off'}"


def load(runs_file: Path) -> dict:
    """Per setup: its runs (entries sharing a `merge` key are one game) and their 5-year steps."""
    entries = json.loads(runs_file.read_text(encoding="utf-8"))["runs"]
    groups = {}
    for e in entries:
        if e["used"]:
            groups.setdefault((setup_of(e), e.get("merge") or e["id"]), []).append(e)
    data = {k: dict(runs=[], steps={}) for k in SETUPS}
    for (setup, run_id), members in groups.items():
        intervals = [i for e in members for i in read_run(e)]
        data[setup]["runs"].append(dict(id=run_id, steps=steps(intervals), entries=[e["id"] for e in members]))
    for setup, d in data.items():
        by_step = {}
        for r in d["runs"]:
            for year, (ms, days, mean_day) in r["steps"].items():
                by_step.setdefault(year, []).append((ms, mean_day))
        d["steps"] = {y: dict(mean=statistics.mean(v[0] for v in vals), lo=min(v[0] for v in vals),
                              hi=max(v[0] for v in vals), n=len(vals), x=statistics.mean(v[1] for v in vals) / DAYS_PER_YEAR)
                      for y, vals in sorted(by_step.items())}
        linked(d)
    return data


# ---- The numbers behind the charts ----

def pair_stats(off: dict, on: dict, periods) -> dict:
    """Speed-up of `on` over `off` from the 5-year steps both have: per period, overall, lowest and highest step."""
    common = [y for y in off if y in on]
    out = dict(steps={str(y): round(off[y]["ms"] / on[y]["ms"], 3) for y in common}, periods=[])
    for a, b in periods:
        ys = [y for y in common if a <= y < b]
        if ys:
            out["periods"].append(dict(years=f"{a}-{b}", steps=len(ys), off_ms=statistics.mean(off[y]["ms"] for y in ys),
                                       on_ms=statistics.mean(on[y]["ms"] for y in ys),
                                       speedup=sum(off[y]["ms"] for y in ys) / sum(on[y]["ms"] for y in ys),
                                       runs_off=max(off[y]["n"] for y in ys), runs_on=max(on[y]["n"] for y in ys)))
    if common:
        out["overall"] = sum(off[y]["ms"] for y in common) / sum(on[y]["ms"] for y in common)
        r = {y: off[y]["ms"] / on[y]["ms"] for y in common}
        out["lowest"] = dict(step=min(r, key=r.get), speedup=min(r.values()))
        out["highest"] = dict(step=max(r, key=r.get), speedup=max(r.values()))
    return out


def span_seconds(setup_steps: dict, a: int, b: int) -> float | None:
    """Real seconds for game years a..b-1 from the 5-year means; None when a step in it is missing."""
    total = 0.0
    for y in range(a, b, STEP_YEARS):
        if y not in setup_steps:
            return None
        total += setup_steps[y]["ms"] * STEP_DAYS / 1000
    return total


SPANS = {"vanilla": (2350, 2400), "modded": (2200, 2300)}
PERIODS = [(2200, 2225), (2225, 2250), (2250, 2275), (2275, 2300), (2300, 2350), (2350, 2375), (2375, 2405)]


def build_stats(data: dict) -> dict:
    stats = dict(runs={k: dict(count=len(d["runs"]), ids=[r["id"] for r in d["runs"]]) for k, d in data.items()},
                 steps={k: {str(y): s for y, s in d["steps"].items()} for k, d in data.items()})
    for game in ("vanilla", "modded"):
        off, on = data[f"{game}_off"]["steps"], data[f"{game}_on"]["steps"]
        stats[game] = pair_stats(off, on, PERIODS)
        a, b = SPANS[game]
        stats[game]["span"] = dict(years=f"{a}-{b}", off_seconds=span_seconds(off, a, b), on_seconds=span_seconds(on, a, b))
    return stats


# ---- Drawing ----

def duration(seconds: float) -> str:
    """1 h 19 min, 48 min, 4 min 5 s, 28 s: seconds only under ten minutes."""
    if seconds >= 600:
        h, m = divmod(round(seconds / 60), 60)
        return f"{h} h {m:02d} min" if h else f"{m} min"
    m, s = divmod(round(seconds), 60)
    if m:
        return f"{m} min {s} s" if s else f"{m} min"
    return f"{s} s"


@dataclass
class Svg:
    width: int
    height: int
    theme: dict
    parts: list = field(default_factory=list)

    def add(self, s: str):
        self.parts.append(s)

    def text(self, x, y, s, size=12, fill=None, anchor="start", weight=400):
        self.add(f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" font-weight="{weight}" fill="{fill or self.theme["ink"]}" '
                 f'text-anchor="{anchor}">{escape(s)}</text>')

    def line(self, x1, y1, x2, y2, stroke, width=1.0, dash=None):
        d = f' stroke-dasharray="{dash}"' if dash else ""
        self.add(f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" stroke="{stroke}" stroke-width="{width}"{d}/>')

    def path(self, d, stroke, width=2.0, opacity=None):
        o = f' stroke-opacity="{opacity}"' if opacity is not None else ""
        self.add(f'<path d="{d}" fill="none" stroke="{stroke}"{o} stroke-width="{width}" stroke-linejoin="round" '
                 f'stroke-linecap="round"/>')

    def circle(self, x, y, r, fill, ring=None):
        ring_attr = f' stroke="{ring}" stroke-width="2"' if ring else ""
        self.add(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="{r}" fill="{fill}"{ring_attr}/>')

    def bar(self, x, y, w, h, fill, round_end=True):
        """A horizontal bar anchored at x; only its data end is rounded (4 px)."""
        r = min(4.0, w / 2, h / 2) if round_end else 0
        if r <= 0:
            self.add(f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" fill="{fill}"/>')
            return
        self.add(f'<path d="M{x:.1f},{y:.1f} H{x + w - r:.1f} A{r},{r} 0 0 1 {x + w:.1f},{y + r:.1f} V{y + h - r:.1f} '
                 f'A{r},{r} 0 0 1 {x + w - r:.1f},{y + h:.1f} H{x:.1f} Z" fill="{fill}"/>')

    def render(self, title: str, desc: str) -> str:
        return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.width}" height="{self.height}" '
                f'viewBox="0 0 {self.width} {self.height}" font-family="{FONT}" role="img">\n'
                f'<title>{escape(title)}</title>\n<desc>{escape(desc)}</desc>\n'
                f'<rect width="{self.width}" height="{self.height}" fill="{self.theme["surface"]}"/>\n'
                + "\n".join(self.parts) + "\n</svg>\n")


def monotone(points: list) -> list:
    """Cubic segments (p0, c1, c2, p1) through the points that never overshoot them (Fritsch-Carlson)."""
    n = len(points)
    d = [(points[k + 1][1] - points[k][1]) / (points[k + 1][0] - points[k][0]) for k in range(n - 1)]
    m = [d[0]] + [0.0 if d[k - 1] * d[k] <= 0 else (d[k - 1] + d[k]) / 2 for k in range(1, n - 1)] + [d[-1]]
    for k in range(n - 1):
        if d[k] == 0:
            m[k] = m[k + 1] = 0.0
            continue
        a, b = m[k] / d[k], m[k + 1] / d[k]
        if a * a + b * b > 9:
            t = 3 / math.hypot(a, b)
            m[k], m[k + 1] = t * a * d[k], t * b * d[k]
    segs = []
    for k in range(n - 1):
        (x0, y0), (x1, y1) = points[k], points[k + 1]
        h = (x1 - x0) / 3
        segs.append(((x0, y0), (x0 + h, y0 + m[k] * h), (x1 - h, y1 - m[k + 1] * h), (x1, y1)))
    return segs


def curve(segs: list) -> str:
    out = f"M{segs[0][0][0]:.1f},{segs[0][0][1]:.1f}"
    for _, c1, c2, p1 in segs:
        out += f" C{c1[0]:.1f},{c1[1]:.1f} {c2[0]:.1f},{c2[1]:.1f} {p1[0]:.1f},{p1[1]:.1f}"
    return out


def runs_of(setup_steps: dict) -> list:
    """The setup's steps cut into stretches of consecutive 5-year steps."""
    out, cur = [], []
    for y in sorted(setup_steps):
        if cur and y != cur[-1] + STEP_YEARS:
            out.append(cur)
            cur = []
        cur.append(y)
    if cur:
        out.append(cur)
    return out


SETUP_LINE = "Small galaxy (400 stars), 10 AI empires, Admiral, observer mode, fastest speed, one PC (Intel i7-7700, 4 cores)."


def chart_trend(data, stats, theme) -> Svg:
    W, H = 880, 600
    svg = Svg(W, H, theme)
    left, right, top, bottom = 58, 704, 106, 452
    x0, x1 = 2200, 2405
    y_max = 4.3 * 60

    def X(year):
        return left + (year - x0) / (x1 - x0) * (right - left)

    def Y(ms):
        return bottom - ms * DAYS_PER_YEAR / 1000 / y_max * (bottom - top)

    svg.text(24, 34, "Real time per game year, 2200 to 2400", 19, weight=600)
    svg.text(24, 57, SETUP_LINE + " Lower is faster.", 12.5, theme["muted"])
    # Legend, in the slot order.
    lx = 24
    for key in SETUPS:
        svg.line(lx, 82, lx + 18, 82, theme[key], 3)
        svg.text(lx + 24, 86, NAMES[key], 12, theme["ink"])
        lx += 24 + len(NAMES[key]) * 5.9 + 26
    for minute in range(5):
        y = bottom - minute * 60 / y_max * (bottom - top)
        svg.line(left, y, right, y, theme["grid"] if minute else theme["axis"], 1)
        svg.text(left - 8, y + 4, "0" if minute == 0 else f"{minute} min", 11.5, theme["muted"], "end")
    for year in range(2200, 2401, 25):
        svg.line(X(year), bottom, X(year), bottom + 4, theme["axis"], 1)
        svg.text(X(year), bottom + 18, str(year), 11.5, theme["muted"], "middle")

    ends = {}
    # Every run as a thin line (a dot when it timed one 5-year step), under the averages.
    for key in SETUPS:
        for r in data[key]["runs"]:
            st = r["steps"]
            for stretch in runs_of(st):
                pts = [(X(st[y][2] / DAYS_PER_YEAR), Y(st[y][0])) for y in stretch]
                if len(pts) >= 2:
                    svg.path(curve(monotone(pts)), theme[key], 1.1, opacity=0.45)
                else:
                    svg.add(f'<circle cx="{pts[0][0]:.1f}" cy="{pts[0][1]:.1f}" r="2.5" fill="{theme[key]}" fill-opacity="0.6"/>')
    for key in SETUPS:
        st = data[key]["steps"]
        for stretch in runs_of(st):
            pts = [(X(st[y]["x"]), Y(st[y]["ms"])) for y in stretch]
            if len(pts) >= 2:
                svg.path(curve(monotone(pts)), theme[key], 2.6)
            else:
                svg.circle(pts[0][0], pts[0][1], 5, theme[key], theme["surface"])
            ends.setdefault(key, []).append(pts)

    # Direct labels at the right edge for the lines that reach it, inline for the rest.
    def label(x, y, lines, anchor="start"):
        for i, s in enumerate(lines):
            svg.text(x, y + i * 14, s, 11.5, theme["ink"], anchor, 600 if i == 0 else 400)

    m_off = ends["modded_off"][-1][-1]
    label(m_off[0] + 10, m_off[1] + 4, ["Modded"])
    m_on = ends["modded_on"][0][-1]
    label(m_on[0] + 8, m_on[1] + 4, ["Modded + 1.0"])
    bench_on = ends["modded_on"][-1][-1]
    label(bench_on[0] + 10, bench_on[1] + 4, ["Modded + 1.0,", "the 2368 save"])
    v_off = ends["vanilla_off"][-1][-1]
    v_on = ends["vanilla_on"][-1][-1]
    gap = max(0, 14 - (v_on[1] - v_off[1]))
    label(right + 10, v_off[1] - gap / 2 + 4, ["Unmodded"])
    label(right + 10, v_on[1] + gap / 2 + 4, ["Unmodded + early", "development builds"])

    n = {k: stats["runs"][k]["count"] for k in SETUPS}
    caption = [
        "Thin lines and dots: each run, in 5-year steps. Thick lines: their average, linked step to step, so a run joining or leaving changes",
        f"its course but doesn't make it jump. Runs: unmodded {n['vanilla_off']}, unmodded with the mod {n['vanilla_on']}, modded {n['modded_off']}, "
        f"modded with 1.0 {n['modded_on']}. Unmodded: VF's",
        "Buildings only, Stellaris 4.6.0, before 2352 from one game's 25-year history saves. Modded: 52 to 63 mods, 4.6.0 and 4.6.1. With 1.0:",
        "its full run (2200 to 2296), and on the modded game's 2368 save one year each of 1.0 and of three development builds within 10% of",
        "its speed. 1.0 has not been timed on an unmodded game: that line is November 2026 development builds, with fewer of its changes.",
        "Runs are different random galaxies unless they share a save.",
    ]
    for i, line in enumerate(caption):
        svg.text(24, H - 100 + i * 15, line, 11, theme["muted"])
    return svg


def chart_span(data, stats, theme) -> Svg:
    W, H = 880, 396
    svg = Svg(W, H, theme)
    svg.text(24, 34, "Real time for the years both setups were timed", 19, weight=600)
    svg.text(24, 57, SETUP_LINE, 12.5, theme["muted"])
    left, right, top = 300, 760, 108
    groups = [("modded", "Modded game, a century: 2200 to 2300",
               [("modded_off", "Without the mod"), ("modded_on", "With Stellaris Multithreading 1.0")]),
              ("vanilla", "Unmodded game, 2350 to 2400: the only years timed both ways",
               [("vanilla_off", "Without the mod"), ("vanilla_on", "With early development builds")])]
    longest = max(stats[g]["span"]["off_seconds"] for g, _, _ in groups)
    hours = math.ceil(longest / 3600)
    scale = (right - left) / (hours * 3600)
    bottom = top + 2 * 110 - 22
    for h in range(hours + 1):
        x = left + h * 3600 * scale
        svg.text(x, top - 16, f"{h} h" if h else "0", 11.5, theme["muted"], "middle")
        for gi in range(len(groups)):
            gy = top + gi * 110
            svg.line(x, gy + 14, x, gy + 20 + 38 + 28, theme["grid"] if h else theme["axis"], 1)
    for gi, (game, heading, rows) in enumerate(groups):
        gy = top + gi * 110
        svg.text(24, gy + 6, heading, 13, theme["ink"], weight=600)
        for i, (key, label) in enumerate(rows):
            y = gy + 20 + i * 38
            sec = stats[game]["span"]["off_seconds" if key.endswith("off") else "on_seconds"]
            svg.text(left - 12, y + 16, label, 12.5, theme["ink"], "end")
            svg.bar(left, y, sec * scale, 22, theme[key])
            txt = duration(sec)
            if key.endswith("on"):
                txt += f"  ({stats[game]['span']['off_seconds'] / sec:.2f}x faster)"
            svg.text(left + sec * scale + 8, y + 16, txt, 12.5, theme["ink"], weight=600)
    notes = [
        "Each bar adds up that setup's 5-year averages from the first chart over the years named; a step's average stands in for any of its",
        "days a run did not time. In the modded century every year was timed by at least one run. The early development builds have fewer",
        "of 1.0's changes; 1.0 itself has not been timed on an unmodded game.",
    ]
    for i, line in enumerate(notes):
        svg.text(24, bottom + 30 + i * 15, line, 11, theme["muted"])
    return svg


def chart_bench(data, stats, theme, bench) -> Svg:
    W, H = 880, 280
    svg = Svg(W, H, theme)
    svg.text(24, 34, "One game year on the same late-game save (2368)", 19, weight=600)
    svg.text(24, 57, "The modded game's 2368 save, loaded at 2368.01.01 and run one game year each way. Lower is faster.",
             12.5, theme["muted"])
    left, right, top = 300, 700, 92
    scale = (right - left) / (bench["without"] * DAYS_PER_YEAR / 1000)
    rows = [("modded_off", "Modded (52 mods)", bench["without"]), ("modded_on", "Modded + Stellaris Multithreading 1.0", bench["with"])]
    for i, (key, label, ms) in enumerate(rows):
        y = top + i * 46
        s = ms * DAYS_PER_YEAR / 1000
        svg.text(left - 12, y + 17, label, 12.5, theme["ink"], "end")
        svg.bar(left, y, s * scale, 24, theme[key])
        svg.text(left + s * scale + 8, y + 12, duration(s), 13, theme["ink"], weight=600)
        svg.text(left + s * scale + 8, y + 27, f"{ms:.1f} ms a game day", 11, theme["muted"])
    svg.line(left, top - 8, left, top + 2 * 46 - 14, theme["axis"], 1)
    svg.text(left, top + 2 * 46 + 6, f"{bench['without'] / bench['with']:.2f}x faster with the mod", 14, theme["ink"], weight=600)
    caption = [
        "Stellaris 4.6.1, Small galaxy (400 stars), 10 AI empires, Admiral, observer mode, fastest speed; 52 gameplay mods (the playset's",
        "11 visual-only mods off), low graphics, windowed 1600x900; the first 60 days after loading are not counted. Without the mod it was",
        f"loaded with every change off, measuring only; a second such run gave {bench['without_repeat']:.1f} ms a day. One PC: Intel i7-7700, 4 cores.",
    ]
    for i, line in enumerate(caption):
        svg.text(24, H - 56 + i * 15, line, 11, theme["muted"])
    return svg


def bench_numbers() -> dict:
    """Runs C (every change off) and P (1.0's feature set), and their repeats A and P2."""
    path = PRIVATE / "bench" / "RUNS.md"
    ms = {k: read_bench(path, k)[0] for k in ("A", "C", "P", "P2")}
    rate = {k: v[2] * 1000 / (v[1] - v[0]) for k, v in ms.items()}
    return dict(without=rate["C"], with_=rate["P"], without_repeat=rate["A"], with_repeat=rate["P2"])


CHARTS = {
    "speed-by-year": ("Real time per game year, 2200 to 2400",
                      "Smoothed lines of real time per game year for an unmodded and a modded game, each without and with "
                      "Stellaris Multithreading, averaged over every usable run, with each run as a thin line."),
    "century-time": ("Real time for the years both setups were timed",
                     "Bars of the real time 2200 to 2300 took a modded game without and with Stellaris Multithreading, and "
                     "2350 to 2400 an unmodded game without and with early development builds."),
    "late-game-bench": ("One game year on the same late-game save (2368)",
                        "Bars of the real time one game year takes on the same 2368 save without and with Stellaris "
                        "Multithreading."),
}


def find_browser() -> str | None:
    for name in ("chrome", "msedge"):
        found = shutil.which(name)
        if found:
            return found
    for base in (os.environ.get("PROGRAMFILES", r"C:\Program Files"), os.environ.get("PROGRAMFILES(X86)", r"C:\Program Files (x86)")):
        for rel in (r"Google\Chrome\Application\chrome.exe", r"Microsoft\Edge\Application\msedge.exe"):
            p = Path(base) / rel
            if p.exists():
                return str(p)
    return None


def to_png(browser: str, svg_path: Path, png_path: Path, width: int, height: int):
    """Render the SVG with a headless browser at twice the size. CREATE_NO_WINDOW keeps any console hidden."""
    with tempfile.TemporaryDirectory() as tmp:
        page = Path(tmp) / "chart.html"
        page.write_text(f'<!doctype html><html><head><style>html,body{{margin:0;padding:0;overflow:hidden}}</style></head>'
                        f'<body>{svg_path.read_text(encoding="utf-8")}</body></html>', encoding="utf-8")
        shot = Path(tmp) / "shot.png"
        flags = 0x08000000 if sys.platform == "win32" else 0
        subprocess.run([browser, "--headless=new", "--disable-gpu", "--hide-scrollbars", f"--user-data-dir={Path(tmp) / 'profile'}",
                        "--force-device-scale-factor=2", f"--window-size={width},{height}", f"--screenshot={shot}",
                        page.as_uri()], capture_output=True, timeout=120, creationflags=flags, check=False)
        if not shot.exists():
            raise SystemExit(f"the browser wrote no PNG for {svg_path.name}")
        shutil.move(str(shot), png_path)


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--runs", type=Path, default=RUNS, help=f"the run list (default {RUNS.relative_to(ROOT)})")
    p.add_argument("--out", type=Path, default=ROOT / "docs" / "img", help="folder for the charts (default docs/img)")
    p.add_argument("--stats", type=Path, help="also write the numbers behind the charts here, as JSON")
    p.add_argument("--no-png", action="store_true", help="write the SVGs only")
    args = p.parse_args()

    data = load(args.runs)
    stats = build_stats(data)
    b = bench_numbers()
    bench = dict(without=b["without"], **{"with": b["with_"]}, without_repeat=b["without_repeat"], with_repeat=b["with_repeat"])
    stats["bench"] = dict(bench, speedup=bench["without"] / bench["with"])
    draw = {"speed-by-year": lambda t: chart_trend(data, stats, t), "century-time": lambda t: chart_span(data, stats, t),
            "late-game-bench": lambda t: chart_bench(data, stats, t, bench)}
    browser = None if args.no_png else find_browser()
    if not args.no_png and browser is None:
        print("no Chrome or Edge found: writing the SVGs only", file=sys.stderr)
    args.out.mkdir(parents=True, exist_ok=True)
    for name, (title, desc) in CHARTS.items():
        for variant, theme in THEMES.items():
            svg = draw[name](theme)
            path = args.out / f"{name}-{variant}.svg"
            path.write_text(svg.render(title, desc), encoding="utf-8", newline="\n")
            written = [path]
            if browser:
                png = path.with_suffix(".png")
                to_png(browser, path, png, svg.width, svg.height)
                written.append(png)
            for w in written:
                print(f"{w.relative_to(ROOT) if w.is_relative_to(ROOT) else w}  {w.stat().st_size / 1024:.0f} KB")
    if args.stats:
        args.stats.parent.mkdir(parents=True, exist_ok=True)
        args.stats.write_text(json.dumps(stats, indent=1) + "\n", encoding="utf-8")
        print(f"stats: {args.stats}")
    for game in ("vanilla", "modded"):
        s = stats[game]
        per = ", ".join(f"{q['years']} {q['speedup']:.2f}x" for q in s["periods"])
        print(f"{game}: overall {s.get('overall', 0):.2f}x; {per}")
    print(f"runs: " + ", ".join(f"{k} {stats['runs'][k]['count']}" for k in SETUPS) + f"; same 2368 save {stats['bench']['speedup']:.2f}x")
    return 0


if __name__ == "__main__":
    sys.exit(main())
