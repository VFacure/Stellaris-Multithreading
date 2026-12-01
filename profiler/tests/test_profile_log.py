"""Profiler log parsing against invented logs in tests/fixtures/logs, written in the game's column format with CRLF
line endings, a timestamped summary header, a ruler and a half-written last line."""

import tempfile
import unittest
from pathlib import Path

from msp.profile_log import parse_summary, parse_tree

LOGS = Path(__file__).parent / "fixtures" / "logs"


class ProfileLogTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tree = parse_tree(LOGS / "script_profiling.log")
        cls.summary = parse_summary(LOGS / "script_profiling_summary.log")

    def test_fields_are_misread_when_a_name_has_spaces_or_a_number_overflows_its_column(self):
        by_name = {node.name: node for node in self.tree}
        spaced = by_name["a name with spaces"]
        self.assertEqual((spaced.depth, spaced.total_ms, spaced.hits), (1, 0.0, 10))
        unnamed = next(node for node in self.tree if node.name == "")
        self.assertEqual((unnamed.other_pct, unnamed.total_ms, unnamed.hits), (-1000000.0, 0.1, 2))
        self.assertAlmostEqual(unnamed.self_ms, -1000.0)
        self.assertAlmostEqual(by_name["alpha_is_slow"].self_ms, 3.0)

    def test_parent_is_wrong_when_a_level_is_skipped_or_a_name_is_empty(self):
        def parent_name(name):
            node = next(node for node in self.tree if node.name == name and node.hits in (5, 90000))
            return self.tree[node.parent].name

        # "always" is printed two levels below its root; the unnamed node has no indentation to read.
        self.assertEqual(parent_name("always"), "mystery.unknown_thing.potential")
        self.assertEqual(parent_name("is_contested"), "")
        unnamed = next(node for node in self.tree if node.name == "")
        self.assertEqual((unnamed.depth, self.tree[unnamed.parent].name), (1, "job.alpha_job.weight"))

    def test_headers_rulers_or_a_half_written_line_break_the_parse(self):
        roots = [node.name for node in self.tree if node.parent is None]
        self.assertEqual(sorted(roots), sorted(row.name for row in self.summary))
        self.assertNotIn("decision.half_written", roots)
        self.assertAlmostEqual(sum(row.total_ms for row in self.summary), 16.0)

    def test_name_filling_its_column_is_not_marked_as_possibly_cut(self):
        for rows in (self.tree, self.summary):
            self.assertEqual([row.name for row in rows if row.truncated], [max((row.name for row in rows), key=len)])
            self.assertEqual(len(next(row.name for row in rows if row.truncated)), 100)

    def test_garbage_between_rows_is_skipped_silently(self):
        lines = (LOGS / "script_profiling_summary.log").read_bytes().splitlines()
        lines.insert(3, b"this line is not a profiler row")
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "summary.log"
            path.write_bytes(b"\r\n".join(lines))
            with self.assertRaises(ValueError):
                parse_summary(path)


if __name__ == "__main__":
    unittest.main()
