"""The stutter recorder and its analysis.

    python tests/test_stutter_tools.py [<build folder holding smt_sample.exe>]

- tools/stutter_markers.py on a synthetic recording: a routine that runs only around the markers ranks first with a
  lift above 1; overlapping windows count a sample once in the totals; a piece with no start is skipped; PowerShell's
  one-piece JSON shape is read.
- With a build folder: tools/stutter_record.ps1 for 12 s against a stand-in process (a copy of powershell.exe running a
  busy loop), hidden, with two automatic markers. The recording folder must hold the samples, both markers and each
  piece's start on the markers' clock. No window opens and the game is never involved.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import stutter_markers  # noqa: E402

NO_WINDOW = 0x08000000
BASE = 0x140000000


def fail(message):
    print(f'FAIL: {message}')
    sys.exit(1)


def check(ok, message):
    if not ok:
        fail(message)


def synthetic():
    with tempfile.TemporaryDirectory() as d:
        folder = Path(d)
        start = 1_000_000
        lines = [json.dumps(dict(type='module', name='stellaris.exe', base=BASE, size=0x4000000)),
                 json.dumps(dict(type='thread', tid=7, name='main')), json.dumps(dict(type='thread', tid=9, name='worker'))]
        markers = [start + 20_000, start + 20_500, start + 40_000]  # the first two overlap
        hot, cold, root = BASE + 0x5000, BASE + 0x9000, BASE + 0x1000
        for ms in range(0, 60_000, 10):
            tick = start + ms
            near = any(m - 1000 <= tick <= m + 1000 for m in markers)
            leaf = hot if near and ms % 20 == 0 else cold
            lines.append(json.dumps(dict(type='sample', ms=ms, tid=7, cycles_since_previous=1_000_000, stack=[leaf, root])))
            if ms % 50 == 0:
                lines.append(json.dumps(dict(type='sample', ms=ms, tid=9, cycles_since_previous=100_000, stack=[cold])))
        lines.append(json.dumps(dict(type='end', elapsed_ms=60_000, samples=len(lines), failures=0)))
        (folder / 'samples_00.jsonl').write_text('\n'.join(lines) + '\n', encoding='utf-8')
        (folder / 'samples_01.jsonl').write_text(lines[0] + '\n', encoding='utf-8')
        # PowerShell writes an array of one as an object; the second piece has no start (stopped early).
        recording = dict(schema_version=1, interval_ms=10,
                         pieces=[dict(file='samples_00.jsonl', start_tick=start), dict(file='samples_01.jsonl', start_tick=None)])
        (folder / 'recording.json').write_text(json.dumps(recording), encoding='utf-8')
        (folder / 'markers.txt').write_text('# tick_ms\tlocal_time\n' + ''.join(f'{m}\tx\n' for m in markers), encoding='utf-8')
        report = stutter_markers.analyse(folder)
        check(report['main_thread'] == 7, 'the main thread is the busiest')
        check(report['markers'] == 3 and len(report['windows']) == 3, 'three markers, three windows')
        check(report['samples'] == 6000, 'the main thread\'s samples, the empty piece skipped')
        check(all(w['samples'] == 201 for w in report['windows']), 'each window holds its 2 s of samples')
        # The two overlapping windows (19.0-21.0 s and 19.5-21.5 s) cover 251 samples, the third 201: 452 in all.
        check(abs(report['hitch_mcycles'] - 452.0) < 1e-6, f'overlapping windows count a sample once: {report["hitch_mcycles"]}')
        first = report['ranked'][0]
        check(first['function'].endswith(hex(0x5000)) and first['lift'] and first['lift'] > 2,
              f'the routine running only in the hitches ranks first: {first}')
        top_two = {r['function'][-6:] for r in report['exclusive_in_hitches'][:2]}
        check(top_two == {hex(0x5000), hex(0x9000)}, f'the windows\' leaves are the hot and the cold routine: {top_two}')
        # One piece written as an object.
        recording['pieces'] = recording['pieces'][0]
        (folder / 'recording.json').write_text(json.dumps(recording), encoding='utf-8')
        check(stutter_markers.analyse(folder)['samples'] == 6000, 'a one-piece recording written as an object')


def live(build):
    sampler = build / 'smt_sample.exe'
    if not sampler.exists():
        fail(f'{sampler} is missing')
    with tempfile.TemporaryDirectory() as d:
        work = Path(d)
        stand_in = work / 'smt_stand_in_game.exe'
        shutil.copy(Path(os.environ['WINDIR']) / 'System32' / 'WindowsPowerShell' / 'v1.0' / 'powershell.exe', stand_in)
        busy = subprocess.Popen([str(stand_in), '-NoProfile', '-Command',
                                 '$e=[DateTime]::Now.AddSeconds(25); $x=0; while([DateTime]::Now -lt $e){ $x++ }'],
                                creationflags=NO_WINDOW, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            time.sleep(2)
            out = work / 'recordings'
            run = subprocess.run(['powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File',
                                  str(ROOT / 'tools' / 'stutter_record.ps1'), '-ProcessName', 'smt_stand_in_game',
                                  '-Seconds', '12', '-IntervalMs', '10', '-NoHotkeys', '-TestMarkersMs', '4000,8000',
                                  '-Sampler', str(sampler), '-OutputRoot', str(out), '-WaitForGameSeconds', '10'],
                                 capture_output=True, text=True, creationflags=NO_WINDOW, timeout=120)
        finally:
            busy.kill()
        check(run.returncode == 0 and 'Done: 2 hitches marked' in run.stdout, f'the recorder finishes: {run.stdout} {run.stderr}')
        folders = list(out.iterdir())
        check(len(folders) == 1, 'one recording folder')
        rec = folders[0]
        recording = json.loads((rec / 'recording.json').read_text(encoding='utf-8-sig'))
        pieces = recording['pieces'] if isinstance(recording['pieces'], list) else [recording['pieces']]
        check(recording['hitches'] == 2 and recording['stopped'] == 'time up', 'two hitches, stopped on time')
        piece = pieces[0]
        check(piece['start_tick'] and piece['launched_tick'] <= piece['start_tick'] <= piece['exited_tick'],
              'the piece\'s start lies between its launch and its exit, on the markers\' clock')
        report = stutter_markers.analyse(rec)
        check(report['markers'] == 2 and all(w['samples'] > 50 for w in report['windows']),
              'both markers fall inside the samples')
        return report


def main():
    synthetic()
    message = 'stutter tools: the analysis ranks the routine running only in the hitches first, counts overlapping windows once'
    if len(sys.argv) > 1:
        report = live(Path(sys.argv[1]))
        message += (f'; the recorder ran 12 s against a stand-in process, hidden: {report["samples"]} main-thread samples, '
                    f'2 markers inside them')
    print(message)


if __name__ == '__main__':
    main()
