"""tools/subsystem_clock.py reads the clock's CSV and 30-day lines as the format says. Usage:
    python tests/test_subsystem_clock.py

A small invented run: three days, two phases of one subsystem, one of another, and one phase that was not armed.
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import subsystem_clock as clock  # noqa: E402

CSV = """# phase_clock 1; phases: tick=game state and tick;day/countries=countries and AI;tick/ai=countries and AI;day/fleets=fleets, movement and pathing;textures=texture loads
day,tick_us,day/countries_us,tick/ai_us,day/fleets_us,textures_us,frame_us,total_us,cpu_us,wait_us,clock_us,tick_calls,day/countries_calls,tick/ai_calls,day/fleets_calls,textures_calls
813600,1000,20000,4000,30000,,50000,105000,95000,10000,100,10,1,1,1,
813601,1000,22000,0,32000,,48000,103000,90000,13000,110,10,1,0,1,
813602,3000,24000,8000,28000,,46000,109000,99000,10000,90,10,1,1,1,
"""
LOG = """settings: something else
clock days 813600-813629 (30): wall 105.67 ms/day = CPU 94.67 + waiting 11.00; clock 0.10 (0.09% of wall); tick 57.67: day/fleets 30.00, day/countries 22.00, tick/ai 4.00, tick 1.67; frame 48.00
"""


def check(ok: bool, why: str) -> None:
    if not ok:
        print(f'FAIL: {why}')
        sys.exit(1)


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
        check(abs(table['frame'] - 48.0) < 1e-9 and abs(table['waiting'] - 11.0) < 1e-9 and abs(table['clock'] - 0.1) < 1e-9,
              'frame, waiting and clock are rows of their own')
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
              abs(w['waiting'] - 11.0) < 1e-9 and abs(w['frame'] - 48.0) < 1e-9 and w['phases']['day/fleets'] == 30.0 and
              w['phases']['tick'] == 1.67, 'the 30-day line\'s totals and phases')
    print('PASS: subsystem clock reader: phases from the header, days as numbers, unarmed None, subsystems averaged '
          'over an inclusive day range, frame/waiting/clock rows, format version checked, 30-day line parsed')


if __name__ == '__main__':
    main()
