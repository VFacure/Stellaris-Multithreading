"""hotspot_compare.py against two synthetic sitting steps whose answer is known in advance.

Each step is a 1-second capture. The modded step runs 0.1 s per game day (10 days in the window), the vanilla step
0.25 s (4 days). Unwind ranges are written by hand, so the game is never needed.
"""
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from hotspot_compare import build  # noqa: E402

BASE = 0x140000000
MAIN, WORKER = 7, 8
FRAME, TICK, GUI, LEAF = 0x100000, 0x200000, 0x300000, 0x400000
RANGES = [(FRAME, FRAME + 0x400), (TICK, TICK + 0x400), (GUI, GUI + 0x400), (LEAF, LEAF + 0x100)]
TICK_CALL, GUI_CALL = FRAME + 0x20, FRAME + 0x80  # return addresses inside the frame


def write_step(folder, per_day, tick_cycles, gui_cycles, worker_cycles):
    """Main thread: the frame calls the tick (which calls the leaf) and the GUI; a worker runs the leaf alone."""
    folder.mkdir()
    records = [dict(type='module', name='stellaris.exe', base=BASE, size=0x1000000),
               dict(type='thread', tid=MAIN, name=''), dict(type='thread', tid=WORKER, name='')]
    for _ in range(10):
        records.append(dict(type='sample', ms=0, tid=MAIN, cycles_since_previous=tick_cycles,
                            stack=[BASE + LEAF + 4, BASE + TICK + 0x10, BASE + TICK_CALL]))
        records.append(dict(type='sample', ms=0, tid=MAIN, cycles_since_previous=gui_cycles,
                            stack=[BASE + GUI + 8, BASE + GUI_CALL]))
        records.append(dict(type='sample', ms=0, tid=WORKER, cycles_since_previous=worker_cycles,
                            stack=[BASE + LEAF + 4]))
    records.append(dict(type='end', elapsed_ms=1000, samples=30, failures=0))
    (folder / 'samples_X.jsonl').write_text('\n'.join(json.dumps(r) for r in records) + '\n', encoding='utf-8')
    (folder / 'result.json').write_text(json.dumps(dict(stats=dict(mean_seconds_per_day=per_day))), encoding='utf-8')


class HotspotCompare(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.modded, self.vanilla = root / 'step_B', root / 'step_A'
        # Modded: 10 days; tick 2e7 x 10 = 2e8 cycles -> 20 M per day; GUI 1e8 total -> 10 M per day.
        write_step(self.modded, 0.1, 2e7, 1e7, 1e6)
        # Vanilla: 4 days; tick 4e8 total -> 100 M per day; GUI 8e7 total -> 20 M per day.
        write_step(self.vanilla, 0.25, 4e7, 8e6, 1e6)
        self.report = build(self.modded, self.vanilla, RANGES, {}, sites=(FRAME, TICK))

    def tearDown(self):
        self.tmp.cleanup()

    def row(self, key, function):
        return next(r for r in self.report[key] if r['function'] == function)

    def test_main_thread_per_game_day(self):
        self.assertEqual(self.report['modded']['game_days'], 10.0)
        self.assertEqual(self.report['vanilla']['game_days'], 4.0)
        self.assertEqual(self.report['modded']['main_mcycles_per_day'], 30.0)   # (2e8 + 1e8) / 10 days
        self.assertEqual(self.report['vanilla']['main_mcycles_per_day'], 120.0)  # (4e8 + 8e7) / 4 days

    def test_inclusive_and_exclusive_count_the_main_thread_only(self):
        tick = self.row('inclusive', f'stellaris.exe!{TICK:#x}')
        self.assertEqual((tick['modded'], tick['vanilla'], tick['ratio']), (20.0, 100.0, 0.2))
        self.assertAlmostEqual(tick['modded_share'], 20 / 30, places=4)
        leaf = self.row('exclusive', f'stellaris.exe!{LEAF:#x}')
        self.assertEqual((leaf['modded'], leaf['vanilla']), (20.0, 100.0))  # the worker's leaf cycles are not counted
        frame = self.row('inclusive', f'stellaris.exe!{FRAME:#x}')
        self.assertEqual(frame['modded'], 30.0)
        self.assertEqual(self.report['inclusive'][0]['function'], f'stellaris.exe!{FRAME:#x}')

    def test_call_sites_split_a_function(self):
        frame = {r['call']: r for r in self.report['sites'][hex(FRAME)]}
        self.assertEqual((frame[hex(TICK_CALL)]['modded'], frame[hex(TICK_CALL)]['vanilla']), (20.0, 100.0))
        self.assertEqual((frame[hex(GUI_CALL)]['modded'], frame[hex(GUI_CALL)]['vanilla']), (10.0, 20.0))
        tick = {r['call']: r for r in self.report['sites'][hex(TICK)]}
        self.assertEqual(set(tick), {hex(TICK + 0x10)})

    def test_a_step_without_a_speed_is_refused(self):
        (self.vanilla / 'result.json').write_text(json.dumps(dict(stats=dict(mean_seconds_per_day=0))), encoding='utf-8')
        with self.assertRaises(ValueError):
            build(self.modded, self.vanilla, RANGES, {}, sites=(FRAME,))


if __name__ == '__main__':
    unittest.main()
