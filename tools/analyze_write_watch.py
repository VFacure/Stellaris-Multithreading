"""Summarise a country write watch log (stellaris_mt_a3.jsonl, written by Feature2::country_write_watch).

    python tools/analyze_write_watch.py LOG [--manifest research/builds/<id>/manifest.json --exe <stellaris.exe>]
                                            [--output summary.json]

For each watched candidate it answers the split's question: what did the subtree touch that was not its own
country's? Trips are grouped by the routine that made the access. With --manifest and --exe, a code address inside
the game is given the start of its routine (from the executable's unwind table); without them it stays an address.

The log's count lines are cumulative; the last one for a key is its total. A key with no count line was seen at
least once (its trip line) and is counted as 1. A log that ends before its last totals line was written (the game was
closed between two of them) undercounts by what happened since; the totals line used is printed.
"""
import argparse
import json
from collections import defaultdict
from pathlib import Path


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
            runs.append(dict(start=record, trips={}, counts={}, totals=None))
        elif not runs:
            raise SystemExit(f'line {number}: a {record["type"]} line before any start line')
        elif record['type'] == 'trip':
            runs[-1]['trips'][record['key']] = record
        elif record['type'] == 'count':
            runs[-1]['counts'][record['key']] = record['count']
        elif record['type'] == 'totals':
            runs[-1]['totals'] = record
    return runs


def routine_of(code, binary):
    """The routine a game code address lies in, as its start RVA; other addresses unchanged."""
    if binary is None or not code.startswith('0x'):
        return code
    span = binary.enclosing(int(code, 16))
    return hex(span[0]) if span else code


def summarise(run, binary):
    candidates = {}
    for key, trip in run['trips'].items():
        count = run['counts'].get(key, 1)
        candidate = candidates.setdefault(trip['candidate'], dict(accesses=0, by_target=defaultdict(int), routines={}))
        target = trip['global'] if trip['target'] == 'global' else 'another country'
        kind = f'{trip["access"]} {target}' + ('' if trip['thread'] == 'watched' else ' (another thread)')
        candidate['accesses'] += count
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
        result['candidates'][name] = dict(accesses=candidate['accesses'], by_target=dict(candidate['by_target']), routines=rows)
    for name in run['start']['candidates']:
        result['candidates'].setdefault(name, dict(accesses=0, by_target={}, routines=[]))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('log', type=Path)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--top', type=int, default=25, help='routines printed per candidate')
    args = parser.parse_args()
    binary = None
    if args.manifest:
        from binary_query import Binary
        manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    runs = read_log(args.log)
    if not runs:
        raise SystemExit('the log holds no start line')
    summaries = [summarise(run, binary) for run in runs]
    for number, summary in enumerate(summaries, 1):
        start, totals = summary['start'], summary['totals']
        print(f'run {number}: candidates {", ".join(start["candidates"])}; reads {"trapped" if start["reads"] else "not trapped"}')
        if totals is None:
            print('  no totals line: the game closed before the first one; counts below are lower bounds')
        else:
            print(f'  windows {totals["windows"]} of {totals["calls"]} calls; trips {totals["trips"]}; by another thread '
                  f'{totals["bystander_trips"]}; dropped {totals["dropped"]}; protection failures {totals["protect_failures"]}')
            if totals['dropped'] or totals['protect_failures']:
                print('  WARNING: dropped trips or protection failures mean the log is not the whole picture')
        for name, candidate in summary['candidates'].items():
            if not candidate['accesses']:
                print(f'  {name}: nothing outside its own country was touched')
                continue
            print(f'  {name}: {candidate["accesses"]} accesses outside its own country')
            for kind, count in sorted(candidate['by_target'].items(), key=lambda item: -item[1]):
                print(f'    {count:>10}  {kind}')
            for row in candidate['routines'][:args.top]:
                offsets = ', '.join(row['offsets'][:6]) + (' ...' if len(row['offsets']) > 6 else '')
                print(f'    {row["count"]:>10}  {row["routine"]}  {row["access"]}  offsets {offsets}')
                print(f'                called from {" < ".join(row["first_stack"][:4])}')
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(summaries, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
