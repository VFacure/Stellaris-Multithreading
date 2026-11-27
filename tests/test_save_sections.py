"""The save sections' discovery (tools/save_sections.py) and the save watch's verdicts (tools/analyze_write_watch.py).

    python tests/test_save_sections.py [--exe <stellaris.exe>]

- The manifest's `save_sections` matches the instructions of the installed 4.6.0 executable, and each kind of wrong
  manifest is caught: a changed run byte, a wrong length, a wrong op, a missing or extra section, a renamed key, a
  `parallel` that is not true or false, a wrong clone size, a wrong writer hash. (Skipped without the executable.)
- The verdicts: from a model log, a save section that wrote only its output is listed for the split, one that wrote
  the heap or a watched global is not, a section whose window never ran is not listed (no save, no evidence), and a
  log without the save watch lists nothing.
"""
import argparse
import copy
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
MANIFEST = ROOT / 'research' / 'builds' / '4_6_0_6b23d65a' / 'manifest.json'


def check(ok, message):
    if not ok:
        raise SystemExit(f'FAIL: {message}')


def discovery(exe):
    import save_sections
    from binary_query import Binary
    manifest = json.loads(MANIFEST.read_text(encoding='utf-8'))
    binary = Binary(exe, expected_sha256=manifest['executable']['sha256'])
    facts, problems = save_sections.derive(binary)
    check(not problems and not save_sections.check_layout(manifest), f'discovery: the instructions give no problem ({problems})')
    held = manifest['save_sections']
    check(not save_sections.compare(facts, held), 'discovery: the manifest matches the instructions')
    check(len(facts['sections']) == 71 and all(s['original'].startswith('488bd7') for s in facts['sections']),
          'discovery: 71 sections, each passing the writer by `mov rdx, rdi`')

    def mutated(change):
        m = copy.deepcopy(held)
        change(m)
        return save_sections.compare(facts, m)
    mutations = dict(
        run_byte=lambda m: m['sections'][5].update(original=m['sections'][5]['original'][:-2] + '09'),
        length=lambda m: m['sections'][7].update(length=m['sections'][7]['length'] + 1),
        op=lambda m: m['sections'][9]['ops'][1].update(displacement=m['sections'][9]['ops'][1]['displacement'] + 8),
        missing=lambda m: m['sections'].pop(),
        extra=lambda m: m['sections'].append(copy.deepcopy(m['sections'][0])),
        key=lambda m: m['sections'][3].update(key='not_a_section'),
        parallel=lambda m: m['sections'][4].update(parallel='yes'),
        clone=lambda m: m.update(file_clone_size='0x98'),
        writer=lambda m: m['writer'].update(sha256='0' * 64),
    )
    for name, change in mutations.items():
        check(mutated(change), f'discovery: the mutation `{name}` is caught')
    return len(mutations)


def verdicts():
    sections = [dict(key=k, site=hex(0x2e1000 + i * 0x10)) for i, k in enumerate(('species_db', 'country', 'ships', 'fleet', 'leaders'))]
    manifest = dict(executable=dict(sha256='0' * 64), save_sections=dict(sections=sections))

    def line(**record):
        return json.dumps(record)
    start = line(type='start', reads=False, heap=True, save=True, country_size=15432, candidates=['research'],
                 globals=['random_state', 'random_last', 'scratch_message'])
    trip = lambda key, section, target, **extra: line(type='trip', key=key, candidate='save', access='write', target=target, offset='0x0',
                                                       code='0x1d6a4a0', thread='watched', subject_country=0, address='0x1000',
                                                       stack=[], section=section, site=sections[[s['key'] for s in sections].index(section)]['site'],
                                                       **extra)
    watched = lambda section: line(type='save_section', section=section, site='0x0')
    log = [start,
           trip(1, 'ships', 'heap'),
           trip(2, 'fleet', 'global', **{'global': 'random_state'}),
           line(type='trip', key=3, candidate='research', access='write', target='global', offset='0x0', code='0x1', thread='watched',
                subject_country=4, address='0x1', stack=[], **{'global': 'random_state'}),
           watched('species_db'), watched('country'), watched('ships'), watched('fleet')]   # leaders never watched
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        (folder / 'manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
        (folder / 'log.jsonl').write_text('\n'.join(log) + '\n', encoding='utf-8')
        no_save = start.replace('"save": true', '"save": false')
        (folder / 'plain.jsonl').write_text(no_save + '\n', encoding='utf-8')
        results = {}
        for name in ('log', 'plain'):
            out = folder / f'{name}.summary.json'
            run = subprocess.run([sys.executable, str(ROOT / 'tools' / 'analyze_write_watch.py'), str(folder / f'{name}.jsonl'),
                                  '--manifest', str(folder / 'manifest.json'), '--exe', str(folder / 'no_such.exe'), '--output', str(out)],
                                 capture_output=True, text=True)
            check(run.returncode == 0, f'verdicts: the analyser runs ({run.stderr[-800:]})')
            results[name] = json.loads(out.read_text(encoding='utf-8'))[0]
    summary = results['log']
    listed = [s['section'] for s in summary['save_parallel']]
    check(listed == ['species_db', 'country'], f'verdicts: only the watched sections that wrote nothing else are listed ({listed})')
    check(summary['candidates']['save:ships']['verdict'] == 'touches shared state', 'verdicts: a heap write is shared state')
    check(summary['candidates']['save:fleet']['verdict'] != 'clean' and 'fleet' not in listed,
          'verdicts: a random generator draw is not clean for the save (no stream covers it)')
    check(summary['save_unwatched'] == ['leaders'] and 'save:leaders' not in summary['candidates'],
          'verdicts: a section whose window never ran is not called clean')
    check(summary['candidates']['research']['verdict'] == 'clean apart from the random generator', 'verdicts: country candidates are unchanged')
    check('save_parallel' not in results['plain'], 'verdicts: a log without the save watch lists no section')
    return len(listed)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    args = parser.parse_args()
    caught = discovery(args.exe) if Path(args.exe).exists() else None
    listed = verdicts()
    print(f'test_save_sections: discovery {"skipped, no executable" if caught is None else f"matches, {caught} of {caught} mutations caught"}; '
          f'verdicts list {listed} clean watched sections and refuse the heap, the random generator and the unwatched')


if __name__ == '__main__':
    main()
