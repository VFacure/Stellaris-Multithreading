"""Compare the main thread of two sampler captures of the same save, per game day (B-35).

    python tools/hotspot_compare.py --modded <step_B folder> --vanilla <step_A folder> --output <report.json>
                                    [--sites 0x3ce320,0x2ecf40,...] [--top 40]

Each folder is one step of the owner's sitting kit (tools/owner_sitting.ps1): its samples_<id>.jsonl, captured by
smt_sample.exe while the game runs at the fastest speed, and its result.json, whose mean seconds per game day turns the
capture's window into game days. The main thread is the busiest thread; it paces the simulation, so its cycles per game
day are what a speed-up removes.

The report gives, for each capture and for the two side by side:
- the main thread's cycles per game day (millions);
- the functions with the most inclusive and exclusive main-thread cycles per game day;
- for each function named with --sites, its cycles per game day under each of its call sites (the return address in the
  innermost frame of that function), which splits a frame or a tick into the calls it makes.

profile_report.py resolves the addresses (the executable's unwind table and the build manifest's routines). It reads
files only; it never starts or reads from a game.
"""
import argparse
import json
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from profile_report import FunctionMap, manifest_extents, read_samples, unwind_ranges  # noqa: E402

GAME = 'stellaris.exe'
DEFAULT_SITES = (0x3ce320, 0x2ecf40, 0x2ee400, 0xa321e0)  # the idler frame, the tick, the micro update, the per-frame slot


def capture_days(step):
    """Game days the capture window covers: its length over the step's mean seconds per game day."""
    result = json.loads((step / 'result.json').read_text(encoding='utf-8'))
    per_day = result['stats']['mean_seconds_per_day']
    if not per_day or per_day <= 0:
        raise ValueError(f'{step}: result.json has no mean seconds per game day')
    return per_day


def analyse(step, ranges, manifest, sites, top):
    samples_path = next(step.glob('samples_*.jsonl'), None)
    if samples_path is None:
        raise ValueError(f'{step}: no samples_*.jsonl')
    records = read_samples(samples_path)
    modules = [(r['base'], r['base'] + r['size'], r['name']) for r in records if r['type'] == 'module']
    functions = FunctionMap(modules, ranges, manifest_extents(manifest))
    game_base = next((m[0] for m in modules if m[2].lower() == GAME), None)
    samples = [r for r in records if r['type'] == 'sample']
    end = next(r for r in records if r['type'] == 'end')
    by_thread = Counter()
    for s in samples:
        by_thread[s['tid']] += s['cycles_since_previous']
    if not by_thread:
        raise ValueError(f'{samples_path}: no samples')
    main = by_thread.most_common(1)[0][0]
    days = end['elapsed_ms'] / 1000 / capture_days(step)
    inclusive, exclusive = Counter(), Counter()
    under = {site: Counter() for site in sites}
    for s in samples:
        if s['tid'] != main or not s['stack']:
            continue
        cycles = s['cycles_since_previous']
        frames = [functions.resolve(a) for a in s['stack']]
        labels = [FunctionMap.label(*f) for f in frames]
        exclusive[labels[0]] += cycles
        for label in set(labels):
            inclusive[label] += cycles
        for site in sites:
            for depth, (module, start, _) in enumerate(frames):
                if module.lower() == GAME and start == site:
                    key = 'self' if depth == 0 else hex(s['stack'][depth] - game_base)
                    under[site][key] += cycles
                    break
    scale = 1 / days / 1e6
    return dict(samples=str(samples_path.name), main_thread=main, game_days=round(days, 1),
                main_mcycles_per_day=round(by_thread[main] * scale, 2),
                inclusive={k: v * scale for k, v in inclusive.most_common()},
                exclusive={k: v * scale for k, v in exclusive.most_common(top * 4)},
                sites={hex(site): {k: v * scale for k, v in c.most_common()} for site, c in under.items()})


def side_by_side(modded, vanilla, key, top, floor=0.5):
    rows = []
    names = set(modded[key]) | set(vanilla[key])
    for name in names:
        b, a = modded[key].get(name, 0.0), vanilla[key].get(name, 0.0)
        if max(a, b) >= floor:
            rows.append(dict(function=name, modded=round(b, 2), vanilla=round(a, 2), ratio=round(b / a, 2) if a else None,
                             modded_share=round(b / modded['main_mcycles_per_day'], 4)))
    return sorted(rows, key=lambda r: -r['modded'])[:top]


def build(modded_step, vanilla_step, ranges, manifest, sites=DEFAULT_SITES, top=40):
    modded = analyse(modded_step, ranges, manifest, sites, top)
    vanilla = analyse(vanilla_step, ranges, manifest, sites, top)
    report = dict(
        schema_version=1,
        caveat='Cycles per game day from sampled main-thread cycles over the capture window, scaled by the step\'s mean '
               'seconds per day; inclusive counts overlap. Sampling suspends threads and favours long-running code.',
        modded=dict(samples=modded['samples'], game_days=modded['game_days'], main_mcycles_per_day=modded['main_mcycles_per_day']),
        vanilla=dict(samples=vanilla['samples'], game_days=vanilla['game_days'], main_mcycles_per_day=vanilla['main_mcycles_per_day']),
        inclusive=side_by_side(modded, vanilla, 'inclusive', top),
        exclusive=side_by_side(modded, vanilla, 'exclusive', top),
        sites={})
    for site in sites:
        rows = []
        key = hex(site)
        for call in set(modded['sites'][key]) | set(vanilla['sites'][key]):
            b, a = modded['sites'][key].get(call, 0.0), vanilla['sites'][key].get(call, 0.0)
            if max(a, b) >= 0.5:
                rows.append(dict(call=call, modded=round(b, 2), vanilla=round(a, 2)))
        report['sites'][key] = sorted(rows, key=lambda r: -max(r['modded'], r['vanilla']))
    return report


def print_summary(report):
    m, v = report['modded'], report['vanilla']
    print(f'main thread, Mcycles per game day: modded {m["main_mcycles_per_day"]} ({m["game_days"]} days), '
          f'vanilla {v["main_mcycles_per_day"]} ({v["game_days"]} days)')
    print('  modded  vanilla  ratio  share  inclusive')
    for row in report['inclusive'][:20]:
        ratio = '-' if row['ratio'] is None else f'{row["ratio"]:.2f}'
        print(f'{row["modded"]:8.2f} {row["vanilla"]:8.2f} {ratio:>6} {row["modded_share"] * 100:5.1f}%  {row["function"]}')
    for site, rows in report['sites'].items():
        print(f'calls of {site}:')
        for row in rows[:8]:
            print(f'  {row["call"]:>10} {row["modded"]:8.2f} {row["vanilla"]:8.2f}')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--modded', type=Path, required=True, help='the sitting step with the DLL (step_B)')
    parser.add_argument('--vanilla', type=Path, required=True, help='the sitting step without it (step_A)')
    parser.add_argument('--manifest', type=Path,
                        default=Path(__file__).resolve().parents[1] / 'research/builds/4_6_0_6b23d65a/manifest.json')
    parser.add_argument('--exe', type=Path, default=Path(r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe'),
                        help='the game executable, read for its unwind table only')
    parser.add_argument('--sites', default=','.join(hex(s) for s in DEFAULT_SITES),
                        help='comma-separated function RVAs to split by call site')
    parser.add_argument('--top', type=int, default=40)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    sites = tuple(int(s, 16) for s in args.sites.split(',') if s)
    report = build(args.modded, args.vanilla, unwind_ranges(args.exe), manifest, sites, args.top)
    args.output.write_text(json.dumps(report, indent=2), encoding='utf-8')
    print_summary(report)
    print(f'Report written to {args.output}')


if __name__ == '__main__':
    main()
