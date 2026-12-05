"""tools/subsystem_clock.py reads the clock's CSV and 30-day lines as the format says. Usage:
    python tests/test_subsystem_clock.py [phase_clock_test.exe]

A small invented run: three days, two phases of one subsystem, one of another, and one phase that was not armed.
With the C++ test's executable, also the files the clock itself writes (tests/phase_clock_test.cpp): the reader must
find its 41 days, its phases, the unarmed phase empty, and its 30-day line.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import subsystem_clock as clock  # noqa: E402

CSV = """# phase_clock 1; phases: tick=game state and tick;day/countries=countries and AI;tick/ai=countries and AI;day/fleets=fleets, movement and pathing;textures=texture loads
day,tick_us,day/countries_us,tick/ai_us,day/fleets_us,textures_us,outside_us,total_us,cpu_us,wait_us,clock_us,tick_calls,day/countries_calls,tick/ai_calls,day/fleets_calls,textures_calls
813600,1000,20000,4000,30000,,50000,105000,95000,10000,100,10,1,1,1,
813601,1000,22000,0,32000,,48000,103000,90000,13000,110,10,1,0,1,
813602,3000,24000,8000,28000,,46000,109000,99000,10000,90,10,1,1,1,
"""
LOG = """settings: something else
clock days 813600-813629 (30): wall 105.67 ms/day = CPU 94.67 + waiting 11.00; clock 0.10 (0.09% of wall); tick 57.67; outside 48.00; phases: day/fleets 30.00, day/countries 22.00, tick/ai 4.00, tick 1.67
"""


def check(ok: bool, why: str) -> None:
    if not ok:
        print(f'FAIL: {why}')
        sys.exit(1)


def written_by_the_clock(exe: Path) -> None:
    with tempfile.TemporaryDirectory() as folder:
        ran = subprocess.run([str(exe), folder], capture_output=True, text=True, creationflags=0x08000000, timeout=300)
        check(ran.returncode == 0, f'the clock test ran: {ran.stdout.strip()} {ran.stderr.strip()}')
        files = Path(folder) / 'phase_clock_test_files'
        run = clock.read_clock_csv(files / 'stellaris_mt_clock.csv')
        check(list(run.phases) == ['tick', 'tick/day', 'day/work', 'frame/idler', 'never'], "the clock's phase map reads back")
        check(len(run.days) == 41 and run.days[0]['day'] == 999 and run.days[-1]['day'] == 1039, "the clock's 41 days read back")
        last = run.days[-1]
        check(last['never_us'] is None and last['never_calls'] is None and last['day/work_calls'] == 1,
              'the unarmed phase is empty, the others counted')
        parts = last['outside_us'] + last['clock_us'] + sum(last[f'{p}_us'] for p in run.phases if last[f'{p}_us'] is not None)
        check(abs(parts - last['total_us']) <= 0.5, "the phases, outside and clock add up to the day's wall time")
        table = clock.per_subsystem(run, 1000, 1039)
        check(1.7 <= table['countries and diplomacy'] <= 2.5 and table['texture loads'] is None,
              f"per subsystem from the clock's own CSV: {table}")
        windows = clock.read_clock_lines(files / 'clock_lines.txt')
        check(len(windows) == 1 and windows[0]['first_day'] == 999 and windows[0]['last_day'] == 1028 and
              'day/work' in windows[0]['phases'] and 'never' not in windows[0]['phases'], "the clock's 30-day line reads back")


def main() -> None:
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / 'stellaris_mt_clock.csv'
        path.write_text(CSV, encoding='utf-8')
        run = clock.read_clock_csv(path)
        check(list(run.phases) == ['tick', 'day/countries', 'tick/ai', 'day/fleets', 'textures'] and
              run.phases['tick/ai'] == 'countries and AI', 'the phase map comes from the first line, in order')
        check(len(run.days) == 3 and run.days[0]['day'] == 813600 and run.days[1]['tick/ai_us'] == 0.0,
              'one dict per day; an armed phase that did not run reads 0')
        check(run.days[0]['textures_us'] is None, 'an unarmed phase reads None, not 0')
        table = clock.per_subsystem(run)
        check(abs(table['countries and AI'] - (20 + 4 + 22 + 0 + 24 + 8) / 3) < 1e-9,
              'phases of one subsystem add up, averaged over the days, in ms')
        check(table['texture loads'] is None, 'a subsystem whose phases were never armed stays None')
        check(abs(table['outside'] - 48.0) < 1e-9 and abs(table['waiting'] - 11.0) < 1e-9 and abs(table['clock'] - 0.1) < 1e-9,
              'outside, waiting and clock are rows of their own')
        part = clock.per_subsystem(run, 813601, 813602)
        check(abs(part['fleets, movement and pathing'] - 30.0) < 1e-9, 'the day range is inclusive at both ends')
        check(clock.per_subsystem(run, 900000, 900001) == {}, 'no day in range gives an empty table')
        wrong = Path(folder) / 'wrong.csv'
        wrong.write_text(CSV.replace('# phase_clock 1;', '# phase_clock 2;'), encoding='utf-8')
        try:
            clock.read_phases(wrong)
            check(False, 'another format version is refused')
        except ValueError:
            pass
        log = Path(folder) / 'stellaris_mt.log'
        log.write_text(LOG, encoding='utf-8')
        windows = clock.read_clock_lines(log)
        check(len(windows) == 1, 'one 30-day line, other lines ignored')
        w = windows[0]
        check(w['first_day'] == 813600 and w['days'] == 30 and abs(w['wall'] - 105.67) < 1e-9 and
              abs(w['waiting'] - 11.0) < 1e-9 and abs(w['outside'] - 48.0) < 1e-9 and w['phases']['day/fleets'] == 30.0 and
              w['phases']['tick'] == 1.67, 'the 30-day line\'s totals and phases')
    if len(sys.argv) > 1:
        written_by_the_clock(Path(sys.argv[1]))
    print('PASS: subsystem clock reader: phases from the header, days as numbers, unarmed None, subsystems averaged '
          'over an inclusive day range, outside/waiting/clock rows, format version checked, 30-day line parsed')


if __name__ == '__main__':
    main()
