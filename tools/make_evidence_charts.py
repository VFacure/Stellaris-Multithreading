"""The README's speed charts: real time per game year, unmodded, modded, and modded with this mod, plus the real time a
century takes and the same-save late-game benchmark.

    python tools/make_evidence_charts.py [--out docs/img] [--stats FILE] [--no-png]

It reads the timing files the long runs and the benchmark left in `research/private` (not in git):

- `final_test/night_B_noext_saves.csv` (save_timer.py): the modded game without the mod, 2201 to 2368, one row per
  autosave with the wall seconds and game days since the previous one;
- `final_test/full_run_stable_days.csv` (year_logger.py): the modded game with the mod's 1.0 feature set, 2200 to 2296,
  one row per game day seen;
- `4_6_0_6b23d65a/owner_sitting_2026-11-28_1942/step_A/result.json` (owner_sitting.ps1): the unmodded game, 2352 to
  2402, the wall time of every game day;
- the unmodded game's history saves (`4_6_0_6b23d65a/owner_sitting_2026-11-29_0112/backup/save_folder/<date>.sav`):
  their file times give 25-year averages from 2225 to 2352. The run from 2200 to the first of them is known only by
  its rounded total ("about 2 h 15 min" from 2200 to 2352.02.08, research/Sitting 2026-11-28.md), so that part is
  marked as estimated;
- `bench/RUNS.md`: runs C (without the mod) and P (the 1.0 feature set), one game year each on BENCH_2368.sav.

Every game is a Small galaxy (400 stars) with 10 AI empires on Admiral, run in observer mode at the fastest speed on
the same PC; the captions say where the runs differ. Stellaris counts 360-day years of 30-day months.

It writes, for each chart, an SVG in a light and a dark variant, and a PNG of each at twice the size when Chrome or
Edge is installed (run headless, so no window opens). With --stats it also writes every number behind the charts
as JSON. Standard library only; it never starts or touches the game.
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
DAYS_PER_YEAR = 360
# The game keeps its date in memory as hours; hours // 24 minus this is the day number (tools/run_watch.py).
DAY_OFFSET = 63327312 // 24 - 813632
# The unmodded game's aging, 2200.01.01 to 2352.02.08, as research/Sitting 2026-11-28.md records it.
UNMODDED_AGING_SECONDS = 2 * 3600 + 15 * 60
CENTURY = (2200, 2300)
FONT = "-apple-system, BlinkMacSystemFont, 'Segoe UI', 'Noto Sans', Helvetica, Arial, sans-serif"

DEFAULTS = {
    "modded": PRIVATE / "final_test" / "night_B_noext_saves.csv",
    "with_mod": PRIVATE / "final_test" / "full_run_stable_days.csv",
    "unmodded": PRIVATE / "4_6_0_6b23d65a" / "owner_sitting_2026-11-28_1942" / "step_A" / "result.json",
    "unmodded_saves": PRIVATE / "4_6_0_6b23d65a" / "owner_sitting_2026-11-29_0112" / "backup" / "save_folder",
    "bench": PRIVATE / "bench" / "RUNS.md",
}

# Light and dark variants for GitHub's two themes. The three series take the first three slots of a categorical
# palette checked for colour-blind separation on both surfaces, in a fixed order.
THEMES = {
    "light": dict(surface="#ffffff", ink="#1f2328", muted="#59636e", grid="#e8ebef", axis="#c2c7cd",
                  mod="#257de0", modded="#f47230", unmodded="#00b894"),
    "dark": dict(surface="#0d1117", ink="#e6edf3", muted="#9198a1", grid="#21262d", axis="#3d444d",
                 mod="#338ced", modded="#e76624", unmodded="#00a888"),
}
def day_number(date: str) -> int:
    y, m, d = (int(p) for p in date.split("."))
    return y * DAYS_PER_YEAR + (m - 1) * 30 + d - 1


def year_of(day: float) -> float:
    return day / DAYS_PER_YEAR


def per_year(intervals) -> dict:
    """Milliseconds per game day for every game year the intervals cover whole. An interval is (first day, end day,
    wall seconds) over the days first..end-1; its time is spread evenly over its days."""
    wall, days = {}, {}
    for first, end, seconds in intervals:
        if end <= first:
            continue
        rate = seconds / (end - first)
        day = first
        while day < end:
            year = day // DAYS_PER_YEAR
            stop = min(end, (year + 1) * DAYS_PER_YEAR)
            wall[year] = wall.get(year, 0.0) + rate * (stop - day)
            days[year] = days.get(year, 0) + stop - day
            day = stop
    return {y: wall[y] * 1000 / DAYS_PER_YEAR for y in sorted(wall) if days[y] == DAYS_PER_YEAR}


def read_save_timer(path: Path) -> dict:
    intervals = []
    with open(path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if row["wall_s"]:
                end = day_number(row["date"])
                intervals.append((end - int(row["game_days"]), end, float(row["wall_s"])))
    return per_year(intervals)


def read_year_logger_days(path: Path) -> dict:
    intervals, last = [], None
    with open(path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            day, seconds = int(row["game_day"]), float(row["seconds"])
            if last is not None and day > last[0]:
                intervals.append((last[0], day, seconds - last[1]))
            last = (day, seconds)
    return per_year(intervals)


def read_sitting_run(path: Path) -> dict:
    run = json.loads(path.read_text(encoding="utf-8"))["run"]
    intervals = []
    day, seconds = run["start_hours"] // 24 - DAY_OFFSET, 0.0
    for t, hours in zip(run["day_times"], run["day_dates"]):
        d = hours // 24 - DAY_OFFSET
        intervals.append((day, d, t - seconds))
        day, seconds = d, t
    return per_year(intervals)


@dataclass
class Segment:
    first: int
    end: int
    ms_per_day: float
    estimated: bool


def read_history_saves(folder: Path, aging_seconds: float) -> list:
    """25-year averages between the unmodded game's history saves (named <date>.sav), by their file times; the stretch
    from 2200.01.01 to the first one is the aging total minus the measured stretches, marked estimated."""
    saves = sorted((day_number(p.stem), p.stat().st_mtime) for p in folder.glob("*.sav") if re.fullmatch(r"\d{4}\.\d\d\.\d\d", p.stem))
    if len(saves) < 2:
        raise SystemExit(f"no history saves in {folder}")
    segments = [Segment(a[0], b[0], (b[1] - a[1]) * 1000 / (b[0] - a[0]), False) for a, b in zip(saves, saves[1:])]
    start = day_number("2200.01.01")
    measured = saves[-1][1] - saves[0][1]
    if saves[-1][0] == day_number("2352.02.08") and aging_seconds > measured:
        segments.insert(0, Segment(start, saves[0][0], (aging_seconds - measured) * 1000 / (saves[0][0] - start), True))
    return segments


def read_bench(path: Path) -> dict:
    """Runs C (without the mod) and P (the 1.0 feature set) from the run index: milliseconds per game day."""
    found = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        cells = [c.strip() for c in line.split("|")]
        if len(cells) > 4 and cells[1] in ("C", "P"):
            found[cells[1]] = float(cells[3])
    if set(found) != {"C", "P"}:
        raise SystemExit(f"runs C and P not found in {path}")
    return {"without": found["C"], "with": found["P"]}


# ---- The numbers behind the charts ----

def century(years: dict) -> dict:
    """Real seconds for 2200.01.01 to 2300.01.01 from yearly rates. Years the run did not time whole are estimated:
    before the first timed year at that year's rate, after the last at the mean of the last five timed years."""
    timed = [y for y in range(*CENTURY) if y in years]
    first, last = timed[0], timed[-1]
    tail = statistics.mean(years[y] for y in timed[-5:])
    measured = estimated = 0.0
    filled = []
    for y in range(*CENTURY):
        if y in years:
            measured += years[y] * DAYS_PER_YEAR / 1000
        else:
            estimated += (years[first] if y < first else tail) * DAYS_PER_YEAR / 1000
            filled.append(y)
    return dict(seconds=measured + estimated, measured=measured, estimated=estimated, estimated_years=filled)


def century_from_segments(segments: list) -> dict:
    lo, hi = CENTURY[0] * DAYS_PER_YEAR, CENTURY[1] * DAYS_PER_YEAR
    measured = estimated = 0.0
    for s in segments:
        days = max(0, min(s.end, hi) - max(s.first, lo))
        if s.estimated:
            estimated += days * s.ms_per_day / 1000
        else:
            measured += days * s.ms_per_day / 1000
    estimated_years = [y for s in segments if s.estimated for y in range(s.first // DAYS_PER_YEAR, -(-s.end // DAYS_PER_YEAR))]
    return dict(seconds=measured + estimated, measured=measured, estimated=estimated, estimated_years=estimated_years)


def ratios(slow: dict, fast: dict) -> dict:
    return {y: slow[y] / fast[y] for y in sorted(set(slow) & set(fast))}


def build_stats(data) -> dict:
    r = ratios(data["modded"], data["mod"])
    years = list(r)
    periods = []
    for a in range(2200, 2300, 25):
        ys = [y for y in years if a <= y < a + 25]
        if ys:
            slow = sum(data["modded"][y] for y in ys)
            fast = sum(data["mod"][y] for y in ys)
            periods.append(dict(years=f"{ys[0]}-{ys[-1]}", modded_ms_per_day=slow / len(ys), mod_ms_per_day=fast / len(ys),
                                speedup=slow / fast, min=min(r[y] for y in ys), max=max(r[y] for y in ys)))
    lowest = min(r, key=r.get)
    highest = max(r, key=r.get)
    centuries = {"unmodded": century_from_segments(data["unmodded_segments"]),
                 "modded": century(data["modded"]), "mod": century(data["mod"])}
    late = [y for y in range(2353, 2368) if y in data["modded"] and y in data["unmodded"]]
    return dict(
        compared_years=f"{years[0]}-{years[-1]}",
        overall_speedup=sum(data["modded"][y] for y in years) / sum(data["mod"][y] for y in years),
        measured_seconds=dict(modded=sum(data["modded"][y] for y in years) * DAYS_PER_YEAR / 1000,
                              mod=sum(data["mod"][y] for y in years) * DAYS_PER_YEAR / 1000),
        periods=periods,
        lowest=dict(year=lowest, speedup=r[lowest]),
        highest=dict(year=highest, speedup=r[highest]),
        years_at_least_2x=[y for y in years if r[y] >= 2.0],
        years_at_least_1_5x=[y for y in years if r[y] >= 1.5],
        yearly_speedup={str(y): round(v, 3) for y, v in r.items()},
        century=centuries,
        bench=dict(data["bench"], speedup=data["bench"]["without"] / data["bench"]["with"]),
        mods_cost_late=dict(years=f"{late[0]}-{late[-1]}", modded=statistics.mean(data["modded"][y] for y in late),
                            unmodded=statistics.mean(data["unmodded"][y] for y in late)) if late else None,
        unmodded_segments=[dict(first=s.first, end=s.end, ms_per_day=s.ms_per_day, estimated=s.estimated)
                           for s in data["unmodded_segments"]],
    )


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

    def polyline(self, points, stroke, width=2.0, dash=None):
        if len(points) < 2:
            return
        d = f' stroke-dasharray="{dash}"' if dash else ""
        pts = " ".join(f"{x:.1f},{y:.1f}" for x, y in points)
        self.add(f'<polyline points="{pts}" fill="none" stroke="{stroke}" stroke-width="{width}" '
                 f'stroke-linejoin="round" stroke-linecap="round"{d}/>')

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


def mix(color: str, surface: str, amount: float) -> str:
    """The colour moved `amount` of the way towards the surface, for a bar's estimated end."""
    a = [int(color[i:i + 2], 16) for i in (1, 3, 5)]
    b = [int(surface[i:i + 2], 16) for i in (1, 3, 5)]
    return "#" + "".join(f"{round(x + (y - x) * amount):02x}" for x, y in zip(a, b))


SETUP = "Small galaxy (400 stars), 10 AI empires, Admiral, observer mode, fastest speed, one PC (Intel i7-7700, 4 cores)."
CAPTION_RUNS = [
    "Unmodded: one mod (VF's Buildings), Stellaris 4.6.0, timed 2200 to 2402. Modded: 63 mods, 4.6.1, timed 2201 to 2368.",
    "With the mod: 1.0 on the same playset without its 11 visual-only mods (52 mods), 4.6.1, timed 2200 to 2296.",
    "Each run is its own random galaxy.",
]


def chart_by_year(data, stats, theme) -> Svg:
    W, H = 880, 560
    svg = Svg(W, H, theme)
    left, right, top, bottom = 64, 640, 92, 448
    x0, x1 = 2200, 2405
    y_max = 4.5 * 60

    def X(year):
        return left + (year - x0) / (x1 - x0) * (right - left)

    def Y(sec):
        return bottom - sec / y_max * (bottom - top)

    def sec(ms):
        return ms * DAYS_PER_YEAR / 1000

    svg.text(24, 34, "Real time per game year, 2200 to 2400", 19, weight=600)
    svg.text(24, 57, SETUP + " Lower is faster.", 12.5, theme["muted"])
    for minute in range(5):
        y = Y(minute * 60)
        svg.line(left, y, right, y, theme["grid"] if minute else theme["axis"], 1)
        svg.text(left - 8, y + 4, "0" if minute == 0 else f"{minute} min", 11.5, theme["muted"], "end")
    for year in range(2200, 2401, 25):
        svg.line(X(year), bottom, X(year), bottom + 4, theme["axis"], 1)
        svg.text(X(year), bottom + 18, str(year), 11.5, theme["muted"], "middle")
    svg.text(24, top - 12, "Real time per game year", 11.5, theme["muted"])

    # Unmodded: 25-year steps, then every year.
    for s in data["unmodded_segments"]:
        y = Y(sec(s.ms_per_day))
        svg.polyline([(X(year_of(s.first)), y), (X(year_of(s.end)), y)], theme["unmodded"], 2, "5 4" if s.estimated else None)
    unmodded = data["unmodded"]
    svg.polyline([(X(y + 0.5), Y(sec(unmodded[y]))) for y in sorted(unmodded)], theme["unmodded"])
    for key in ("modded", "mod"):
        years = data[key]
        svg.polyline([(X(y + 0.5), Y(sec(years[y]))) for y in sorted(years)], theme[key])

    # The benchmark: the modded game's own 2368 save, one year each way.
    bench = data["bench"]
    bx = X(2368.5)
    yw, ym = Y(sec(bench["without"])), Y(sec(bench["with"]))
    svg.line(bx, yw + 7, bx, ym - 7, theme["muted"], 1)
    svg.circle(bx, yw, 5, theme["modded"], theme["surface"])
    svg.circle(bx, ym, 5, theme["mod"], theme["surface"])
    svg.text(bx + 9, (yw + ym) / 2 - 6, "Same 2368 save,", 11.5, theme["ink"])
    svg.text(bx + 9, (yw + ym) / 2 + 9, "both ways:", 11.5, theme["ink"])
    svg.text(bx + 9, (yw + ym) / 2 + 26, f"{stats['bench']['speedup']:.2f}x faster", 12.5, theme["ink"], weight=600)

    # Direct labels: each line's name beside a stretch where it runs clear of the others.
    last = max(data["mod"])
    svg.text(X(last + 3), Y(sec(data["mod"][last])) - 6, "+ Stellaris Multithreading", 12, theme["ink"], weight=600)
    last = max(data["modded"])
    svg.text(X(last - 2), Y(sec(max(data["modded"][y] for y in range(last - 6, last + 1)))) - 12, "Modded", 12, theme["ink"], "end", 600)
    step = next(s for s in data["unmodded_segments"] if s.first <= 2310 * DAYS_PER_YEAR < s.end)
    svg.text(X(year_of((step.first + step.end) / 2)), Y(sec(step.ms_per_day)) + 18, "Unmodded", 12, theme["ink"], "middle", 600)

    # The century panel: what 2200 to 2300 took.
    px = 672
    svg.text(px, top - 12, "2200 to 2300 took", 13, theme["ink"], weight=600)
    y = top + 18
    panel_names = {"unmodded": ["Unmodded"], "modded": ["Modded"], "mod": ["Modded +", "Stellaris Multithreading"]}
    for key in ("unmodded", "modded", "mod"):
        c = stats["century"][key]
        svg.line(px, y - 4, px + 18, y - 4, theme[key], 3)
        for i, name in enumerate(panel_names[key]):
            svg.text(px + 26, y + i * 16, name, 12.5, theme["ink"])
        y += 16 * (len(panel_names[key]) - 1)
        svg.text(px + 26, y + 27, duration(c["seconds"]), 22, theme["ink"], weight=600)
        note = f"{duration(c['estimated'])} of it estimated" if c["estimated"] >= 30 else "all timed"
        svg.text(px + 26, y + 45, note, 11, theme["muted"])
        y += 80
    saved = stats["century"]["modded"]["seconds"] - stats["century"]["mod"]["seconds"]
    svg.text(px, y + 2, f"The mod saves {duration(saved)},", 12, theme["ink"], weight=600)
    svg.text(px, y + 18, f"{saved / stats['century']['modded']['seconds']:.0%} of the modded time.", 12, theme["ink"])

    caption = [
        "Unmodded: one mod (VF's Buildings), Stellaris 4.6.0, timed 2200 to 2402; before 2352 by its history saves (25-year averages,",
        "the first, dashed, estimated from the run's rounded total). Modded: 63 mods, 4.6.1, timed 2201 to 2368. With the mod: 1.0 on",
        "the same playset without its 11 visual-only mods (52 mods), 4.6.1, timed 2200 to 2296. Each run is its own random galaxy.",
        "2368 dots: the modded game's own 2368 save, one game year each way (52 mods, low graphics).",
    ]
    for i, line in enumerate(caption):
        svg.text(24, H - 74 + i * 15, line, 11, theme["muted"])
    return svg


def chart_century(data, stats, theme) -> Svg:
    W, H = 880, 362
    svg = Svg(W, H, theme)
    svg.text(24, 34, "Real time to play a century, 2200 to 2300", 19, weight=600)
    svg.text(24, 57, SETUP, 12.5, theme["muted"])
    left, right = 300, 760
    top = 96
    longest = max(c["seconds"] for c in stats["century"].values())
    scale = (right - left) / (math.ceil(longest / 3600) * 3600)
    for hour in range(0, math.ceil(longest / 3600) + 1):
        x = left + hour * 3600 * scale
        svg.line(x, top - 14, x, top + 3 * 44 - 10, theme["grid"] if hour else theme["axis"], 1)
        svg.text(x, top - 20, f"{hour} h" if hour else "0", 11.5, theme["muted"], "middle")
    labels = {"unmodded": "Unmodded (1 mod)", "modded": "Modded (63 mods)", "mod": "Modded + Stellaris Multithreading 1.0"}
    for i, key in enumerate(("unmodded", "modded", "mod")):
        c = stats["century"][key]
        y = top + i * 44
        svg.text(left - 12, y + 17, labels[key], 12.5, theme["ink"], "end")
        wm, we = c["measured"] * scale, c["estimated"] * scale
        if we >= 1:
            svg.bar(left, y, wm, 24, theme[key], round_end=False)
            svg.bar(left + wm + 2, y, max(we - 2, 2), 24, mix(theme[key], theme["surface"], 0.55))
        else:
            svg.bar(left, y, wm, 24, theme[key])
        svg.text(left + wm + we + 8, y + 17, duration(c["seconds"]), 13, theme["ink"], weight=600)
    cy = top + 3 * 44 + 16
    notes = [
        "Each bar adds up every game year's real time. Its pale end: years that run did not time, estimated. Unmodded 2200 to",
        "2225.10: the run's rounded total (2 h 15 min to 2352) minus the timed stretches; modded 2200 and with the mod 2200 at their",
        "2201 rate; with the mod 2296 to 2299 at its 2291-2295 mean. Unmodded 2225 to 2300: 25-year averages from its history saves.",
    ]
    for i, line in enumerate(notes + [""] + CAPTION_RUNS):
        if line:
            svg.text(24, cy + i * 15, line, 11, theme["muted"])
    return svg


def chart_bench(data, stats, theme) -> Svg:
    W, H = 880, 280
    svg = Svg(W, H, theme)
    svg.text(24, 34, "One game year on the same late-game save (2368)", 19, weight=600)
    svg.text(24, 57, "The modded game from the first chart, loaded at 2368.01.01 and run one game year each way. Lower is faster.",
             12.5, theme["muted"])
    left, right, top = 300, 700, 92
    bench = data["bench"]
    scale = (right - left) / (bench["without"] * DAYS_PER_YEAR / 1000)
    rows = [("modded", "Modded (52 mods)", bench["without"]), ("mod", "Modded + Stellaris Multithreading 1.0", bench["with"])]
    for i, (key, label, ms) in enumerate(rows):
        y = top + i * 46
        s = ms * DAYS_PER_YEAR / 1000
        svg.text(left - 12, y + 17, label, 12.5, theme["ink"], "end")
        svg.bar(left, y, s * scale, 24, theme[key])
        svg.text(left + s * scale + 8, y + 12, duration(s), 13, theme["ink"], weight=600)
        svg.text(left + s * scale + 8, y + 27, f"{ms:.1f} ms a game day", 11, theme["muted"])
    svg.line(left, top - 8, left, top + 2 * 46 - 14, theme["axis"], 1)
    y = top + 2 * 46 + 6
    svg.text(left, y, f"{stats['bench']['speedup']:.2f}x faster with the mod", 14, theme["ink"], weight=600)
    caption = [
        "Stellaris 4.6.1, Small galaxy (400 stars), 10 AI empires, Admiral, observer mode, fastest speed; 52 gameplay mods (the playset's",
        "11 visual-only mods off), low graphics, windowed 1600x900; the first 60 days after loading are not counted. The run without the",
        "mod had it loaded with every change off, measuring only, so both runs carry the same measuring cost. One PC: Intel i7-7700, 4 cores.",
    ]
    for i, line in enumerate(caption):
        svg.text(24, H - 56 + i * 15, line, 11, theme["muted"])
    return svg


CHARTS = {
    "speed-by-year": (chart_by_year, "Real time per game year, 2200 to 2400",
                      "Lines of real time per game year for an unmodded game, a modded game, and a modded game with "
                      "Stellaris Multithreading, with the real time each took for 2200 to 2300."),
    "century-time": (chart_century, "Real time to play a century, 2200 to 2300",
                     "Bars of the real time 2200 to 2300 took unmodded, modded, and modded with Stellaris Multithreading."),
    "late-game-bench": (chart_bench, "One game year on the same late-game save (2368)",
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


def load(args) -> dict:
    return dict(
        modded=read_save_timer(args.modded),
        mod=read_year_logger_days(args.with_mod),
        unmodded=read_sitting_run(args.unmodded),
        unmodded_segments=read_history_saves(args.unmodded_saves, args.aging_seconds),
        bench=read_bench(args.bench),
    )


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--out", type=Path, default=ROOT / "docs" / "img", help="folder for the charts (default docs/img)")
    p.add_argument("--stats", type=Path, help="also write the numbers behind the charts here, as JSON")
    p.add_argument("--no-png", action="store_true", help="write the SVGs only")
    for key, path in DEFAULTS.items():
        p.add_argument(f"--{key.replace('_', '-')}", type=Path, default=path, help=f"default {path.relative_to(ROOT)}")
    p.add_argument("--aging-seconds", type=float, default=UNMODDED_AGING_SECONDS,
                   help="the unmodded game's recorded time from 2200.01.01 to 2352.02.08 (default 2 h 15 min)")
    args = p.parse_args()

    data = load(args)
    stats = build_stats(data)
    browser = None if args.no_png else find_browser()
    if not args.no_png and browser is None:
        print("no Chrome or Edge found: writing the SVGs only", file=sys.stderr)
    args.out.mkdir(parents=True, exist_ok=True)
    for name, (draw, title, desc) in CHARTS.items():
        for variant, theme in THEMES.items():
            svg = draw(data, stats, theme)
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
    c = stats["century"]
    print(f"2200-2300: unmodded {duration(c['unmodded']['seconds'])}, modded {duration(c['modded']['seconds'])}, "
          f"with the mod {duration(c['mod']['seconds'])}; {stats['compared_years']} speed-up {stats['overall_speedup']:.2f}x "
          f"(lowest {stats['lowest']['speedup']:.2f}x in {stats['lowest']['year']}, highest {stats['highest']['speedup']:.2f}x "
          f"in {stats['highest']['year']}); same 2368 save {stats['bench']['speedup']:.2f}x")
    return 0


if __name__ == "__main__":
    sys.exit(main())
