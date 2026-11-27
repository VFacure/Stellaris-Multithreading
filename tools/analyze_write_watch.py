"""Summarise a country write watch log (stellaris_mt_a3.jsonl, written by Feature2::country_write_watch).

    python tools/analyze_write_watch.py LOG [--manifest research/builds/<id>/manifest.json --exe <stellaris.exe>]
                                            [--output summary.json]

For each watched candidate it answers the split's question: what did the subtree touch that was not its own
country's? Trips are grouped by the routine that made the access. With --manifest and --exe, a code address inside
the game is given the start of its routine (from the executable's unwind table); without them it stays an address.

With the heap fence (choice `heap`, A7) the log also holds writes into the game's own data (`image`, by RVA), into
heap memory the run did not allocate (`heap`) and into blocks it allocated itself (`own`). Own blocks are the run's:
they are reported apart and do not count against it. Accesses by other threads during a window are reported apart
too: they are not the candidate's. Each candidate gets a verdict: `clean` (nothing outside its own country), `clean
apart from the random generator` (only random_state and random_last, which the per-country streams cover), or
`touches shared state`.

With the save watch (choice `save`, save_split.hpp) each section of a save is its own candidate, `save:<key>`. Its
writes into its own output (the writer, the memory file, the blob and its storage) are not trapped, so a section that
writes nothing else reads `clean`. Only `clean` lets a section be written on a worker: the random streams do not cover a
save. The summary lists those sections under `save_parallel`, with their sites, for the manifest's `parallel` flags. With
--manifest, a section that was never trapped is listed too, but only when a `save_section` line shows its window ran.

Each candidate also gets `windows`, how many windows it opened: the totals line's `candidate_windows` for a country
candidate (None for a log from a build before them), its `save_section` lines for a section. A candidate that never
opened a window reads `clean` only because nothing could trip; tools/star_go.py switches nothing on without a window.

The log's count lines are cumulative; the last one for a key is its total. A key with no count line was seen at
least once (its trip line) and is counted as 1. A log that ends before its last totals line was written (the game was
closed between two of them) undercounts by what happened since; the totals line used is printed.
"""
import argparse
import json
from collections import defaultdict
from pathlib import Path

# Globals the per-country random streams stand in for (src/country_rng.hpp): a write there is not a cross-empire one.
RANDOM_GLOBALS = {'random_state', 'random_last'}
TARGET_NAMES = {'country': 'another country', 'image': 'game data', 'heap': 'heap', 'own': 'own blocks'}


def read_log(path):
    """The runs in the log: each `start` line opens one, since a new game session appends to the same file."""
    runs = []
    for number, line in enumerate(Path(path).read_text(encoding='utf-8').splitlines(), 1):
        if not line.strip():
            continue
        try:
            record = json.loads(line)
        except json.JSONDecodeError:
            # A line cut short when the game closed: everything before it stands.
            print(f'line {number}: not complete, left out')
            continue
        if record['type'] == 'start':
            runs.append(dict(start=record, trips={}, counts={}, totals=None, watched_sections={}))
        elif not runs:
            raise SystemExit(f'line {number}: a {record["type"]} line before any start line')
        elif record['type'] == 'trip':
            runs[-1]['trips'][record['key']] = record
        elif record['type'] == 'count':
            runs[-1]['counts'][record['key']] = record['count']
        elif record['type'] == 'totals':
            runs[-1]['totals'] = record
        elif record['type'] == 'save_section':
            watched = runs[-1]['watched_sections']
            watched[record['section']] = watched.get(record['section'], 0) + 1
    return runs


def routine_of(code, binary):
    """The routine a game code address lies in, as its start RVA; other addresses unchanged."""
    if binary is None or not code.startswith('0x'):
        return code
    span = binary.enclosing(int(code, 16))
    return hex(span[0]) if span else code


def target_of(trip):
    return trip['global'] if trip['target'] == 'global' else TARGET_NAMES.get(trip['target'], trip['target'])


def verdict(shared_targets):
    if not shared_targets:
        return 'clean'
    if shared_targets <= RANDOM_GLOBALS:
        return 'clean apart from the random generator'
    return 'touches shared state'


def candidate_of(trip):
    return f'save:{trip["section"]}' if trip['candidate'] == 'save' else trip['candidate']


def summarise(run, binary, sections=()):
    candidates = {}
    for key, trip in run['trips'].items():
        count = run['counts'].get(key, 1)
        candidate = candidates.setdefault(candidate_of(trip), dict(accesses=0, own=0, other_threads=0, shared=set(),
                                                                  by_target=defaultdict(int), routines={}))
        target = target_of(trip)
        watched = trip['thread'] == 'watched'
        kind = f'{trip["access"]} {target}' + ('' if watched else ' (another thread)')
        if not watched:
            candidate['other_threads'] += count
        elif trip['target'] == 'own':
            candidate['own'] += count
        else:
            candidate['accesses'] += count
            candidate['shared'].add(target)
        candidate['by_target'][kind] += count
        routine = candidate['routines'].setdefault((routine_of(trip['code'], binary), kind),
                                                   dict(count=0, offsets=set(), sample=trip))
        routine['count'] += count
        routine['offsets'].add(trip['offset'])
    result = dict(start=run['start'], totals=run['totals'], candidates={})
    for name, candidate in candidates.items():
        rows = [dict(routine=routine, access=kind, count=row['count'], offsets=sorted(row['offsets'], key=lambda o: int(o, 16)),
                     first_code=row['sample']['code'], first_stack=[routine_of(c, binary) for c in row['sample']['stack']],
                     first_countries=[row['sample']['subject_country'], row['sample'].get('target_country')])
                for (routine, kind), row in candidate['routines'].items()]
        rows.sort(key=lambda row: -row['count'])
        result['candidates'][name] = dict(accesses=candidate['accesses'], own=candidate['own'], other_threads=candidate['other_threads'],
                                          verdict=verdict(candidate['shared']), shared=sorted(candidate['shared']),
                                          by_target=dict(candidate['by_target']), routines=rows)
    names = list(run['start']['candidates'])
    if run['start'].get('save'):
        names += [f'save:{s["key"]}' for s in sections if s['key'] in run['watched_sections']]
    for name in names:
        result['candidates'].setdefault(name, dict(accesses=0, own=0, other_threads=0, verdict='clean', shared=[], by_target={}, routines=[]))
    # Each candidate's windows: the totals line's `candidate_windows` for a country candidate (None for a log written before
    # it had them), the `save_section` lines for a section. A candidate with no window has no verdict, however clean (I9).
    counted = (run['totals'] or {}).get('candidate_windows')
    for name, candidate in result['candidates'].items():
        if name.startswith('save:'):
            candidate['windows'] = run['watched_sections'].get(name[5:], 0)
        else:
            candidate['windows'] = None if counted is None else counted.get(name, 0)
    if run['start'].get('save'):
        sites = {f'save:{s["key"]}': s['site'] for s in sections}
        sites.update({candidate_of(t): t.get('site') for t in run['trips'].values() if t['candidate'] == 'save'})
        result['save_parallel'] = [dict(section=name[5:], site=sites.get(name), saves=run['watched_sections'][name[5:]])
                                   for name, c in result['candidates'].items()
                                   if name.startswith('save:') and c['verdict'] == 'clean' and name[5:] in run['watched_sections']]
        result['save_unwatched'] = [s['key'] for s in sections if s['key'] not in run['watched_sections']]
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('log', type=Path)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--top', type=int, default=25, help='routines printed per candidate')
    args = parser.parse_args()
    binary, sections = None, []
    if args.manifest:
        from binary_query import Binary
        manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
        sections = manifest.get('save_sections', {}).get('sections', [])
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256']) if Path(args.exe).exists() else None
    runs = read_log(args.log)
    if not runs:
        raise SystemExit('the log holds no start line')
    summaries = [summarise(run, binary, sections) for run in runs]
    for number, summary in enumerate(summaries, 1):
        start, totals = summary['start'], summary['totals']
        print(f'run {number}: candidates {", ".join(start["candidates"])}; reads {"trapped" if start["reads"] else "not trapped"}; '
              f'heap {"fenced" if start.get("heap") else "not fenced"}; save {"watched" if start.get("save") else "not watched"}')
        if totals is None:
            print('  no totals line: the game closed before the first one; counts below are lower bounds')
        else:
            print(f'  windows {totals["windows"]} of {totals["calls"]} calls; trips {totals["trips"]}; by another thread '
                  f'{totals["bystander_trips"]}; dropped {totals["dropped"]}; protection failures {totals["protect_failures"]}')
            if start.get('heap'):
                print(f'  heap fence: {totals.get("fenced_regions", 0)} regions over all windows in '
                      f'{totals.get("fence_microseconds", 0) / 1e6:.1f} s; own-block writes {totals.get("own_trips", 0)}; '
                      f'own blocks beyond the table {totals.get("own_overflow", 0)}')
            if totals['dropped'] or totals['protect_failures'] or totals.get('own_overflow'):
                print('  WARNING: dropped trips or protection failures mean the log is not the whole picture')
        for name, candidate in summary['candidates'].items():
            windows = 'windows not counted' if candidate['windows'] is None else f'{candidate["windows"]} windows'
            apart = f' ({windows}; {candidate["own"]} into its own blocks, {candidate["other_threads"]} by other threads, not counted)'
            if not candidate['accesses']:
                print(f'  {name}: clean: nothing outside its own country was touched{apart}')
                continue
            print(f'  {name}: {candidate["verdict"]}: {candidate["accesses"]} accesses outside its own country{apart}')
            for kind, count in sorted(candidate['by_target'].items(), key=lambda item: -item[1]):
                print(f'    {count:>10}  {kind}')
            for row in candidate['routines'][:args.top]:
                offsets = ', '.join(row['offsets'][:6]) + (' ...' if len(row['offsets']) > 6 else '')
                print(f'    {row["count"]:>10}  {row["routine"]}  {row["access"]}  offsets {offsets}')
                print(f'                called from {" < ".join(row["first_stack"][:4])}')
        if 'save_parallel' in summary:
            print(f'  save sections clean enough for the split: {len(summary["save_parallel"])}: '
                  f'{", ".join(s["section"] for s in summary["save_parallel"])}')
            if summary['save_unwatched']:
                print(f'  save sections never watched (no save, or the section did not run): {len(summary["save_unwatched"])}')
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(summaries, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
