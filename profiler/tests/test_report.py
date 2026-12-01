"""Charging time to mods, from the invented logs in tests/fixtures/logs and the invented mods in tests/fixtures/mods.

The tree: the base game's decision calls Alpha's scripted triggers; an on_action runs Alpha's event; an unknown
root; a game rule; Alpha's job, under which the profiler timed a trigger apart (its parent logs less than it does);
and a decision whose name the game cut.
"""

import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path

from msp.cli import main
from msp.mod_index import build_index
from msp.profile_log import parse_summary, parse_tree
from msp.report import build_report

FIXTURES = Path(__file__).parent / "fixtures"
LOGS = FIXTURES / "logs"
MODS = FIXTURES / "mods"
BASE = "Stellaris (base game)"


class ReportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        index = build_index(MODS / "documents", MODS / "game")
        tree = parse_tree(LOGS / "script_profiling.log")
        summary = parse_summary(LOGS / "script_profiling_summary.log")
        cls.report = build_report(tree, summary, index, sources={}, days=2)
        cls.mods = {mod["name"]: mod for mod in cls.report["mods"]}

    def test_own_code_stays_with_the_entry_point_instead_of_the_scripts_it_calls(self):
        # Alpha's triggers under the base decision (3 + 3 + 3), its event (2), its job (0.05 + 0.05) and the trigger
        # timed apart under the job (1000.1).
        self.assertAlmostEqual(self.mods["Alpha"]["own_code_ms"], 1011.2, places=6)
        # The decision's own 1, the on_action's 2, the game rule's 0.5 and the cut decision's 0.3.
        self.assertAlmostEqual(self.mods[BASE]["own_code_ms"], 3.8, places=6)
        self.assertAlmostEqual(self.mods[BASE]["entry_point_ms"], 14.8, places=6)
        self.assertAlmostEqual(self.mods["Beta"]["own_code_ms"], 0.0, places=6)

    def test_unknown_time_is_dropped_or_the_views_disagree(self):
        unattributed = self.report["unattributed"]
        self.assertAlmostEqual(unattributed["own_code_ms"], 1.0, places=6)
        self.assertAlmostEqual(unattributed["entry_point_ms"], 1.0, places=6)
        check = self.report["totals_check"]
        self.assertTrue(check["passed"])
        self.assertAlmostEqual(check["own_code_ms"], self.report["capture"]["total_ms"], places=6)
        self.assertAlmostEqual(self.report["capture"]["ms_per_day"], self.report["capture"]["total_ms"] / 2)

    def test_time_timed_apart_by_the_profiler_is_charged_negative(self):
        self.assertTrue(all(mod["own_code_ms"] >= 0 for mod in self.report["mods"]))
        job = next(row for row in self.report["entry_points"] if row["name"] == "job.alpha_job.weight")
        self.assertTrue(job["timed_apart"])
        self.assertAlmostEqual(job["ms"], 1000.2, places=6)
        self.assertIsNone(job["ms_per_hit"])
        self.assertEqual(self.report["profiler_anomalies"]["nodes"], 1)

    def test_analyze_command_writes_no_report_or_an_unreadable_one(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder) / "report"
            arguments = ["analyze", "--logs", str(LOGS), "--documents", str(MODS / "documents")]
            arguments += ["--game", str(MODS / "game"), "--days", "2", "--out", str(out)]
            with contextlib.redirect_stdout(io.StringIO()):
                code = main(arguments)
            self.assertEqual(code, 0)
            report = json.loads((out / "report.json").read_text(encoding="utf-8"))
            markdown = (out / "report.md").read_bytes()
        self.assertTrue(report["totals_check"]["passed"])
        self.assertFalse(markdown.startswith(b"\xef\xbb\xbf") or b"\r\n" in markdown)
        self.assertIn("Alpha".encode(), markdown)

    def test_empty_startup_logs_give_a_report_of_zeros_instead_of_an_error(self):
        """The game creates both logs empty at startup; analyzing them must fail, not report that nothing costs."""
        with tempfile.TemporaryDirectory() as folder:
            logs = Path(folder) / "logs"
            logs.mkdir()
            for name in ("script_profiling.log", "script_profiling_summary.log"):
                (logs / name).write_text("")
            out = Path(folder) / "report"
            arguments = ["analyze", "--logs", str(logs), "--documents", str(MODS / "documents")]
            arguments += ["--game", str(MODS / "game"), "--out", str(out)]
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                code = main(arguments)
            self.assertNotEqual(code, 0)
            self.assertFalse(out.exists())

    def test_a_tiny_row_only_in_the_summary_fails_the_totals_check(self):
        """The game can list an entry point in the summary and not in the tree; a rounding-sized one is named, not a
        failure, and a real one still fails."""
        from msp.profile_log import SummaryRow

        index = build_index(MODS / "documents", MODS / "game")
        tree = parse_tree(LOGS / "script_profiling.log")
        summary = parse_summary(LOGS / "script_profiling_summary.log")
        for ms, passes in ((0.005, True), (500.0, False)):
            extra = SummaryRow(name="ai_budget.only_in_summary.weight", total_ms=ms, hits=1, truncated=False)
            check = build_report(tree, summary + [extra], index, sources={})["totals_check"]
            self.assertEqual(check["passed"], passes, f"{ms} ms only in the summary")
            self.assertEqual([row["name"] for row in check["one_log_only"]], [extra.name])


if __name__ == "__main__":
    unittest.main()
