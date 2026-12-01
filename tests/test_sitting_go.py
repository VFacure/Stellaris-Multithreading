"""The go (tools/sitting_go.py, task I9) on synthetic step C logs.

    python tests/test_sitting_go.py [--tool tools/sitting_go.py] [--mutations]

Each case writes a model write watch log in a results folder laid out as tools/owner_sitting.ps1 leaves it, runs the
analyser on it as the kit does in the pause, then runs sitting_go and checks the go it writes (or that it refuses):

- the base log: a clean piece and a generator-only piece go in; a piece that writes another country, a piece with no
  window, a save section that writes the heap or draws from the generator, and a section whose window never ran stay
  out; any clean section brings `save_split`; ships_monthly, which the watch does not cover, stays out;
- each way a run can be untrustworthy (no totals line, dropped trips, protection failures, no heap fence) switches
  nothing on, and --allow-unfenced takes the fence back;
- each way a candidate can be dirty or unproven (another thread, the scratch message, zero windows, too few windows,
  a log before window counts, a second run that disagrees) keeps that one out;
- a summary that is not of this log, or a manifest without the names, refuses and writes no go;
- the go is exactly {"enable", "save_parallel"}, every name in the manifest, as the kit's pause reads it.

--mutations also changes tools/sitting_go.py in scratch copies, one change at a time, and checks the cases catch each.
"""
import ctypes
import argparse
import copy
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / 'research' / 'builds' / '4_6_0_6b23d65a' / 'manifest.json'
ANALYSER = ROOT / 'tools' / 'analyze_write_watch.py'
PIECES = ['research', 'projects', 'diplomacy', 'detection']


def check(ok, message):
    if not ok:
        raise SystemExit(f'FAIL: {message}')


class Log:
    """A model stellaris_mt_a3.jsonl: one or more runs, written line by line as the DLL writes them."""

    def __init__(self):
        self.lines = []
        self.key = 0

    def start(self, candidates=PIECES, heap=True, save=True):
        self.lines.append(dict(type='start', reads=False, heap=heap, save=save, country_size=15432, candidates=list(candidates),
                               globals=['random_state', 'random_last', 'scratch_message']))
        return self

    def trip(self, candidate, target, count=1, thread='watched', glob=None, section=None, access='write'):
        record = dict(type='trip', key=self.key, candidate=candidate, access=access, target=target)
        if section:
            record.update(section=section, site='0x2e1000')
        if target == 'global':
            record['global'] = glob
        elif target == 'country':
            record['target_country'] = 7
        record.update(offset=hex(0x10 + self.key * 8), code=hex(0x8f9450 + self.key), thread=thread, subject_country=3,
                      address='0x1000', stack=['0x7beb3e', '0x7bdd90'])
        self.lines.append(record)
        if count != 1:
            self.lines.append(dict(type='count', key=self.key, count=count))
        self.key += 1
        return self

    def section(self, key, times=1):
        for _ in range(times):
            self.lines.append(dict(type='save_section', section=key, site='0x2e1000'))
        return self

    def totals(self, windows=None, **extra):
        counted = {name: 120 for name in PIECES} if windows is None else windows
        record = dict(type='totals', calls=600, windows=sum(v for v in (counted or {}).values()), unknown_callers=0, nested=0,
                      trips=self.key, bystander_trips=0, neighbour_trips=0, distinct=self.key, dropped=0, protect_failures=0,
                      unwatched_objects=0, image_trips=0, heap_trips=0, own_trips=0, own_overflow=0, fenced_regions=9000,
                      fence_microseconds=1000)
        if counted is not False:
            record['candidate_windows'] = counted
        record.update(extra)
        self.lines.append(record)
        return self

    def unfenced(self, count):
        """Regions the system would not let the fence protect, each named once, as the DLL writes them."""
        for n in range(count):
            self.lines.append(dict(type='unfenced', allocation=hex(0x7ff000000000 + n * 0x100000), address=hex(0x7ff000000000 + n * 0x100000),
                                   size=0x10000, protect='0x4', memory_type='0x20000', error=87))
        return self

    def text(self):
        return ''.join(json.dumps(line) + '\n' for line in self.lines)


def base_log(**totals):
    """research clean, projects draws from the generator, diplomacy writes another country, detection never ran;
    the save's `country` section clean, `ships` writes the heap, `date` draws from the generator, `fleet` never ran."""
    log = Log().start()
    log.trip('projects', 'global', count=40, glob='random_state').trip('projects', 'global', glob='random_last')
    log.trip('diplomacy', 'country', count=12)
    log.trip('save', 'heap', section='ships').trip('save', 'global', glob='random_state', section='date')
    log.trip('research', 'own', count=5)  # into its own blocks: not counted against it
    windows = dict(research=120, projects=120, diplomacy=120, detection=0)
    log.totals(windows=windows, **totals)
    log.section('country').section('ships').section('date')
    return log


class World:
    def __init__(self, tool, scratch):
        self.tool = tool
        self.scratch = scratch
        self.number = 0

    def run(self, log, manifest=None, args=(), summary=True, summary_change=None):
        self.number += 1
        results = self.scratch / f'case_{self.number}'
        (results / 'step_C').mkdir(parents=True)
        path = results / 'step_C' / 'a3_combined.jsonl'
        path.write_text(log if isinstance(log, str) else log.text(), encoding='utf-8')
        manifest_path = MANIFEST
        if manifest is not None:
            manifest_path = results / 'manifest.json'
            manifest_path.write_text(json.dumps(manifest), encoding='utf-8')
        if summary:
            made = subprocess.run([sys.executable, str(ANALYSER), str(path), '--manifest', str(manifest_path), '--exe',
                                   str(results / 'no_such.exe'), '--output', f'{path}.summary.json'], capture_output=True, text=True, creationflags=NO_WINDOW)
            check(made.returncode == 0, f'the analyser reads the model log: {made.stdout}{made.stderr}')
            if summary_change:
                summaries = json.loads(Path(f'{path}.summary.json').read_text(encoding='utf-8'))
                summary_change(summaries)
                Path(f'{path}.summary.json').write_text(json.dumps(summaries), encoding='utf-8')
        done = subprocess.run([sys.executable, str(self.tool), str(results), '--manifest', str(manifest_path), *args],
                              capture_output=True, text=True, creationflags=NO_WINDOW)
        go_path = results / 'sitting_go.json'
        go = json.loads(go_path.read_text(encoding='utf-8')) if go_path.exists() else None
        return done, go, results


def cases(world):
    manifest = json.loads(MANIFEST.read_text(encoding='utf-8'))
    features = set(manifest['features'])
    keys = {s['key'] for s in manifest['save_sections']['sections']}
    count = 0

    def expect(log, enable, parallel, message, **kw):
        nonlocal count
        done, go, results = world.run(log, **kw)
        check(done.returncode == 0, f'{message}: sitting_go runs ({done.stdout}{done.stderr})')
        check(go is not None and set(go) == {'enable', 'save_parallel'}, f'{message}: the go has exactly enable and save_parallel ({go})')
        check(sorted(go['enable']) == sorted(enable) and sorted(go['save_parallel']) == sorted(parallel),
              f'{message}: go {go}, expected enable {sorted(enable)} and save_parallel {sorted(parallel)}\n{done.stdout}')
        check(all(f in features for f in go['enable']) and all(k in keys for k in go['save_parallel']),
              f'{message}: every name is the manifest\'s, as the kit checks')
        check((results / 'sitting_go_reasons.json').exists() and not (results / 'sitting_go.json.part').exists(),
              f'{message}: the reasons are written beside the go, and no partial file is left')
        count += 1
        return done, results

    def refuse(log, message, **kw):
        nonlocal count
        done, go, results = world.run(log, **kw)
        check(done.returncode != 0 and go is None, f'{message}: refused and no go written (exit {done.returncode}, go {go})')
        count += 1

    base_enable = ['piece_research', 'piece_projects', 'save_split']
    done, results = expect(base_log(), base_enable, ['country'], 'the base log')
    reasons = json.loads((results / 'sitting_go_reasons.json').read_text(encoding='utf-8'))
    check('another country' in ' '.join(reasons['pieces']['piece_diplomacy']['why']), 'the reasons name diplomacy\'s cross-write')
    check('0 windows' in ' '.join(reasons['pieces']['piece_detection']['why']), 'the reasons name detection\'s missing window')
    check('no candidate' in ' '.join(reasons['pieces']['ships_monthly']['why']), 'the reasons say the watch has no ships_monthly candidate')
    check('random_state' in ' '.join(reasons['save_sections']['date']['why']), 'a save section that draws from the generator stays serial')
    check(not reasons['save_sections']['fleet']['parallel'], 'a save section whose window never ran stays serial')
    check(reasons['inputs']['log_sha256'] and reasons['inputs']['summary_sha256'], 'the reasons hash the inputs')

    # The run as a whole.
    expect(base_log(dropped=3), [], [], 'dropped trips')
    expect(base_log(protect_failures=1), [], [], 'protection failures')
    expect(Log().start().trip('projects', 'global', glob='random_state').section('country'), [], [], 'no totals line')
    unfenced = base_log()
    unfenced.lines[0]['heap'] = False
    expect(unfenced, [], [], 'no heap fence')
    expect(unfenced, base_enable, ['country'], 'no heap fence, accepted by the tester', args=['--allow-unfenced'])
    truncated = base_log().text() + '{"type":"trip","key":99,"cand'
    expect(truncated, base_enable, ['country'], 'a last line cut short when the game closed')
    noted, _ = expect(base_log(unknown_callers=4, nested=2), base_enable, ['country'], 'unknown callers and nested calls')
    check('not watched' in noted.stdout, 'unknown callers and nested calls are noted for the tester')
    # Holes in the fence: named ones up to the cap are accepted and noted; an unnamed one or too many refuse.
    holes = base_log(unfenced_regions=2)
    holes.unfenced(2)
    noted, _ = expect(holes, base_enable, ['country'], 'two regions the system would not protect, both named')
    check(noted.stdout.count('not fenced') == 2, 'each hole in the fence is noted for the tester with its size')
    expect(holes, [], [], 'two named holes beyond the tester\'s cap of one', args=['--max-unfenced', '1'])
    unnamed = base_log(unfenced_regions=3)
    unnamed.unfenced(2)
    expect(unnamed, [], [], 'a totals line that counts a hole the log does not name')
    owned = base_log()
    owned.lines.insert(1, dict(type='trip', key=502, candidate='research', access='write', target='owned', offset='0x0',
                               code='0x8f9600', thread='watched', subject_country=3, address='0x1', stack=[]))
    expect(owned, base_enable, ['country'], 'writes into owned memory (its lists\' objects, its thread\'s scratch) do not count')

    # One candidate at a time.
    log = base_log()
    log.trip('research', 'country', thread='other')
    expect(log, ['piece_projects', 'save_split'], ['country'], 'research touched by another thread in its windows')
    log = base_log()
    log.lines.insert(1, dict(type='trip', key=500, candidate='research', access='write', target='global', **{'global': 'scratch_message'},
                             offset='0x10', code='0x8f9500', thread='watched', subject_country=3, address='0x1', stack=[]))
    expect(log, ['piece_projects', 'save_split'], ['country'], 'research writes the scratch message')
    log = base_log()
    log.lines.insert(1, dict(type='trip', key=501, candidate='projects', access='write', target='heap', offset='0x0',
                             code='0x8e3300', thread='watched', subject_country=3, address='0x1', stack=[]))
    expect(log, ['piece_research', 'save_split'], ['country'], 'projects writes the heap beside the generator')
    expect(Log().start().totals(windows=dict(research=0, projects=120, diplomacy=0, detection=0)).section('country'),
           ['piece_projects', 'save_split'], ['country'], 'research with no window')
    expect(base_log(), ['save_split'], ['country'], 'too few windows for the tester', args=['--min-windows', '121'])
    old = Log().start().totals(windows=False).section('country')
    expect(old, ['save_split'], ['country'], 'a log from a build before window counts')
    two = base_log()
    two.lines += Log().start().trip('research', 'country').totals().section('country').lines
    expect(two, ['piece_projects', 'save_split'], ['country'], 'a second run that finds research dirty')
    two = Log().start().trip('research', 'country').totals().section('country')
    two.lines += base_log().lines
    expect(two, ['piece_projects', 'save_split'], ['country'], 'a first run that finds research dirty')
    two = Log().start().trip('save', 'heap', section='country').totals().section('country')
    two.lines += base_log().lines
    expect(two, ['piece_research', 'piece_projects'], [], 'a first run that finds the country section dirty')
    two = base_log()
    two.lines += Log().start(heap=False).totals().lines
    expect(two, [], [], 'a second run without the heap fence')
    expect(Log().start(save=False).totals(), ['piece_research', 'piece_projects', 'piece_diplomacy', 'piece_detection'], [],
           'no save watch: every piece clean, no section, no save_split')
    cut = Log().start().trip('save', 'own', section='country').totals()
    expect(cut, ['piece_research', 'piece_projects', 'piece_diplomacy', 'piece_detection'], [],
           'a section that wrote only its own blocks but whose window never closed (no save_section line)')
    side = Log().start().trip('save', 'country', thread='other', section='country').totals().section('country')
    expect(side, ['piece_research', 'piece_projects', 'piece_diplomacy', 'piece_detection'], [], 'a section touched by another thread')
    future = Log().start(candidates=PIECES + ['ships_monthly']).totals(windows=dict(research=1, projects=1, diplomacy=1, detection=1, ships_monthly=31))
    expect(future, ['piece_research', 'piece_projects', 'piece_diplomacy', 'piece_detection', 'ships_monthly'], [],
           'a watch with a ships_monthly candidate, clean')
    expect(base_log(), base_enable, ['country'], 'no analyser summary: the log alone', summary=False)

    # Refusals.
    def flip(summaries):
        summaries[0]['candidates']['diplomacy'].update(verdict='clean', accesses=0, shared=[])
    refuse(base_log(), 'a summary that says diplomacy is clean when the log does not', summary_change=flip)
    refuse(base_log(), 'a summary of another log (one run more)', summary_change=lambda s: s.append(copy.deepcopy(s[0])))
    refuse(base_log(), 'a summary from an analyser before window counts',
           summary_change=lambda s: [c.pop('windows') for c in s[0]['candidates'].values()])
    trimmed = copy.deepcopy(manifest)
    del trimmed['features']['piece_research']
    refuse(base_log(), 'a manifest without piece_research', manifest=trimmed)
    refuse('{"type":"trip","key":0}\n', 'a log with no start line', summary=False)
    done, go, results = world.run(base_log(), args=['--print-only'])
    check(done.returncode == 0 and go is None and not (results / 'sitting_go_reasons.json').exists() and '"enable"' in done.stdout,
          '--print-only prints the go and writes nothing')
    return count + 1


# One change each to tools/sitting_go.py; the cases must fail on every one.
MUTATIONS = [
    ("PIECE_CLEAN = {'clean', 'clean apart from the random generator'}", "PIECE_CLEAN = {'clean', 'clean apart from the random generator', 'touches shared state'}"),
    ("    if candidate['verdict'] != 'clean':", "    if candidate['verdict'] not in PIECE_CLEAN:"),
    ("    if windows < min_windows:\n        return f'{windows} windows (at least {min_windows} needed)'\n    if candidate['verdict'] not in",
     "    if windows < 0:\n        return f'{windows} windows (at least {min_windows} needed)'\n    if candidate['verdict'] not in"),
    ("    if candidate['other_threads']:\n        return f'{candidate[\"other_threads\"]} accesses by another thread during its windows'\n    return None\n\n\ndef judge_section",
     "    return None\n\n\ndef judge_section"),
    ("    if totals.get('dropped'):", "    if False:"),
    ("    if totals.get('protect_failures'):", "    if False:"),
    ("    if holes > named:", "    if False:"),
    ("    elif holes > max_unfenced:", "    elif False:"),
    ("    if not start.get('heap') and not allow_unfenced:", "    if False:"),
    ("        return ['no totals line: the game closed before the first one, so every count is a lower bound']", "        return []"),
    ("    if save_parallel:\n        enable.append(SAVE_FEATURE)", "    if False:\n        enable.append(SAVE_FEATURE)"),
    ("            differ = [f for f in COMPARED if f in other and candidate.get(f) != other.get(f)]", "            differ = []"),
    ("    if len(runs) != len(summaries):", "    if False:"),
    ("    if windows is None:\n        return 'no window count", "    if windows is None:\n        windows = 10 ** 9\n    if False:\n        return 'no window count"),
    ("    if unknown:\n        raise ValueError", "    if False:\n        raise ValueError"),
    ("                pieces[feature] += [f'run {number}: {why}'] if why else []", "                pieces[feature] = [f'run {number}: {why}'] if why else []"),
    ("                sections[key] += [f'run {number}: {why}'] if why else []", "                sections[key] = [f'run {number}: {why}'] if why else []"),
    ("    temporary.replace(args.results / 'sitting_go.json')", "    temporary.replace(args.results / 'sitting_go.json.tmp')"),
    ("        why = (blocking or sections[key]) if sections_seen[key]", "        why = sections[key] if sections_seen[key]"),
    ("            why = blocking or pieces[feature]", "            why = pieces[feature]"),
    ("    if windows < 1:\n        return 'no window: its save_section line is missing'", "    if False:\n        return 'no window: its save_section line is missing'"),
]


def mutation_pass(scratch):
    source = (ROOT / 'tools' / 'sitting_go.py').read_text(encoding='utf-8')
    caught = 0
    for number, (old, new) in enumerate(MUTATIONS, 1):
        check(source.count(old) == 1, f'mutation {number} applies to the current source: {old[:60]!r}')
        folder = scratch / f'mutant_{number}'
        folder.mkdir()
        for name in ('analyze_write_watch.py', 'binary_query.py'):
            shutil.copy(ROOT / 'tools' / name, folder / name)
        (folder / 'sitting_go.py').write_text(source.replace(old, new), encoding='utf-8')
        run = subprocess.run([sys.executable, __file__, '--tool', str(folder / 'sitting_go.py')], capture_output=True, text=True, creationflags=NO_WINDOW)
        if run.returncode != 0:
            caught += 1
        else:
            print(f'mutation {number} NOT caught: {new[:80]!r}')
    check(caught == len(MUTATIONS), f'{caught} of {len(MUTATIONS)} mutations caught')
    return caught


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--tool', type=Path, default=ROOT / 'tools' / 'sitting_go.py')
    parser.add_argument('--mutations', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='smt_sitting_go_') as scratch:
        count = cases(World(args.tool, Path(scratch)))
        print(f'sitting go: {count} cases passed')
        if args.mutations:
            print(f'sitting go: {mutation_pass(Path(scratch))} of {len(MUTATIONS)} source mutations caught')


if __name__ == '__main__':
    main()
