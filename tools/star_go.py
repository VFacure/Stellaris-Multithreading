"""The Star's go for the owner's sitting (BACKLOG.md I9): step C's verdicts as `star_go.json`.

    python tools/star_go.py RESULTS [--manifest research/builds/<id>/manifest.json] [--allow-unfenced]
                                    [--min-windows N] [--max-unfenced N] [--print-only]

RESULTS is the sitting's results folder (tools/owner_sitting.ps1 names it). The script reads step C's write watch log
(`step_C/a3_combined.jsonl`) and the analyser's summary of it (`step_C/a3_combined.jsonl.summary.json`, written by
tools/analyze_write_watch.py in the pause), checks that the two agree (without the summary, it reads the log alone),
and writes `RESULTS/star_go.json`:

    {"enable": [feature names], "save_parallel": [save section keys]}

which the kit's pause is waiting for. Beside it, `star_go_reasons.json` says why each switch is in or out.

What goes in, and nothing else:
- A country piece (`piece_research`, `piece_projects`, `piece_diplomacy`, `piece_detection`) whose candidate opened at
  least --min-windows windows and reads `clean` or `clean apart from the random generator` (the per-country streams
  cover the generator), with no access by another thread. Any other cross-write keeps it out.
- `ships_monthly`, by the same rule, once the watch has a `ships_monthly` candidate. The current watch has none (a
  fleet's ships would need a watch of their own, research/A3 Diagnostic Run.md), so it is reported as having no window.
- A save section whose window ran (its `save_section` line) and reads `clean`: the random streams do not cover a save,
  so here even the generator keeps a section out. Any clean section also switches on `save_split`, without which the
  parallel list does nothing.

Every run of the log has to pass for a switch to go in. A run with no totals line, dropped trips or protection failures
is not the whole picture, and while the log holds one, nothing is switched on at all. A run without the heap fence (`-WithoutHeap`) saw only
the countries and the named globals, so it switches nothing on unless --allow-unfenced says the Star accepts that.
A region the system would not let the fence protect (an `unfenced` line, C-104) is a hole the log names, not a failure:
up to --max-unfenced of them per run are accepted and listed among the warnings with their sizes. More than that, or
a totals line that counts more holes than the log names, switches nothing on.
Every name is checked against the manifest before anything is written.
"""
import argparse
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from analyze_write_watch import allocator_ranges, read_log, summarise  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_MANIFEST = ROOT / 'research' / 'builds' / '4_6_0_6b23d65a' / 'manifest.json'
# Watch candidate -> the evidence-gated feature its verdict switches (research/A3 Diagnostic Run.md).
PIECES = {'research': 'piece_research', 'projects': 'piece_projects', 'diplomacy': 'piece_diplomacy',
          'detection': 'piece_detection', 'ships_monthly': 'ships_monthly'}
PIECE_CLEAN = {'clean', 'clean apart from the random generator'}
SAVE_FEATURE = 'save_split'
# The fields a summary and a fresh reading of the log must agree on (the routines differ: the kit's summary has the
# executable's routine starts, a reading without it has addresses).
COMPARED = ('verdict', 'accesses', 'other_threads', 'shared', 'windows')


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


# Holes one run may have (regions the system would not protect). The 2026-11-27 sitting's fence failed ten times a window.
MAX_UNFENCED = 16


def run_problems(run, allow_unfenced, max_unfenced=MAX_UNFENCED):
    """Why nothing at all may be switched on from this run (empty when the run is usable)."""
    start, totals = run['start'], run['totals']
    if totals is None:
        return ['no totals line: the game closed before the first one, so every count is a lower bound']
    problems = []
    if totals.get('dropped'):
        problems.append(f'{totals["dropped"]} trips dropped (the key table was full)')
    if totals.get('protect_failures'):
        problems.append(f'{totals["protect_failures"]} protection failures')
    if not start.get('heap') and not allow_unfenced:
        problems.append('the heap was not fenced (-WithoutHeap): only countries and the named globals were watched')
    holes, named = totals.get('unfenced_regions', 0), len(run.get('unfenced', []))
    if holes > named:
        problems.append(f'{holes} regions were not fenced but the log names {named}: a hole nobody can account for')
    elif holes > max_unfenced:
        problems.append(f'{holes} regions were not fenced (at most {max_unfenced} accepted)')
    return problems


def run_warnings(run):
    totals = run['totals'] or {}
    warnings = []
    if totals.get('unknown_callers'):
        warnings.append(f'{totals["unknown_callers"]} candidate calls had no registered country and were not watched')
    if totals.get('nested'):
        warnings.append(f'{totals["nested"]} candidate calls were made inside another window and were not watched apart')
    if totals.get('own_overflow'):
        warnings.append(f'{totals["own_overflow"]} own blocks beyond the table read as heap (stricter, not looser)')
    for region in run.get('unfenced', []):
        warnings.append(f'not fenced: {region["size"]} bytes at {region["address"]} (allocation {region["allocation"]}, '
                        f'protection {region["protect"]}, error {region["error"]}): writes there were not seen')
    return warnings


def judge_piece(candidate, min_windows):
    windows = candidate.get('windows')
    if windows is None:
        return 'no window count: the log is from a build before candidate_windows'
    if windows < min_windows:
        return f'{windows} windows (at least {min_windows} needed)'
    if candidate['verdict'] not in PIECE_CLEAN:
        return f'{candidate["verdict"]}: {", ".join(candidate["shared"])}'
    if candidate['other_threads']:
        return f'{candidate["other_threads"]} accesses by another thread during its windows'
    return None


def judge_section(candidate):
    # One save writes each section once, so one window is the evidence a section can have.
    windows = candidate.get('windows') or 0
    if windows < 1:
        return 'no window: its save_section line is missing'
    if candidate['verdict'] != 'clean':
        return f'{candidate["verdict"]}: {", ".join(candidate["shared"])}'
    if candidate['other_threads']:
        return f'{candidate["other_threads"]} accesses by another thread during its windows'
    return None


def decide(runs, summaries, manifest, allow_unfenced=False, min_windows=1, max_unfenced=MAX_UNFENCED):
    """(go, reasons). `runs` are read_log's runs, `summaries` the analyser's, one per run (None: read from the log alone)."""
    features = set(manifest['features'])
    keys = [s['key'] for s in manifest.get('save_sections', {}).get('sections', [])]
    # The allocator's own bookkeeping in a save section is told apart as the kit's analysis tells it (M-67).
    fresh = [summarise(run, None, manifest.get('save_sections', {}).get('sections', []), allocator_ranges(manifest)) for run in runs]
    if summaries is None:
        summaries = fresh
    if len(runs) != len(summaries):
        raise ValueError(f'the summary has {len(summaries)} runs and the log {len(runs)}: the summary is not of this log')
    for number, (mine, theirs) in enumerate(zip(fresh, summaries), 1):
        if set(mine['candidates']) != set(theirs['candidates']):
            raise ValueError(f'run {number}: the summary and the log name different candidates')
        for name, candidate in mine['candidates'].items():
            other = theirs['candidates'][name]
            differ = [f for f in COMPARED if f in other and candidate.get(f) != other.get(f)]
            if differ or 'windows' not in other:
                raise ValueError(f'run {number}, {name}: the summary disagrees with the log on '
                                 f'{", ".join(differ) or "windows (missing: an analyser before window counts)"}')
    pieces = {feature: [] for feature in PIECES.values()}      # feature -> reasons against it, per run
    pieces_seen = {feature: 0 for feature in PIECES.values()}
    sections = {key: [] for key in keys}
    sections_seen = {key: 0 for key in keys}
    reasons = dict(runs=[], pieces={}, save_sections={}, warnings=[])
    # One untrustworthy run is enough to switch nothing on: its reasons stand for every switch.
    blocking = [f'run {n}: {p}' for n, run in enumerate(runs, 1) for p in run_problems(run, allow_unfenced, max_unfenced)]
    for number, (run, summary) in enumerate(zip(runs, fresh), 1):
        problems = run_problems(run, allow_unfenced, max_unfenced)
        reasons['runs'].append(dict(run=number, candidates=list(run['start']['candidates']), heap=bool(run['start'].get('heap')),
                                    save=bool(run['start'].get('save')), totals=run['totals'], problems=problems))
        reasons['warnings'] += [f'run {number}: {w}' for w in run_warnings(run)]
        for name, candidate in summary['candidates'].items():
            if name.startswith('save:'):
                key = name[5:]
                if key not in sections:
                    raise ValueError(f'run {number}: save section {key} is not in the manifest')
                sections_seen[key] += 1
                why = judge_section(candidate)
                sections[key] += [f'run {number}: {why}'] if why else []
            elif name in PIECES:
                feature = PIECES[name]
                pieces_seen[feature] += 1
                why = judge_piece(candidate, min_windows)
                pieces[feature] += [f'run {number}: {why}'] if why else []
            else:
                reasons['warnings'].append(f'run {number}: candidate {name} switches no feature; left out')
    enable, save_parallel = [], []
    for feature in PIECES.values():
        if not pieces_seen[feature]:
            why = ['not watched in any run: the watch has no candidate for it' if feature == 'ships_monthly'
                   else 'not watched in any run']
        else:
            why = blocking or pieces[feature]
        reasons['pieces'][feature] = dict(enable=not why, why=why)
        if not why:
            enable.append(feature)
    for key in keys:
        why = (blocking or sections[key]) if sections_seen[key] else ['not watched: no save, or its window never ran']
        reasons['save_sections'][key] = dict(parallel=not why, why=why)
        if not why:
            save_parallel.append(key)
    if save_parallel:
        enable.append(SAVE_FEATURE)
    reasons['save_split'] = dict(enable=bool(save_parallel), why=[] if save_parallel else ['no save section reads clean'])
    unknown = [f for f in enable if f not in features] + [k for k in save_parallel if k not in keys]
    if unknown:
        raise ValueError(f'names the manifest does not have: {", ".join(unknown)}')
    return dict(enable=enable, save_parallel=save_parallel), reasons


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('results', type=Path, help="the sitting's results folder")
    parser.add_argument('--manifest', type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument('--log', type=Path, help='default: RESULTS/step_C/a3_combined.jsonl')
    parser.add_argument('--summary', type=Path, help='default: the log path + .summary.json')
    parser.add_argument('--allow-unfenced', action='store_true', help='accept a run without the heap fence')
    parser.add_argument('--min-windows', type=int, default=1, help='windows a country piece needs (a save section needs one)')
    parser.add_argument('--max-unfenced', type=int, default=MAX_UNFENCED, help='regions a run may leave unfenced, each named')
    parser.add_argument('--print-only', action='store_true', help='print the go, write nothing')
    args = parser.parse_args(argv)
    if args.min_windows < 1:
        parser.error('--min-windows must be at least 1')
    if args.max_unfenced < 0:
        parser.error('--max-unfenced must not be negative')
    log = args.log or args.results / 'step_C' / 'a3_combined.jsonl'
    summary_path = args.summary or Path(f'{log}.summary.json')
    for path in (log, args.manifest):
        if not path.is_file():
            print(f'star_go: missing {path}; no go written', file=sys.stderr)
            return 2
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        runs = read_log(log)
        summaries = json.loads(summary_path.read_text(encoding='utf-8')) if summary_path.is_file() else None
        if summaries is None:
            print(f'note: no analyser summary ({summary_path}); the verdicts come from the log alone')
        elif not isinstance(summaries, list):
            raise ValueError('the summary is not a list of runs')
        go, reasons = decide(runs, summaries, manifest, args.allow_unfenced, args.min_windows, args.max_unfenced)
    except (ValueError, KeyError, TypeError, json.JSONDecodeError, SystemExit) as error:
        print(f'star_go: {error}; no go written', file=sys.stderr)
        return 1
    reasons['inputs'] = dict(log=str(log), log_sha256=sha256(log), summary=str(summary_path),
                             summary_sha256=sha256(summary_path) if summary_path.is_file() else None,
                             manifest=str(args.manifest), allow_unfenced=args.allow_unfenced, min_windows=args.min_windows,
                             max_unfenced=args.max_unfenced)
    reasons['go'] = go
    for feature, verdict in reasons['pieces'].items():
        print(f'{"ON " if verdict["enable"] else "off"}  {feature}' + ('' if verdict['enable'] else f': {"; ".join(verdict["why"])}'))
    print(f'{"ON " if reasons["save_split"]["enable"] else "off"}  {SAVE_FEATURE}: {len(go["save_parallel"])} of '
          f'{len(reasons["save_sections"])} sections clean' + (f' ({", ".join(go["save_parallel"])})' if go['save_parallel'] else ''))
    for warning in reasons['warnings']:
        print(f'note: {warning}')
    if args.print_only:
        print(json.dumps(go))
        return 0
    # The reasons first: the kit takes the go the moment star_go.json appears.
    (args.results / 'star_go_reasons.json').write_text(json.dumps(reasons, indent=2) + '\n', encoding='utf-8')
    temporary = args.results / 'star_go.json.part'
    temporary.write_text(json.dumps(go) + '\n', encoding='utf-8')
    temporary.replace(args.results / 'star_go.json')
    print(f'wrote {args.results / "star_go.json"}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
