"""What the game's main thread was doing when the player felt a hitch, from a recording of tools/stutter_record.ps1.

    python tools/stutter_markers.py <recording folder> [--exe <stellaris.exe>] [--manifest <manifest.json>]
                                    [--before 1000] [--after 1000] [--top 25] [--output <report.json>]

A recording holds the sampler's pieces (samples_NN.jsonl), markers.txt (the system tick of each Ctrl+Alt+M press) and
recording.json (each piece's start on the same tick). Each sample's moment is its piece's start plus its `ms`.

For each marker, the window is from --before ms before the press to --after ms after it (the player presses after
feeling the hitch, so most of it lies before). In each window the report gives the main thread's sampled cycles and the
functions holding the most of them. Over all windows it ranks the functions by their cycles inside the windows and
compares each one's share there with its share of the whole recording (the lift). A function far more present in the
hitches than in normal play is where the hitch is.

The main thread is the thread with the most sampled cycles. Function names come from the executable's unwind table
(--exe) and the build manifest's routines (--manifest); without them, functions are module offsets. Read only.
"""
from __future__ import annotations

import argparse
import json
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from profile_report import FunctionMap, manifest_extents, read_samples, unwind_ranges  # noqa: E402


def read_markers(path: Path) -> list[int]:
    out = []
    for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
        line = line.strip()
        if line and not line.startswith('#'):
            out.append(int(line.split('\t')[0]))
    return sorted(out)


def load(folder: Path, ranges=(), manifest=None):
    """Every main-thread sample as (tick, cycles, labels inclusive set, label exclusive), and the markers."""
    recording = json.loads((folder / 'recording.json').read_text(encoding='utf-8-sig'))
    pieces = recording['pieces']
    if isinstance(pieces, dict):  # PowerShell writes a one-piece array as an object
        pieces = [pieces]
    per_piece = []
    totals = Counter()
    for piece in pieces:
        path = folder / piece['file']
        if piece.get('start_tick') is None or not path.exists():
            continue
        records = read_samples(path)
        modules = [(r['base'], r['base'] + r['size'], r['name']) for r in records if r['type'] == 'module']
        samples = [r for r in records if r['type'] == 'sample']
        for s in samples:
            totals[s['tid']] += s['cycles_since_previous']
        per_piece.append((int(piece['start_tick']), modules, samples))
    if not totals:
        raise SystemExit(f'{folder}: no samples')
    main = totals.most_common(1)[0][0]
    rows = []
    for start, modules, samples in per_piece:
        functions = FunctionMap(modules, ranges, manifest_extents(manifest or {}))
        for s in samples:
            if s['tid'] != main or not s['stack']:
                continue
            labels = [FunctionMap.label(*functions.resolve(a)) for a in s['stack']]
            rows.append((start + s['ms'], s['cycles_since_previous'], set(labels), labels[0]))
    rows.sort(key=lambda r: r[0])
    markers = read_markers(folder / 'markers.txt') if (folder / 'markers.txt').exists() else []
    return recording, main, rows, markers


def analyse(folder: Path, ranges=(), manifest=None, before=1000, after=1000, top=25) -> dict:
    recording, main, rows, markers = load(folder, ranges, manifest)
    all_inclusive, all_cycles = Counter(), 0
    for _, cycles, labels, _ in rows:
        all_cycles += cycles
        for label in labels:
            all_inclusive[label] += cycles
    windows, in_inclusive, in_exclusive, in_cycles, covered = [], Counter(), Counter(), 0, set()
    for k, mark in enumerate(markers):
        lo, hi = mark - before, mark + after
        inclusive, exclusive, cycles, count = Counter(), Counter(), 0, 0
        for i, (tick, c, labels, leaf) in enumerate(rows):
            if lo <= tick <= hi:
                count += 1
                cycles += c
                exclusive[leaf] += c
                for label in labels:
                    inclusive[label] += c
                if i not in covered:  # overlapping windows count a sample once in the totals
                    covered.add(i)
                    in_cycles += c
                    in_exclusive[leaf] += c
                    for label in labels:
                        in_inclusive[label] += c
        windows.append(dict(marker=k + 1, tick=mark, samples=count, main_mcycles=round(cycles / 1e6, 2),
                            top_inclusive=[dict(function=f, mcycles=round(v / 1e6, 2)) for f, v in inclusive.most_common(8)],
                            top_exclusive=[dict(function=f, mcycles=round(v / 1e6, 2)) for f, v in exclusive.most_common(5)]))
    ranked = []
    for f, v in in_inclusive.most_common():
        share_in = v / in_cycles if in_cycles else 0.0
        share_all = all_inclusive[f] / all_cycles if all_cycles else 0.0
        ranked.append(dict(function=f, mcycles_in_hitches=round(v / 1e6, 2), share_in_hitches=round(share_in, 4),
                           share_overall=round(share_all, 4), lift=round(share_in / share_all, 2) if share_all else None))
    # Rank by what the hitches hold more of than normal play: cycles in the windows above the overall share.
    ranked.sort(key=lambda r: -(r['mcycles_in_hitches'] * (1 - (r['share_overall'] / r['share_in_hitches']
                                                               if r['share_in_hitches'] else 1))))
    return dict(schema_version=1, recording=str(folder), main_thread=main, markers=len(markers),
                window_ms=dict(before=before, after=after), samples=len(rows), main_mcycles=round(all_cycles / 1e6, 2),
                hitch_mcycles=round(in_cycles / 1e6, 2), windows=windows, ranked=ranked[:top],
                exclusive_in_hitches=[dict(function=f, mcycles=round(v / 1e6, 2)) for f, v in in_exclusive.most_common(top)],
                caveat='Sampled main-thread cycles. The player presses after feeling a hitch, so the window reaches back '
                       'further than forward. Lift compares a function\'s share inside the windows with its share of the '
                       'whole recording.')


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('folder', type=Path)
    p.add_argument('--exe')
    p.add_argument('--manifest', type=Path)
    p.add_argument('--before', type=int, default=1000)
    p.add_argument('--after', type=int, default=1000)
    p.add_argument('--top', type=int, default=25)
    p.add_argument('--output', type=Path)
    args = p.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8')) if args.manifest else None
    report = analyse(args.folder, unwind_ranges(args.exe) if args.exe else (), manifest, args.before, args.after, args.top)
    print(f"{report['markers']} hitches, {report['samples']} main-thread samples, {report['hitch_mcycles']} of "
          f"{report['main_mcycles']} M cycles inside the windows")
    for w in report['windows']:
        lead = w['top_inclusive'][0]['function'] if w['top_inclusive'] else '-'
        print(f"  hitch {w['marker']}: {w['samples']} samples, {w['main_mcycles']} M cycles; most inclusive {lead}")
    print('Ranked (cycles in hitches beyond the overall share):')
    for r in report['ranked'][:args.top]:
        print(f"  {r['function']:48s} {r['mcycles_in_hitches']:9.2f} M  in hitches {r['share_in_hitches']:.1%}  "
              f"overall {r['share_overall']:.1%}  lift {r['lift']}")
    if args.output:
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
