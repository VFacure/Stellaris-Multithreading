"""One long run, reported in plain words: speed against earlier runs, difficulty flags, crashes and the mod's logs.

    python tools/long_run_report.py <label> [--baseline LABEL ...] [--facts-against LABEL] [--runs DIR] [--crashes DIR]
                                 [--log FILE] [--script-log FILE] [--no-facts]

A run is a folder of timing files beside `saves/<label>/` (by default `research/private/final_test`):
- `<label>_saves.csv`, written by save_timer.py: one row per autosave with its wall seconds and game days since the
  previous one; or
- `<label>_years.csv`, written by year_logger.py: one row per game year with its wall milliseconds and game days.

What it prints:
1. **Speed.** Milliseconds per game day by decade, and the wall minutes timed, for the run and each baseline, with the
   run's ratio to each. The defaults are three development builds: `aging_2200_2275` and `v12_cap_2200_2275`
   (2026-12-01) and `v13b_clean_2200_2275` (2026-12-02).
2. **Difficulty.** The AI's yearly macro facts (tools/game_facts.py, one save a year) against one reference run, and
   only the years and figures outside the normal spread. The spread is the one two runs from the same save showed
   with only a script fix between them (`research/private/Game Facts 2026-12-02.md`): it is the honest game-to-game
   noise measured so far. Each run's yearly summary is kept beside its saves (`<label>_facts_summary.csv`), so the
   saves are read once.
3. **Crashes.** New folders in the game's crash folder during the run's timed window.
4. **The mod's logs.** From `<label>_stellaris_mt.log` and `<label>_stellaris_mt_script.log` beside the timing file
   (or --log / --script-log):
   - the fleet ceiling's first stops and its total stopped orders;
   - fleet hibernation's last 30-day line;
   - spam guard trips;
   - the script watch's last report: its top rows and the mods that own them.

Standard library only (and tools/game_facts.py). It reads files and writes nothing but the facts summaries; it never
starts or touches the game.
"""
import argparse
import csv
import re
import statistics
import sys
from collections import Counter, defaultdict
from datetime import datetime, timedelta
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import game_facts  # noqa: E402

RUNS = ROOT / 'research' / 'private' / 'final_test'
CRASHES = Path.home() / 'Documents' / 'Paradox Interactive' / 'Stellaris' / 'crashes'
BASELINES = {'aging_2200_2275': 'build of 2026-12-01', 'v12_cap_2200_2275': 'fleet ceiling build of 2026-12-01',
             'v13b_clean_2200_2275': 'build of 2026-12-02'}
FACTS_AGAINST = 'v13b_clean_2200_2275'
# The ratio band (run / reference) inside which a yearly AI figure counts as game-to-game noise: the A/B spread of
# two runs from one save that differed only by a script fix. Outside it, the figure is flagged.
NOISE = {
    'ai_median_military_power': (0.48, 2.08), 'ai_total_military_power': (0.83, 1.21),
    'ai_median_economy_power': (0.91, 1.10), 'ai_total_economy_power': (0.91, 1.10),
    'ai_median_tech_power': (0.98, 1.02), 'ai_median_technologies': (0.98, 1.02),
    'ai_median_net_research': (0.85, 1.18), 'ai_total_used_naval_capacity': (0.79, 1.27),
    'ai_median_net_alloys': (0.5, 2.0), 'ai_median_net_energy': (0.5, 2.0),
}
WORDS = {
    'ai_median_military_power': 'median AI military power', 'ai_total_military_power': 'total AI military power',
    'ai_median_economy_power': 'median AI economy power', 'ai_total_economy_power': 'total AI economy power',
    'ai_median_tech_power': 'median AI tech power', 'ai_median_technologies': 'median AI technologies',
    'ai_median_net_research': 'median AI research', 'ai_total_used_naval_capacity': 'AI naval capacity in use',
    'ai_median_net_alloys': 'median AI alloy income', 'ai_median_net_energy': 'median AI energy income',
}
DAY0 = 792000   # the engine's day number of 2200.01.01 (360-day years)


# ---- Timing ----------------------------------------------------------------------------------------------------------
class Timing:
    """A run's timed intervals: (game year at the interval's end, wall seconds, game days), and its wall window."""
    def __init__(self, label: str, intervals: list, start=None, end=None, source=''):
        self.label, self.intervals, self.start, self.end, self.source = label, intervals, start, end, source

    def by_decade(self) -> dict:
        wall, days = defaultdict(float), defaultdict(float)
        for year, seconds, game_days in self.intervals:
            wall[year // 10 * 10] += seconds
            days[year // 10 * 10] += game_days
        return {d: 1000.0 * wall[d] / days[d] for d in wall if days[d] > 0}

    def total(self):
        seconds = sum(s for _, s, _ in self.intervals)
        game_days = sum(d for _, _, d in self.intervals)
        return seconds, game_days


def read_timing(runs: Path, label: str) -> Timing | None:
    saves, years = runs / f'{label}_saves.csv', runs / f'{label}_years.csv'
    if saves.exists():
        intervals, stamps = [], []
        for r in csv.DictReader(open(saves, encoding='utf-8')):
            stamps.append(datetime.fromisoformat(r['wall_time']))
            if not r['wall_s'] or not r['game_days']:
                continue
            intervals.append((int(r['date'][:4]), float(r['wall_s']), float(r['game_days'])))
        return Timing(label, intervals, min(stamps) if stamps else None, max(stamps) if stamps else None, saves.name)
    if years.exists():
        intervals = [(int(r['year']), float(r['wall_ms']) / 1000.0, float(r['days_seen']))
                     for r in csv.DictReader(open(years, encoding='utf-8')) if r['days_seen'] and float(r['days_seen']) > 0]
        return Timing(label, intervals, source=years.name)
    return None


def speed_section(run: Timing, baselines: list) -> list[str]:
    out = ['## Speed (milliseconds per game day; lower is faster)', '']
    columns = [run] + baselines
    decades = sorted(set().union(*(t.by_decade() for t in columns)))
    head = f'{"decade":<8}' + ''.join(f'{t.label[:24]:>26}' for t in columns)
    out += [head, '-' * len(head)]
    for d in decades:
        cells = []
        mine = run.by_decade().get(d)
        for t in columns:
            v = t.by_decade().get(d)
            if v is None:
                cells.append(f'{"-":>26}')
            elif t is run or mine is None:
                cells.append(f'{v:>26.1f}')
            else:
                cells.append(f'{f"{v:.1f} (run x{v / mine:.2f})":>26}')
        out.append(f'{d}s'.ljust(8) + ''.join(cells))
    out.append('')
    seconds, days = run.total()
    out.append(f'{run.label}: {seconds / 60:.1f} wall minutes timed over {days:.0f} game days '
               f'({1000 * seconds / days:.1f} ms a day on average).' if days else f'{run.label}: nothing timed.')
    for t in baselines:
        s, d = t.total()
        common = sorted(set(t.by_decade()) & set(run.by_decade()))
        if not common:
            out.append(f'{t.label}: no decade in common with the run.')
            continue
        # Time over the decades both runs timed, weighted by the run's own game days in each.
        weights = defaultdict(float)
        for year, _, game_days in run.intervals:
            weights[year // 10 * 10] += game_days
        mine = sum(run.by_decade()[x] * weights[x] for x in common)
        theirs = sum(t.by_decade()[x] * weights[x] for x in common)
        verdict = f'the run is {theirs / mine:.2f}x as fast' if mine else 'no comparison'
        out.append(f'{t.label} ({BASELINES.get(t.label, "baseline")}): {s / 60:.1f} wall minutes over {d:.0f} game days; '
                   f'over the decades both timed ({common[0]}s-{common[-1]}s), {verdict}.')
    out.append('"x" in a baseline cell is that baseline\'s ms a day divided by the run\'s: above 1, the run is faster.')
    return out


# ---- Difficulty ------------------------------------------------------------------------------------------------------
def facts_summary(runs: Path, label: str, log) -> Path | None:
    """The run's yearly AI summary (one save a year), built once and kept beside the timing files."""
    cached = runs / f'{label}_facts_summary.csv'
    folder = runs / 'saves' / label
    if cached.exists() and (not folder.exists() or cached.stat().st_mtime >= max((p.stat().st_mtime for p in folder.glob('*.sav')), default=0)):
        return cached
    if not folder.exists():
        return None
    log(f'reading the saves of {label} once (one a year); later reports reuse {cached.name}')
    saves = sorted(folder.glob('*.sav'), key=lambda p: re.findall(r'(\d{4})\.(\d\d)\.(\d\d)', p.name)[-1])
    summaries, last_year = [], None
    for save in saves:
        year = int(re.findall(r'(\d{4})\.\d\d\.\d\d', save.name)[-1])
        if last_year is not None and year == last_year:
            continue
        try:
            rows = game_facts.extract(save)
        except Exception as error:   # a save still being written, or one the parser does not know
            log(f'  skipped {save.name}: {error}')
            continue
        last_year = year
        summaries.append(game_facts.summarise(rows))
    if not summaries:
        return None
    with open(cached, 'w', newline='', encoding='utf-8') as f:
        w = csv.DictWriter(f, fieldnames=list(summaries[0]))
        w.writeheader()
        w.writerows(summaries)
    return cached


def difficulty_section(runs: Path, label: str, against: str, log) -> list[str]:
    out = [f'## Difficulty (the AI against {against}, flags only)', '']
    mine, theirs = facts_summary(runs, label, log), facts_summary(runs, against, log)
    if not mine or not theirs:
        return out + [f'No saves to read for {label if not mine else against}.']
    a, b = game_facts.by_year(theirs), game_facts.by_year(mine)
    years = sorted(set(a) & set(b))
    flags = []
    for y in years:
        for key, (low, high) in NOISE.items():
            x, z = float(a[y].get(key) or 0), float(b[y].get(key) or 0)
            if x <= 0 or z <= 0:
                continue
            ratio = z / x
            if not low <= ratio <= high:
                flags.append((y, key, ratio, low, high))
    if not years:
        return out + ['The two runs share no game year.']
    out.append(f'{len(years)} game years compared ({years[0]}-{years[-1]}), {len(NOISE)} AI figures each.')
    # A mod's AI bonuses (such as ACoT's) multiply AI economies many times over; the modifier's name stays even when its
    # effects are emptied, so the effect is tested: an AI economy several times larger or smaller in most years is a
    # difference of settings, not of the engine.
    ratios = [float(b[y].get('ai_median_economy_power') or 0) / float(a[y]['ai_median_economy_power'])
              for y in years if float(a[y].get('ai_median_economy_power') or 0) > 0]
    if ratios and sum(1 for r in ratios if r > 3 or r < 1 / 3) > len(ratios) / 2:
        out.append(f'NOT COMPARABLE: the AI economies differ {statistics.median(ratios):.2f}x in most years, more than any '
                   'engine change could. The two runs most likely differ in AI difficulty bonuses (for example ACoT\'s). '
                   'The flags below show the settings, not the engine; compare runs with the same settings.')
    # Runs from one save start alike; two new games (different galaxies) drift apart further than the measured spread.
    first = years[0]
    start_a, start_b = float(a[first].get('ai_total_economy_power') or 0), float(b[first].get('ai_total_economy_power') or 0)
    if not (start_a > 0 and 0.99 <= start_b / start_a <= 1.01):
        out.append('The two runs start from different galaxies (new games), so they drift apart more than the spread, which '
                   'comes from two runs of one save: expect some flags either way, and read the direction across years.')
    if not flags:
        out.append('Nothing outside the normal game-to-game spread: no sign the AI got weaker or stronger.')
        return out
    out.append(f'{len(flags)} year-figures outside the spread (run / {against}; the spread in brackets):')
    by_key = defaultdict(list)
    for y, key, ratio, low, high in flags:
        by_key[key].append((y, ratio, low, high))
    for key, items in sorted(by_key.items(), key=lambda kv: -len(kv[1])):
        low, high = items[0][2], items[0][3]
        sample = ', '.join(f'{y}: {r:.2f}' for y, r, _, _ in items[:8]) + (' ...' if len(items) > 8 else '')
        direction = 'lower' if statistics.median(r for _, r, _, _ in items) < 1 else 'higher'
        out.append(f'- {WORDS.get(key, key)} [{low:.2f}-{high:.2f}]: {len(items)} years, mostly {direction}: {sample}')
    out.append('One run against one run: a flag is a reason to look, not a verdict (wars and conquests differ between games).')
    return out


# ---- Crashes ---------------------------------------------------------------------------------------------------------
def crash_section(run: Timing, crashes: Path) -> list[str]:
    out = ['## Crashes', '']
    if not run.start or not run.end:
        return out + ['The run has no wall-clock window (a yearly timing file), so crash folders cannot be matched to it.']
    window = (run.start - timedelta(minutes=10), run.end + timedelta(minutes=10))
    if not crashes.exists():
        return out + [f'No crash folder at {crashes}.']
    found = []
    for folder in crashes.iterdir():
        m = re.search(r'(\d{8})_(\d{6})', folder.name)
        when = datetime.strptime(''.join(m.groups()), '%Y%m%d%H%M%S') if m else datetime.fromtimestamp(folder.stat().st_mtime)
        if window[0] <= when <= window[1]:
            found.append((when, folder.name))
    span = f'{run.start:%Y-%m-%d %H:%M} to {run.end:%H:%M}'
    if not found:
        return out + [f'No crash during the run ({span}, give or take 10 minutes).']
    return out + [f'{len(found)} crash folder(s) during the run ({span}):'] + [f'- {name} ({when:%H:%M:%S})' for when, name in sorted(found)]


# ---- The mod's logs --------------------------------------------------------------------------------------------------
def game_date(day: int) -> str:
    d = day - DAY0
    return f'{2200 + d // 360}.{d % 360 // 30 + 1:02d}.{d % 30 + 1:02d}'


def log_section(main_log: Path | None, script_log: Path | None) -> list[str]:
    out = ['## The mod\'s logs', '']
    if main_log and main_log.exists():
        text = main_log.read_text(encoding='utf-8', errors='replace').splitlines()
        firsts = [l for l in text if re.match(r'fleet_ceiling day \d+: country', l)]
        stopped = sum(int(m.group(1)) for l in text for m in [re.match(r'fleet_ceiling days \d+-\d+: (\d+) military ship orders stopped', l)] if m)
        if firsts or stopped:
            first_day = int(re.match(r'fleet_ceiling day (\d+)', firsts[0]).group(1)) if firsts else None
            out.append(f'- Fleet ceiling: {len(firsts)} countr{"y" if len(firsts) == 1 else "ies"} reached it'
                       + (f' (first on {game_date(first_day)})' if first_day else '') + f'; {stopped} warship orders stopped in all.')
        else:
            out.append('- Fleet ceiling: no country reached it.')
        sleeps = [l for l in text if l.startswith('fleet_hibernate ')]
        if sleeps:
            m = re.search(r'asleep on ([\d.]+)% of ship-days', sleeps[-1])
            out.append(f'- Fleet hibernation: {len(sleeps)} 30-day lines; the last says AI ships slept on '
                       f'{m.group(1) if m else "?"}% of their off-day ship-days.')
        else:
            out.append('- Fleet hibernation: no 30-day line (an older build, or the feature off).')
        trips = [l for l in text if l.startswith('spam_guard') and 'tripped' in l]
        if trips:
            kinds = Counter(l.split()[1] for l in trips)
            out.append(f'- Spam guard: {len(trips)} trips ({", ".join(f"{k} {n}" for k, n in kinds.most_common())}).')
        else:
            out.append('- Spam guard: no trips.')
    else:
        out.append(f'- No mod log found{f" at {main_log}" if main_log else ""}.')
    if script_log and script_log.exists():
        lines = script_log.read_text(encoding='utf-8', errors='replace').splitlines()
        starts = [i for i, l in enumerate(lines) if l.startswith('script_watch: game days')]
        if not starts:
            out.append('- Script watch: no report in the log.')
            return out
        report = lines[starts[-1]:]
        out.append(f'- Script watch, the last report: {report[0][len("script_watch: "):]}')
        # The rows of the by-time list and of the sampled section; the by-runs list repeats the same events.
        rows, counting = [], True
        for l in report:
            if l.strip().startswith('by runs'):
                counting = False
            elif l.strip().startswith('by time') or 'sampled main thread' in l:
                counting = True
            elif counting and re.match(r'\s+\d+\. ', l):
                rows.append(l)
        mods = Counter()
        for l in rows:
            m = re.search(r'([\d.]+) ms/day(?: sampled)?(?: \(trigger [^)]*\))?\s{2}(.+)$', l)
            if m and m.group(2) != '(mod not known)':
                mods[m.group(2)] += float(m.group(1))
        sampled = [l for l in report if 'sampled main thread' in l]
        if sampled:
            out.append('  ' + sampled[0].strip())
        for l in rows[:5]:
            out.append('  ' + re.sub(r'\s{2,}', '  ', l.strip()))
        if mods:
            out.append('  Mods behind the listed rows, by time: ' +
                       '; '.join(f'{name} {ms:.2f} ms/day' for name, ms in mods.most_common(5)))
        elif all('(unnamed)' in l for l in rows):
            out.append('  Every row is unnamed: this log comes from a build before the event-name fix.')
    else:
        out.append('- No script watch log found.')
    return out


def find_log(runs: Path, label: str, suffix: str) -> Path | None:
    """`<label>_<suffix>`, else a file whose name starts with the label's first word and ends with the suffix."""
    exact = runs / f'{label}_{suffix}'
    if exact.exists():
        return exact
    stem = label.split('_')[0]
    candidates = sorted(runs.glob(f'{stem}*_{suffix}'))
    return candidates[-1] if candidates else None


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('label')
    p.add_argument('--baseline', nargs='*', default=list(BASELINES))
    p.add_argument('--facts-against', default=FACTS_AGAINST)
    p.add_argument('--runs', type=Path, default=RUNS)
    p.add_argument('--crashes', type=Path, default=CRASHES)
    p.add_argument('--log', type=Path)
    p.add_argument('--script-log', type=Path)
    p.add_argument('--no-facts', action='store_true', help='skip the difficulty section (reading saves the first time)')
    args = p.parse_args()

    run = read_timing(args.runs, args.label)
    if not run:
        print(f'No timing file for {args.label} in {args.runs} ({args.label}_saves.csv or {args.label}_years.csv).')
        return 1
    baselines = [t for t in (read_timing(args.runs, b) for b in args.baseline if b != args.label) if t]
    log = lambda line: print(line, file=sys.stderr)
    lines = [f'# Benchmark report: {args.label}', '', f'Timing from {run.source}.', '']
    lines += speed_section(run, baselines) + ['']
    if not args.no_facts:
        if args.facts_against == args.label:
            lines += ['## Difficulty', '', 'The run is its own reference; pass --facts-against another run.', '']
        else:
            lines += difficulty_section(args.runs, args.label, args.facts_against, log) + ['']
    lines += crash_section(run, args.crashes) + ['']
    lines += log_section(args.log or find_log(args.runs, args.label, 'stellaris_mt.log'),
                         args.script_log or find_log(args.runs, args.label, 'stellaris_mt_script.log'))
    print('\n'.join(lines))
    return 0


if __name__ == '__main__':
    sys.exit(main())
