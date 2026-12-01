"""profile_report.py against a synthetic capture whose answer is known in advance.

The capture uses the real 4.6.0 manifest addresses, so a routine moved in the manifest or a broken attribution rule
shows up here, but it never needs the game: unwind ranges are written by hand.
"""
import ctypes
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from profile_report import build_report, read_samples  # noqa: E402

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)

MANIFEST = json.loads((ROOT / 'research/builds/4_6_0_6b23d65a/manifest.json').read_text(encoding='utf-8'))
GAME_BASE, SMT_BASE = 0x140000000, 0x7ff800000000
MAIN, WORKER_A, WORKER_B = 100, 200, 300

# Hand-written unwind ranges: (start, end) RVAs, starting at manifest routines and at one unnamed function. The
# pathfinding forwarder gets none, as in the real executable: a frame-less jump has no unwind entry, so it must be
# named from the manifest's own extent.
FLUSH, PASS_B_BODY, AI_UPDATE, PATHFINDING = 0x33be00, 0x39fdd0, 0xc93860, 0xb4bb70
BYTE_COMPARE, UNNAMED = 0x21dd480, 0x500000
RANGES = [(FLUSH, FLUSH + 398), (PASS_B_BODY, PASS_B_BODY + 920), (AI_UPDATE, AI_UPDATE + 504),
          (BYTE_COMPARE, BYTE_COMPARE + 199), (UNNAMED, UNNAMED + 0x100)]


def game(rva, offset=4):
    return GAME_BASE + rva + offset


def sample(tid, cycles, *stack):
    return dict(type='sample', ms=0, tid=tid, cycles_since_previous=cycles, stack=list(stack))


def synthetic_samples():
    """Main thread: 50% unnamed code, 30% modifier flush (inside a byte comparison), 20% AI calling pathfinding.
    Workers: 80% pathfinding, 20% inside the SMT DLL."""
    return [
        dict(type='module', name='stellaris.exe', base=GAME_BASE, size=0x4000000),
        dict(type='module', name='stellaris_mt.dll', base=SMT_BASE, size=0x100000),
        dict(type='thread', tid=MAIN, name=''),
        dict(type='thread', tid=WORKER_A, name='worker'),
        dict(type='thread', tid=WORKER_B, name='worker'),
        dict(type='thread', tid=400, name='idle'),
        sample(MAIN, 500, game(UNNAMED)),
        sample(MAIN, 300, game(BYTE_COMPARE), game(PASS_B_BODY), game(FLUSH)),
        sample(MAIN, 200, game(PATHFINDING, 2), game(AI_UPDATE)),
        sample(WORKER_A, 300, game(PATHFINDING, 2)),
        sample(WORKER_B, 100, game(PATHFINDING, 2)),
        sample(WORKER_B, 100, SMT_BASE + 0x1234),
        dict(type='end', elapsed_ms=1000, samples=6, failures=0),
    ]


def synthetic_trace():
    """Ticks are milliseconds. Two flushes of 10 ms in a 100 ms window; pass B unbalanced 8 ms against 4 ms."""
    events = [(7, MAIN, 0, 10), (7, MAIN, 20, 30), (3, WORKER_A, 1, 9), (3, WORKER_B, 1, 5),
              (4, WORKER_A, 40, 100)]
    return dict(schema_version=1, header=dict(frequency=1000, dropped=0),
                events=[dict(sequence=i, task=t, thread_id=tid, start=s, end=e)
                        for i, (t, tid, s, e) in enumerate(events, 1)],
                slots_not_complete_in_first_snapshot=0, allocated_slots_outside_snapshot=0)


def by_name(rows, key='name'):
    return {row[key]: row for row in rows}


class ProfileReportTests(unittest.TestCase):
    def setUp(self):
        self.report = build_report(synthetic_samples(), synthetic_trace(), RANGES, MANIFEST)

    def test_main_thread_is_the_busiest(self):
        capture = self.report['samples']['capture']
        self.assertEqual(capture['main_thread'], MAIN)
        self.assertEqual(capture['main_thread_cycle_share'], round(1000 / 1500, 4))
        self.assertEqual(capture['instrumentation_leaf_share'], round(100 / 1500, 4))

    def test_phase_shares_split_main_thread_from_workers(self):
        phases = by_name(self.report['samples']['phases'])
        self.assertEqual(phases['unattributed']['main_thread_share'], 0.5)
        self.assertEqual(phases['modifier update']['main_thread_share'], 0.3)
        self.assertEqual(phases['pathfinding']['worker_share'], 0.8)
        self.assertEqual(phases['unattributed']['worker_share'], 0.2)

    def test_outermost_phase_owns_a_nested_sample(self):
        # Pathfinding called from the AI update is AI time on the main thread.
        phases = by_name(self.report['samples']['phases'])
        self.assertEqual(phases['AI']['main_thread_share'], 0.2)
        self.assertIsNone(phases['pathfinding']['main_thread_share'] or None)

    def test_innermost_named_routine_is_credited(self):
        routines = by_name(self.report['samples']['routines'])
        self.assertEqual(routines['byte_compare']['main_thread_share'], 0.3)
        self.assertNotIn('modifier_flush', routines)
        self.assertEqual(by_name(self.report['backlog_ranking']['replaced_routines'], 'routine')
                         ['byte_compare']['feature'], 1)

    def test_backlog_ranked_by_main_thread_share(self):
        ranking = self.report['backlog_ranking']['phases']
        self.assertEqual([row['phase'] for row in ranking[:3]], ['unattributed', 'modifier update', 'AI'])
        self.assertEqual(ranking[0]['backlog'], ['A2'])
        self.assertEqual(ranking[1]['backlog'], ['C4', 'A3'])
        self.assertEqual(ranking[1]['trace_window_share'], 0.2)

    def test_hottest_function_is_labelled(self):
        hottest = self.report['samples']['hottest_functions']
        self.assertEqual(hottest[0], dict(function=f'stellaris.exe!{PATHFINDING:#x} (pathfinding_lookup)',
                                          total_share=0.4))
        self.assertEqual(hottest[1]['function'], f'stellaris.exe!{UNNAMED:#x}')
        inclusive = by_name(self.report['samples']['main_thread_inclusive'], 'function')
        self.assertEqual(inclusive[f'stellaris.exe!{FLUSH:#x} (modifier_flush)']['main_thread_share'], 0.3)

    def test_flush_cadence_and_pass_balance(self):
        trace = self.report['trace']
        self.assertEqual(trace['modifier_flush']['calls'], 2)
        self.assertEqual(trace['modifier_flush']['calls_per_observed_second'], 20)
        self.assertEqual(trace['modifier_flush']['share_of_observed_window'], 0.2)
        balance = by_name(trace['worker_pass_balance'])
        self.assertEqual(balance['modifier_pass_b']['imbalance'], round(8 / 6, 3))
        self.assertEqual(trace['tasks_by_observed_time'][0]['name'], 'pathfinding_lookup')

    def test_trace_alone_still_ranks(self):
        report = build_report(trace=synthetic_trace(), manifest=MANIFEST)
        phases = [row['phase'] for row in report['backlog_ranking']['phases']]
        self.assertEqual(phases[0], 'pathfinding')

    def test_bad_input_refused(self):
        with self.assertRaises(ValueError):
            build_report()
        with self.assertRaises(ValueError):
            build_report(synthetic_samples(), ranges=RANGES, manifest=MANIFEST, main_tid=999)
        orphan = synthetic_samples()
        orphan.insert(-1, sample(555, 1, game(UNNAMED)))
        with self.assertRaises(ValueError):
            build_report(orphan, ranges=RANGES, manifest=MANIFEST)

    def test_cut_short_capture_refused(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'cut.jsonl'
            path.write_text('\n'.join(json.dumps(r) for r in synthetic_samples()[:-1]), encoding='utf-8')
            with self.assertRaises(ValueError):
                read_samples(path)

    def test_command_line_on_a_trace(self):
        with tempfile.TemporaryDirectory() as folder:
            trace, output = Path(folder) / 'tasks.json', Path(folder) / 'report.json'
            trace.write_text(json.dumps(synthetic_trace()), encoding='utf-8')
            result = subprocess.run([sys.executable, str(ROOT / 'tools/profile_report.py'), '--trace', str(trace),
                                     '--output', str(output)], capture_output=True, text=True, creationflags=NO_WINDOW)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('pathfinding', result.stdout)
            self.assertEqual(json.loads(output.read_text(encoding='utf-8'))['trace']['modifier_flush']['calls'], 2)


if __name__ == '__main__':
    unittest.main()
