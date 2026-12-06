"""Dry run of the one-sitting kit (tools/owner_sitting.ps1) against a stand-in game, a stand-in injector and
fake game, documents and save folders. Never starts Stellaris and never injects into anything.

    python tests/test_owner_sitting.py <build folder>

The build folder holds owner_sitting_fake_game.exe and smt_sample.exe (tools/build.ps1). Each case runs the kit for
real in PowerShell: it waits for the stand-in game, reads its date from the process, warms up, injects through the
stand-in, times the game days, samples the process, restores the files and checks them by hash.

- The full sitting: the diagnostic first (the watch on all four candidates and the save, with the heap fence, an earlier change,
  an earlier change; the tester saves once at its end), then the pause for the go, then the modded session on the release
  defaults plus the go's features, with the go's save sections beside the DLL for its length only, then the vanilla
  one, which injects nothing; every profile covers exactly the days asked, timed by the wall clock and by the game loop's
  own CPU time per day; the game's own changes
  to the settings and the save folder (a new autosave, a deleted one, a rewritten settings file) are undone and
  verified; the diagnostic's log lines are collected; the backups are deleted only after the restore is verified.
- A refused injection fails that step only; the game is closed and the files are restored all the same.
- A game day that never ends stops the diagnostic under the one-minute rule, as a finding.
- The fallback: session C alone with -WithoutHeap injects the four candidates and the save without the heap fence.
- The save watch's re-run: session C alone with -SaveOnly watches the save alone, and keeps the DLL's save_watch line.
- No go from the tester in time: the modded session runs on the release defaults alone, and nothing is put beside the DLL.
- A go that names an unknown feature is refused the same way.
- The go made in the pause by tools/sitting_go.py from the kit's own analysis is taken, and the modded session injects it.
- A game executable of the wrong build is refused before anything is touched.
- A dry run refuses the real Stellaris executable.
"""
import ctypes
import contextlib
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

import pefile

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)

ROOT = Path(__file__).resolve().parents[1]
KIT = ROOT / 'tools' / 'owner_sitting.ps1'
FAKE_INJECT = ROOT / 'tests' / 'owner_sitting_fake_inject.ps1'
REAL_GAME = Path(r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
SETTINGS = ('settings.txt', 'pdx_settings.txt', 'continue_game.json')


def child_env(**extra):
    """The environment for a Windows PowerShell child. PSModulePath is left out: started from pwsh 7, it names pwsh 7's
    modules, and Windows PowerShell then autoloads no cmdlet. The child builds its own from its defaults. SMT_NO_CONSOLE
    keeps the real loader's start-up console closed in the stand-in game (the report file is still written), run by the
    suite or alone."""
    environment = {k: v for k, v in os.environ.items() if k.upper() != 'PSMODULEPATH'}
    environment['SMT_NO_CONSOLE'] = '1'
    environment.update(extra)
    return environment


# The worlds live in the build folder, inside the project, which the machine's Windows Defender exclusion covers: in the
# system temporary folder Defender quarantines the loader (winmm.dll) as soon as step P copies it there.
WORLDS = None


@contextlib.contextmanager
def world_folder():
    """A world folder, removed afterwards. The stand-in game's file stays locked for a moment after it exits, so the
    removal is retried; a world that will not go fails the test rather than pile up."""
    base = tempfile.mkdtemp(dir=WORLDS)
    try:
        yield base
    finally:
        stop_stand_ins(base)
        for _ in range(100):
            shutil.rmtree(base, ignore_errors=True)
            if not os.path.exists(base):
                break
            time.sleep(0.1)
        else:
            raise SystemExit(f'FAIL: the world {base} could not be removed')


def check(ok, message):
    if not ok:
        raise SystemExit(f'FAIL: {message}')


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def tree(folder):
    return {str(p.relative_to(folder)): sha(p) for p in sorted(Path(folder).rglob('*')) if p.is_file()}


class World:
    """A fake game folder (the stand-in as stellaris.exe), documents, a campaign's save folder and a build folder."""

    def __init__(self, base, build):
        self.base = Path(base)
        self.game = self.base / 'game'
        self.docs = self.base / 'docs'
        self.saves = self.docs / 'save games' / 'campaign_123'
        self.build = self.base / 'build'
        for folder in (self.game, self.docs / 'logs', self.saves, self.build):
            folder.mkdir(parents=True)
        self.exe = self.game / 'stellaris.exe'
        shutil.copy(build / 'owner_sitting_fake_game.exe', self.exe)
        (self.game / 'steam_api64.dll').write_bytes(b'not really')
        shutil.copy(build / 'smt_sample.exe', self.build / 'smt_sample.exe')
        (self.build / 'stellaris_mt.dll').write_bytes(b'stand-in dll')
        for name in SETTINGS:
            (self.docs / name).write_text(f'{name} as the player left it', encoding='utf-8')
        (self.docs / 'logs' / 'error.log').write_text('a game log', encoding='utf-8')
        self.save = self.saves / '2245.01.01.sav'
        self.save.write_bytes(os.urandom(4096))
        (self.saves / 'autosave_old.sav').write_bytes(os.urandom(1024))
        (self.saves / 'ironman.sav').write_bytes(os.urandom(512))
        self.control = self.base / 'control.txt'
        self.inject_log = self.base / 'inject.jsonl'
        self.out = self.base / 'out'
        self.thread_file = self.base / 'main_thread.txt'
        pe = pefile.PE(str(self.exe))
        exports = {e.name: e.address for e in pe.DIRECTORY_ENTRY_EXPORT.symbols}
        pe.close()  # pefile maps the file; left open, the stand-in cannot be deleted with its world
        self.clock_rva = hex(exports[b'smt_fake_game_state'])
        self.docs_before = {name: sha(self.docs / name) for name in SETTINGS}
        self.saves_before = tree(self.saves)
        self.game_before = tree(self.game)

    def run(self, *extra, env=None, expected=None):
        args = ['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(KIT),
                '-Save', str(self.save), '-BuildDirectory', str(self.build), '-GameExe', str(self.exe),
                '-Documents', str(self.docs), '-DryRun', '-ControlFile', str(self.control), '-Injector', str(FAKE_INJECT),
                '-ExpectedSha256', expected or sha(self.exe), '-ClockRva', self.clock_rva, '-ClockOffset', '0xc0',
                '-WarmupDays', '2', '-ProfileDays', '12', '-DiagnosticDays', '6', '-SampleSeconds', '1',
                '-SampleIntervalMs', '20', '-FakeDayMs', '25', '-StallSeconds', '2', '-WaitSeconds', '20',
                '-OutputDirectory', str(self.out), *extra]
        environment = child_env(SMT_FAKE_INJECT_LOG=str(self.inject_log), SMT_FAKE_SAVE_DIR=str(self.saves),
                                SMT_FAKE_SETTINGS=str(self.docs / 'settings.txt'), SMT_FAKE_THREAD_FILE=str(self.thread_file))
        environment.update(env or {})
        result = subprocess.run(args, capture_output=True, text=True, env=environment, timeout=600, creationflags=NO_WINDOW)
        summary_path = self.out / 'summary.json'
        summary = json.loads(summary_path.read_text(encoding='utf-8-sig')) if summary_path.exists() else None
        return result, summary

    def player_files(self, build):
        """Step P's three files: the real loader, the loader test's stand-in extension as stellaris_mt.dll, the build's INI."""
        folder = self.base / 'player'
        folder.mkdir()
        shutil.copy(build / 'winmm.dll', folder / 'winmm.dll')
        shutil.copy(build / 'loader_fake_extension.dll', folder / 'stellaris_mt.dll')
        shutil.copy(build / 'stellaris_mt.ini', folder / 'stellaris_mt.ini')
        return folder

    def log_events(self):
        return [json.loads(line) for line in (self.out / 'sitting_log.jsonl').read_text(encoding='utf-8-sig').splitlines()]

    def injections(self):
        if not self.inject_log.exists():
            return []
        return [json.loads(line) for line in self.inject_log.read_text(encoding='utf-8-sig').splitlines() if line.strip()]

    def restored(self):
        return ({name: sha(self.docs / name) for name in SETTINGS} == self.docs_before and tree(self.saves) == self.saves_before
                and tree(self.game) == self.game_before)


def stop_stand_ins(base):
    """Ends any stand-in game left under `base` (only those), so a failed case cannot leave one running."""
    subprocess.run(['powershell', '-NoProfile', '-Command',
                    f"Get-Process -Name stellaris -ErrorAction SilentlyContinue | Where-Object {{ $_.Path -like '{base}*' }} | Stop-Process -Force"],
                   capture_output=True, env=child_env(), creationflags=NO_WINDOW)


def no_stand_in_left(world):
    out = subprocess.run(['powershell', '-NoProfile', '-Command',
                          f"@(Get-Process -Name stellaris -ErrorAction SilentlyContinue | Where-Object {{ $_.Path -eq '{world.exe}' }}).Count"],
                         capture_output=True, text=True, env=child_env(), creationflags=NO_WINDOW)
    return out.stdout.strip() == '0'


def full_sitting(build):
    with world_folder() as base:
        world = World(base, build)
        world.out.mkdir()
        (world.out / 'sitting_go.json').write_text(json.dumps(dict(enable=['save_split'], save_parallel=['country', 'ships'])),
                                                encoding='utf-8')
        list_file = world.build / 'stellaris_mt_save_parallel.ini'
        result, summary = world.run()
        check(result.returncode == 0 and summary and summary['status'] == 'passed',
              f'full sitting: the kit passes ({result.returncode}): {result.stderr[-2000:]} {summary and summary["steps"]}')
        steps = summary['steps']
        check(list(steps) == ['C', 'B', 'A'] and all(s['status'] == 'passed' for s in steps.values()), 'full sitting: three passed steps, C first')
        check(summary['sitting_go']['status'] == 'accepted' and summary['sitting_go']['enable'] == ['save_split'],
              f'full sitting: the tester\'s go is read ({summary["sitting_go"]})')
        check(steps['C']['save'] and steps['C']['save']['file'] == 'manual_save.sav', 'full sitting: the tester saves once in the diagnostic')
        check(not list_file.exists(), 'full sitting: the save sections list beside the DLL is gone afterwards')
        log_events = [json.loads(line) for line in (world.out / 'sitting_log.jsonl').read_text(encoding='utf-8-sig').splitlines()]
        order = [e['event'] for e in log_events if e['event'] in ('run', 'sitting go', 'save')]
        check(order == ['save', 'run', 'sitting go', 'run', 'run'], f'full sitting: C, its save, the go, then B and A ({order})')
        # The stand-in's 25 ms day can step twice between two 20 ms reads, so a window may end one day late; the real
        # game's day is far longer than a read. The timing divides by the days that really passed.
        check(all(steps[s]['run']['days'] in (n, n + 1) for s, n in (('A', 12), ('B', 12), ('C', 6))),
              'full sitting: each step covers the game days asked')
        check(steps['A']['stats']['days'] in (steps['A']['run']['days'] - 1, steps['A']['run']['days'] - 2) and steps['A']['stats']['mean_seconds_per_day'] > 0,
              'full sitting: day timing per step, over the days that passed')
        check(steps['A']['sampler']['exit_code'] == 0 and steps['B']['sampler']['exit_code'] == 0, 'full sitting: the sampler captured')
        check(summary['comparison'] and summary['comparison']['speedup'] > 0, 'full sitting: vanilla against modded seconds per day')
        # an earlier change: the main thread's CPU time per game day, beside the wall time. The stand-in's game loop spins while it runs,
        # and its worker spins a quarter of the time, so the measure must find the loop's thread and see it busy.
        # One line per start of the stand-in, in the steps' order.
        main_threads = dict(zip('CBA', (int(line) for line in world.thread_file.read_text(encoding='ascii').split())))
        for s in 'ABC':
            cpu = steps[s]['cpu']
            check(cpu and cpu['main_thread_id'] == main_threads[s] and cpu['threads'] >= 2 and cpu['days'] == steps[s]['stats']['days'],
                  f'full sitting: step {s} finds the game loop thread over the timed days ({cpu})')
            check(0.5 < cpu['main_thread_busy_share'] <= 1.1 and cpu['main_thread_cycles_per_day'] > 0 and cpu['cycles_per_cpu_second'] > 1e8,
                  f'full sitting: step {s} sees the game loop busy ({cpu})')
            wall = steps[s]['stats']['mean_seconds_per_day']
            check(0.5 * wall < cpu['main_thread_cpu_seconds_per_day'] <= 1.1 * wall and cpu['main_thread_median_cpu_seconds_per_day'] > 0,
                  f'full sitting: step {s} main-thread CPU per day tracks the wall time of a busy loop ({cpu}, {wall})')
            check(cpu['process_cycles_per_day'] > cpu['main_thread_cycles_per_day'] and
                  cpu['process_cpu_seconds_per_day'] > cpu['main_thread_median_cpu_seconds_per_day'] * 0.5,
                  f'full sitting: step {s} the process total includes the worker ({cpu})')
            check('readings' not in steps[s]['run'], f'full sitting: step {s} keeps no raw thread readings in its result')
        comparison = summary['comparison']
        check(comparison['main_thread_cpu_speedup'] and comparison['main_thread_cpu_speedup'] > 0 and comparison['main_thread_cycles_speedup'] > 0,
              f'full sitting: vanilla against modded main-thread CPU per day ({comparison})')
        injected = world.injections()
        check(steps['A']['injection'] is None and len(injected) == 2, 'full sitting: the vanilla session injects nothing, the others once each')
        check(injected[1]['mask'] == 'defaults+save_split' and injected[1]['chunk'] == '0' and not injected[1]['watch'],
              'full sitting: the modded session injects the release defaults and the go\'s features')
        check(injected[0]['mask'] == '0,1' and injected[0]['watch'] == 'research,projects,diplomacy,detection,save,heap',
              'full sitting: the diagnostic injects the watch alone, on all four candidates, the save and the heap in one run')
        check(all(Path(i['dll']) == world.build / 'stellaris_mt.dll' for i in injected), 'full sitting: the DLL is injected from the build folder')
        a3 = (world.out / 'step_C' / 'a3_combined.jsonl').read_text(encoding='utf-8-sig')
        check('"heap":true' in a3 and '"save":true' in a3 and '"candidates":["research","projects","diplomacy","detection"]' in a3,
              'full sitting: the diagnostic log is collected')
        for step in 'AB':
            samples = world.out / f'step_{step}' / f'samples_{step}.jsonl'
            check(samples.exists() and '"type":"module"' in samples.read_text(encoding='utf-8', errors='replace'),
                  f'full sitting: step {step} has a sampler capture of the game process')
            check((world.out / f'step_{step}' / 'game_logs' / 'error.log').exists(), f'full sitting: step {step} keeps the game logs')
        check(not (world.out / 'step_C' / 'samples_C.jsonl').exists(), 'full sitting: the diagnostic is not sampled')
        after = summary['after']
        check(world.restored() and after['settings_restored'] and after['save_folder_restored'],
              'full sitting: settings, saves and the game folder are back, byte for byte')
        check(set(after['removed']) == {'smt_sitting.sav', 'autosave_fake.sav', 'manual_save.sav'} and 'autosave_old.sav' in after['restored'],
              'full sitting: the play copy, the new autosave and the player\'s save are removed, the rotated autosave is restored')
        check(after['backup_deleted'] and not (world.out / 'backup').exists(), 'full sitting: the backup is deleted after a verified restore')
        check(after['game_sha256'] == summary['before']['game_sha256'] and not after['game_folder_changes'],
              'full sitting: the game executable and folder are unchanged')
        check(no_stand_in_left(world), 'full sitting: the game is closed at the end')
        check(set(summary['reports']) == {'profile_A', 'profile_B', 'a3'} and all(r['exit_code'] == 0 for r in summary['reports'].values()),
              f'full sitting: every report is made ({summary["reports"]})')
        log = [json.loads(line)['event'] for line in (world.out / 'sitting_log.jsonl').read_text(encoding='utf-8-sig').splitlines()]
        check(log[0] == 'start' and log.index('after') < log.index('finished') and log[-1] == 'tester' and log.count('injection') == 2, 'full sitting: the log tells the sitting')


def refused_injection(build):
    with world_folder() as base:
        world = World(base, build)
        result, summary = world.run('-Steps', 'B,A', env={'SMT_FAKE_INJECT_FAIL': '1'})
        check(result.returncode == 0 and summary['status'] == 'finished with failed steps', 'refused injection: the kit finishes')
        check(summary['steps']['B']['status'].startswith('failed') and not summary['steps']['B']['injection']['loaded'],
              'refused injection: the step fails')
        check(summary['steps']['A']['status'] == 'passed', 'refused injection: the next step runs')
        check(world.restored() and no_stand_in_left(world), 'refused injection: the files are restored and the game closed')


def stalled_day(build):
    with world_folder() as base:
        world = World(base, build)
        # The warm-up is the first run; the injection pauses it. In the second run the stand-in makes three slow days
        # (1.5 s each) and then no more: the first timed day passes, one or two more, and no day ends before the 6 the
        # diagnostic asks for. Counted from the start at the kit's 25 ms a day (8 days in all), a kit slowed by a busy PC
        # let the stall pass before it started reading, and no timed day came ("never unpaused") about 1 run in 3.
        result, summary = world.run('-Steps', 'C', env={'SMT_FAKE_STALL_AFTER': '2:3:1500'})
        step = summary['steps']['C']
        check(result.returncode == 0 and step['status'].startswith('stopped') and step['run']['ended'] == 'stalled'
              and 0 < step['run']['days'] < 6, f'stalled day: the one-minute rule stops the diagnostic as a finding ({step["status"]})')
        check((world.out / 'step_C' / 'a3_combined.jsonl').exists() and world.restored() and no_stand_in_left(world),
              'stalled day: the log is kept, the files restored and the game closed')


def without_heap(build):
    with world_folder() as base:
        world = World(base, build)
        result, summary = world.run('-Steps', 'C', '-WithoutHeap')
        injected = world.injections()
        check(result.returncode == 0 and summary['steps']['C']['status'] == 'passed' and len(injected) == 1
              and injected[0]['mask'] == '0,1' and injected[0]['watch'] == 'research,projects,diplomacy,detection,save',
              f'without heap: the fallback injects the four candidates and the save without the heap fence ({summary["steps"]["C"]["status"]})')
        a3 = (world.out / 'step_C' / 'a3_combined.jsonl').read_text(encoding='utf-8-sig')
        check('"heap":false' in a3 and world.restored() and no_stand_in_left(world),
              'without heap: the log shows no heap fence, the files are restored and the game closed')


def save_only(build):
    """The save watch's re-run: step C alone with -SaveOnly watches the save and nothing else, the tester saves once,
    and the DLL's save_watch line is kept with the step."""
    with world_folder() as base:
        world = World(base, build)
        result, summary = world.run('-Steps', 'C', '-SaveOnly')
        injected = world.injections()
        step = summary['steps']['C']
        check(result.returncode == 0 and step['status'] == 'passed' and len(injected) == 1 and injected[0]['mask'] == '0,1'
              and injected[0]['watch'] == 'save,heap', f'save only: step C injects the save watch with the heap fence alone ({step["status"]}, {injected})')
        check(step['save'] and step['save']['file'] == 'manual_save.sav', 'save only: the tester saves once')
        kept = world.out / 'step_C' / 'save_watch.jsonl'
        check(kept.exists() and '"type":"save_watch"' in kept.read_text(encoding='utf-8') and step['save_watch']['new_bytes'] > 0,
              'save only: the save watch line is kept with the step')
        a3 = (world.out / 'step_C' / 'a3_combined.jsonl').read_text(encoding='utf-8-sig')
        check('"candidates":[]' in a3 and '"save":true' in a3 and '"heap":true' in a3, 'save only: the diagnostic log has no country candidate')
        check(world.restored() and no_stand_in_left(world), 'save only: the files are restored and the game closed')


def no_go(build):
    for go, status in ((None, 'timed out'), (dict(enable=['no_such_feature'], save_parallel=[]), 'refused')):
        with world_folder() as base:
            world = World(base, build)
            if go:
                world.out.mkdir()
                (world.out / 'sitting_go.json').write_text(json.dumps(go), encoding='utf-8')
            result, summary = world.run('-Steps', 'C,B', '-SittingGoSeconds', '2')
            injected = world.injections()
            check(result.returncode == 0 and summary['sitting_go']['status'].startswith(status) and len(injected) == 2 and
                  injected[1]['mask'] == 'defaults' and not (world.build / 'stellaris_mt_save_parallel.ini').exists(),
                  f'no go ({status}): the modded session runs on the release defaults alone ({summary["sitting_go"]})')
            check(world.restored() and no_stand_in_left(world), f'no go ({status}): the files are restored and the game closed')


def sitting_go_in_the_pause(build):
    """The go as the sitting makes it (I9): the kit analyses step C and waits; tools/sitting_go.py
    reads the results folder and writes sitting_go.json; the kit takes it and the modded session injects exactly that."""
    with world_folder() as base:
        world = World(base, build)
        environment = dict(SMT_FAKE_A3_SECTIONS='country,ships')
        waiting = threading.Event()
        made = {}

        def the_star():
            summary = world.out / 'step_C' / 'a3_combined.jsonl.summary.json'
            deadline = time.monotonic() + 300
            while time.monotonic() < deadline and not waiting.is_set():
                log = world.out / 'sitting_log.jsonl'
                # The kit writes the analyser's summary, then logs nothing until the go: wait for both.
                if summary.exists() and log.exists() and 'wait for the go' in log.read_text(encoding='utf-8-sig', errors='replace'):
                    made['run'] = subprocess.run([sys.executable, str(ROOT / 'tools' / 'sitting_go.py'), str(world.out)],
                                                 capture_output=True, text=True, creationflags=NO_WINDOW)
                    return
                time.sleep(0.2)
        star = threading.Thread(target=the_star)
        star.start()
        try:
            result, summary = world.run('-Steps', 'C,B', '-SittingGoSeconds', '240', env=environment)
        finally:
            waiting.set()
            star.join()
        run = made.get('run')
        check(run is not None and run.returncode == 0, f'sitting go in the pause: sitting_go.py ran in the pause ({run and run.stdout + run.stderr})')
        go = json.loads((world.out / 'sitting_go.json').read_text(encoding='utf-8'))
        check(go == dict(enable=['save_split'], save_parallel=['country', 'ships']),
              f'sitting go in the pause: the two watched sections, which switch on the save split ({go})')
        check(result.returncode == 0 and summary['sitting_go']['status'] == 'accepted' and summary['steps']['B']['status'] == 'passed',
              f'sitting go in the pause: the kit accepts the go and the modded session passes ({summary["sitting_go"]})')
        injected = world.injections()
        check(len(injected) == 2 and injected[1]['mask'] == 'defaults+save_split',
              f'sitting go in the pause: the modded session injects the release defaults and the go ({injected[-1]["mask"]})')
        check(not (world.build / 'stellaris_mt_save_parallel.ini').exists() and world.restored() and no_stand_in_left(world),
              'sitting go in the pause: the sections list is gone, the files are restored and the game closed')


def player_install(build):
    """Step P (I10): the three player files beside the game, nothing injected, the real loader starts the stand-in
    extension with the game; the step proves it from the loader's log and the module list, times the same days as B, never
    asks for a pause, and puts back what the files replaced."""
    with world_folder() as base:
        world = World(base, build)
        # The game folder already holds a settings file, an old log and an old start report under the mod's names.
        (world.game / 'stellaris_mt.ini').write_text('the player\'s own settings', encoding='utf-8')
        (world.game / 'stellaris_mt.log').write_text('an old log', encoding='utf-8')
        (world.game / 'stellaris_mt_start.txt').write_text('an old start report', encoding='utf-8')
        # ... and crash evidence from the player's own play, which this start must not overwrite or take.
        (world.game / 'stellaris_mt_crash.log').write_text('an old crash note', encoding='utf-8')
        world.game_before = tree(world.game)
        player = world.player_files(build)
        result, summary = world.run('-Steps', 'P,A', '-PlayerFiles', str(player))
        check(result.returncode == 0 and summary and summary['status'] == 'passed',
              f'player install: the kit passes ({result.returncode}): {result.stderr[-2000:]} {summary and summary["steps"]}')
        step = summary['steps']['P']
        check(step['status'] == 'passed' and step['injection'] is None and not world.injections(), 'player install: nothing is injected')
        record = step['player']
        files = {name: sha(player / name) for name in ('winmm.dll', 'stellaris_mt.dll', 'stellaris_mt.ini')}
        check(record['loaded'] and record['files'] == files, f'player install: the three files went beside the game ({record})')
        check(any(line.startswith('extension: status 0 (ok)') for line in record['log']), f'player install: the loader started the mod ({record["log"]})')
        # The system winmm.dll is listed too: the loader forwards every winmm call to it.
        check(all(any(m['name'] == n and m['sha256'] == files[n] for m in record['modules']) for n in ('winmm.dll', 'stellaris_mt.dll')),
              f'player install: the game loaded both files from its folder ({record["modules"]})')
        check('status 0 (ok)' in (world.out / 'step_P' / 'stellaris_mt.log').read_text(encoding='utf-8'), 'player install: the loader log is kept with the step')
        check('Verdict:' in (world.out / 'step_P' / 'stellaris_mt_start.txt').read_text(encoding='utf-8'),
              'player install: this start\'s report is kept with the step')
        check(step['run']['days'] in (12, 13) and step['stats']['mean_seconds_per_day'] > 0 and step['cpu'] and step['sampler']['exit_code'] == 0,
              f'player install: the same timed window as step B ({step["run"]["days"]})')
        comparison = summary['comparison']
        check(comparison['player_speedup'] > 0 and comparison['player_main_thread_cpu_speedup'] > 0 and comparison['speedup'] is None,
              f'player install: vanilla against the player install ({comparison})')
        check(summary['reports']['profile_P']['exit_code'] == 0, 'player install: the capture is reported')
        told = [e['data']['text'] for e in world.log_events() if e['event'] == 'tester']
        check(not any('PAUSE THE GAME NOW' in text for text in told) and not any(e['event'] == 'paused' for e in world.log_events()),
              'player install: no pause is asked for')
        check(any('never asks you to pause' in text and 'Steam' in text for text in told), 'player install: the first instruction says so')
        check({r['name'] for r in record['replaced']} == {'stellaris_mt.ini', 'stellaris_mt.log', 'stellaris_mt_start.txt', 'stellaris_mt_crash.log'} and
              record['restore_verified'], f'player install: what the files replaced is backed up and put back ({record})')
        check(record['crash_evidence'] == [] and not (world.out / 'step_P' / 'stellaris_mt_crash.log').exists(),
              f'player install: a clean start brings no crash evidence, and the old note is not taken as this start\'s ({record})')
        check(world.restored() and summary['after']['player_files_restored'] and summary['after']['backup_deleted'] and no_stand_in_left(world),
              'player install: the game folder is back byte for byte, the backup deleted, the game closed')


def player_not_started(build):
    """A loader that starts nothing (here the extension reports another version) fails step P; nothing is timed."""
    with world_folder() as base:
        world = World(base, build)
        player = world.player_files(build)
        result, summary = world.run('-Steps', 'P', '-PlayerFiles', str(player), env={'SMT_FAKE_VERSION': '9.99'})
        step = summary['steps']['P']
        check(result.returncode == 0 and step['status'].startswith('failed: The loader did not start the mod') and not step['player']['loaded']
              and step['run'] is None, f'player not started: the step fails on the loader log ({step["status"]})')
        check(world.restored() and step['player']['restore_verified'] and no_stand_in_left(world),
              'player not started: the files are removed and the game closed')


def player_dll_gone(build):
    """The loader's log says ok, but stellaris_mt.dll is not in the game any more: step P trusts the module list too."""
    with world_folder() as base:
        world = World(base, build)
        player = world.player_files(build)
        result, summary = world.run('-Steps', 'P', '-PlayerFiles', str(player), env={'SMT_FAKE_UNLOAD_EXTENSION': '1'})
        step = summary['steps']['P']
        check(result.returncode == 0 and 'has not loaded both files' in step['status'] and not step['player']['loaded']
              and any(line.startswith('extension: status 0 (ok)') for line in step['player']['log']),
              f'dll gone: the step fails on the module list, though the log says ok ({step["status"]})')
        check(world.restored() and no_stand_in_left(world), 'dll gone: the files are removed and the game closed')


def player_startup_exit(build):
    """A game that exits during start-up (I10) fails step P with its exit code and the Windows Error Reporting folder,
    whether the kit saw the process (a later exit) or not (an exit at once)."""
    # An exit at once can still be listed for a moment, so the kit may read its code too.
    for exit_at_start, codes in (('3221225477:2000', ('0xC0000005',)), ('3221225477', ('0xC0000005', None))):
        with world_folder() as base:
            world = World(base, build)
            player = world.player_files(build)
            wer = world.base / 'wer'
            wer.mkdir()
            result, summary = world.run('-Steps', 'P', '-PlayerFiles', str(player), '-WerFolders', str(wer),
                                        env={'SMT_FAKE_EXIT_AT_START': exit_at_start, 'SMT_FAKE_WER_DIR': str(wer)})
            step = summary['steps']['P']
            check(result.returncode == 0 and step['status'].startswith('failed: The game exited during start-up') and summary['status'] == 'finished with failed steps',
                  f'startup exit ({exit_at_start}): the step fails ({step["status"]})')
            evidence = json.loads((world.out / 'step_P' / 'startup_crash.json').read_text(encoding='utf-8-sig'))
            check(evidence['exit_code_hex'] in codes and step['startup']['exit_code_hex'] == evidence['exit_code_hex'],
                  f'startup exit ({exit_at_start}): the exit code ({evidence})')
            kept = list((world.out / 'step_P' / 'wer').glob('AppCrash_stellaris.exe_*/Report.wer'))
            check(len(kept) == 1 and len(evidence['wer_reports']) == 1, f'startup exit ({exit_at_start}): the WER report is kept ({evidence})')
            check('status 0 (ok)' in (world.out / 'step_P' / 'stellaris_mt.log').read_text(encoding='utf-8'), f'startup exit ({exit_at_start}): the loader log is kept')
            check(world.restored() and step['player']['restore_verified'] and no_stand_in_left(world),
                  f'startup exit ({exit_at_start}): the files are removed')


def missed_pause(build):
    """A pause request the tester misses: the game runs on, and once it passes PauseGraceDays the step fails with nothing
    injected, rather than profiling from a later date (the 2026-11-28 sitting)."""
    with world_folder() as base:
        world = World(base, build)
        result, summary = world.run('-Steps', 'B', '-PauseGraceDays', '10', env={'SMT_FAKE_IGNORE_PAUSE': '1'})
        step = summary['steps']['B']
        check(result.returncode == 0 and 'days past the pause request' in step['status'] and not world.injections(),
              f'missed pause: the step fails, nothing injected ({step["status"]})')
        told = [e['data']['text'] for e in world.log_events() if e['event'] == 'tester']
        check(any('BEEPS and asks you to PAUSE' in text for text in told[:3]), 'missed pause: the first instruction names the pause')
        check(world.restored() and no_stand_in_left(world), 'missed pause: the files are restored and the game closed')


def loader_in_game_refused(build):
    """A loader already beside the game would make step A modded: the kit refuses before touching anything."""
    with world_folder() as base:
        world = World(base, build)
        (world.game / 'winmm.dll').write_bytes(b'a loader left behind')
        world.game_before = tree(world.game)
        result, _ = world.run('-Steps', 'A')
        check(result.returncode != 0 and 'Remove them first' in result.stdout + result.stderr and not (world.out / 'backup').exists()
              and world.restored(), 'loader in game: the kit refuses and touches nothing')


def wrong_build(build):
    with world_folder() as base:
        world = World(base, build)
        result, summary = world.run(expected='0' * 64)
        check(result.returncode != 0 and summary['status'] == 'refused' and not world.injections(),
              'wrong build: the kit refuses an executable of another build')
        check(world.restored() and not (world.out / 'backup').exists() and not world.control.exists(),
              'wrong build: nothing is touched, nothing is started')


def real_game_refused(build):
    if not REAL_GAME.exists():
        print('real game refusal: skipped, no Stellaris on this machine')
        return
    # The kit for the installed game's own build, so the refusal tested is the dry run's, not the build check's.
    import hashlib
    sys.path.insert(0, str(ROOT / 'tools'))
    from builds import build_id_for
    try:
        real_build = build_id_for(hashlib.sha256(REAL_GAME.read_bytes()).hexdigest())
    except SystemExit:
        print('real game refusal: skipped, the installed Stellaris is not a reviewed build')
        return
    with world_folder() as base:
        world = World(base, build)
        args = ['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(KIT), '-Save', str(world.save),
                '-BuildId', real_build,
                '-BuildDirectory', str(world.build), '-GameExe', str(REAL_GAME), '-Documents', str(world.docs), '-DryRun',
                '-ControlFile', str(world.control), '-Injector', str(FAKE_INJECT), '-ClockRva', world.clock_rva,
                '-OutputDirectory', str(world.out)]
        result = subprocess.run(args, capture_output=True, text=True, timeout=300, env=child_env(), creationflags=NO_WINDOW)
        check(result.returncode != 0 and 'never starts the real game' in result.stdout + result.stderr and not world.injections(),
              'real game refusal: a dry run refuses Stellaris itself')


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: test_owner_sitting.py <build folder>')
    build = Path(sys.argv[1])
    global WORLDS
    WORLDS = build.resolve() / 'owner_sitting_worlds'
    WORLDS.mkdir(exist_ok=True)
    try:
        full_sitting(build)
        refused_injection(build)
        stalled_day(build)
        without_heap(build)
        save_only(build)
        no_go(build)
        sitting_go_in_the_pause(build)
        player_install(build)
        player_not_started(build)
        player_dll_gone(build)
        player_startup_exit(build)
        missed_pause(build)
        loader_in_game_refused(build)
        wrong_build(build)
        real_game_refused(build)
    finally:
        stop_stand_ins(str(WORLDS))
    print('test_owner_sitting: the full dry sitting (C with its save, the tester\'s go, then B on the release defaults and the '
          'go\'s features, then A; exact day windows, captures and logs kept, player files restored and verified), a refused '
          'injection, a stalled day, the step C fallback without the heap fence, no go and a refused go, the go sitting_go.py made in '
          'the pause, the player install through the real loader (started, not started, the DLL gone, a start-up exit with its '
          'WER report), a missed pause, a loader left beside the game, a wrong build and the '
          'real game refused; no game started')


if __name__ == '__main__':
    main()
