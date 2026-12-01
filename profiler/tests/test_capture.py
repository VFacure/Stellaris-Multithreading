"""Capture tests: the user's files must come back exactly, whatever happens during the capture.

Each test copies the invented documents folder in tests/fixtures/capture into a temp folder and drives a whole
capture with a fake game, so nothing here starts Stellaris or touches the real user folder.
"""

import shutil
import tempfile
import unittest
from pathlib import Path

from msp.capture import (USER_FILES, CaptureError, Environment, Plan, back_up, capture, resolve_save, restore,
                         write_continue_game)
from msp.game_clock import GameClock, elapsed_days

FIXTURE = Path(__file__).parent / "fixtures" / "capture" / "documents"
CAMPAIGN = "united_empire_1234"
SAVE_NAME = "2250.03.15.sav"
HOURS_PER_POLL = 24 * 30


class FakeGame:
    """A game that rewrites the user's files like the real one, advances a month per poll, and dumps the profiler
    logs once the capture has told the operator to stop. `crash_after` makes it vanish after that many polls."""

    def __init__(self, documents: Path, crash_after: int | None = None, interrupt_after: int | None = None):
        self.documents = documents
        self.crash_after = crash_after
        self.interrupt_after = interrupt_after
        self.running = False
        self.launched = False
        self.alerted = False
        self.dumped_at = None
        self.polls = 0
        self.hours = 1000
        self.now = 0.0
        self.said: list[str] = []
        self.continue_at_launch = None

    def environment(self, copy_file=shutil.copyfile) -> Environment:
        return Environment(launch=self.launch, find_game=self.find_game, open_clock=self.open_clock,
                           wait_for_start=lambda signal, find_game: None, sleep=self.sleep,
                           monotonic=lambda: self.now, alert=self.alert, say=self.said.append, copy_file=copy_file)

    def launch(self, game: Path) -> None:
        self.launched = self.running = True
        self.continue_at_launch = (self.documents / "continue_game.json").read_bytes()
        (self.documents / "settings.txt").write_text("rewritten by the game\n")
        (self.documents / "save games" / CAMPAIGN / "autosave_2250.04.01.sav").write_text("autosave\n")

    def find_game(self):
        return 4242 if self.running else None

    def open_clock(self, pid, exe_path, save_folder, start_days):
        return GameClock("memory", lambda: self.hours, elapsed_days, self.hours, "fake-exe-hash")

    def alert(self) -> None:
        self.alerted = True

    def sleep(self, seconds: float) -> None:
        self.now += seconds
        self.polls += 1
        if self.interrupt_after is not None and self.polls >= self.interrupt_after:
            raise KeyboardInterrupt
        if self.crash_after is not None and self.polls >= self.crash_after:
            self.running = False
            return
        if self.alerted and self.dumped_at is None:
            logs = self.documents / "logs"
            (logs / "script_profiling.log").write_text("new tree\n")
            (logs / "script_profiling_summary.log").write_text("new summary\n")
            self.dumped_at = self.polls
        elif self.dumped_at is not None:
            # Paused for the dump, then quit a few polls later.
            if self.polls >= self.dumped_at + 3:
                self.running = False
        else:
            self.hours += HOURS_PER_POLL


class CaptureTest(unittest.TestCase):
    def setUp(self):
        self.temp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.temp, ignore_errors=True)
        self.documents = self.temp / "documents"
        shutil.copytree(FIXTURE, self.documents)
        self.game_dir = self.temp / "game"
        self.game_dir.mkdir()
        self.out = self.temp / "capture"
        self.original = self.user_files()

    def user_files(self) -> dict[str, bytes | None]:
        return {name: (self.documents / name).read_bytes() if (self.documents / name).exists() else None
                for name in USER_FILES}

    def plan(self, days=90, dlc_load=None) -> Plan:
        save = resolve_save(self.documents, self.documents / "save games" / CAMPAIGN / SAVE_NAME)
        return Plan(self.documents, self.game_dir, save, days, self.out, dlc_load)

    def test_files_not_byte_identical_after_a_full_capture(self):
        other_list = self.temp / "other_dlc_load.json"
        other_list.write_text('{"enabled_mods": ["mod/gamma.mod"]}\n')
        game = FakeGame(self.documents)
        code = capture(self.plan(days=90, dlc_load=other_list), game.environment())
        self.assertEqual(code, 0)
        self.assertEqual(self.user_files(), self.original)
        self.assertEqual((self.out / "logs" / "script_profiling.log").read_text(), "new tree\n")
        record = (self.out / "capture.json").read_text(encoding="utf-8")
        self.assertIn('"days_measured": 90', record)
        self.assertIn('"mod/gamma.mod"', record)
        self.assertIn("autosave_2250.04.01.sav", record)
        self.assertIn(b"save games/united_empire_1234/2250.03.15", game.continue_at_launch)

    def test_files_not_restored_when_interrupted_mid_capture(self):
        game = FakeGame(self.documents, interrupt_after=2)
        with self.assertRaises(KeyboardInterrupt):
            capture(self.plan(), game.environment())
        self.assertTrue(game.launched)
        self.assertEqual(self.user_files(), self.original)

    def test_mismatched_backup_still_lets_the_capture_change_files(self):
        def corrupting_copy(source, target):
            shutil.copyfile(source, target)
            if Path(target).parent.name == "backup":
                with open(target, "ab") as stream:
                    stream.write(b"damaged")

        game = FakeGame(self.documents)
        with self.assertRaises(CaptureError):
            capture(self.plan(), game.environment(copy_file=corrupting_copy))
        self.assertFalse(game.launched)
        self.assertEqual(self.user_files(), self.original)

    def test_damaged_backup_overwrites_the_users_file_on_restore(self):
        backups = back_up(self.documents, self.out / "backup")
        (self.documents / "dlc_load.json").write_text("changed during the capture\n")
        (self.documents / "settings.txt").write_text("changed during the capture\n")
        (self.out / "backup" / "dlc_load.json").write_text("damaged backup\n")
        problems = restore(backups)
        self.assertEqual(len(problems), 1)
        self.assertIn("dlc_load.json", problems[0])
        self.assertEqual((self.documents / "dlc_load.json").read_text(), "changed during the capture\n")
        self.assertEqual((self.documents / "settings.txt").read_bytes(), self.original["settings.txt"])

    def test_crash_before_the_dump_reports_success_or_skips_restore(self):
        game = FakeGame(self.documents, crash_after=2)
        code = capture(self.plan(), game.environment())
        self.assertEqual(code, 1)
        self.assertEqual(self.user_files(), self.original)
        self.assertFalse((self.out / "logs").exists())

    def test_continue_game_title_not_the_game_layout(self):
        target = self.temp / "continue_game.json"
        write_continue_game(target, self.plan().save)
        self.assertEqual(target.read_bytes(),
                         b'{\n\t"title":\t"save games/united_empire_1234/2250.03.15",\n'
                         b'\t"desc":\t"united_empire_1234",\n\t"date":\t"2250.03.15"\n}\n')

    def test_save_outside_save_games_is_accepted(self):
        stray = self.temp / "2250.03.15.sav"
        stray.write_text("save\n")
        with self.assertRaises(CaptureError):
            resolve_save(self.documents, stray)


if __name__ == "__main__":
    unittest.main()


class OperatorSignalTest(unittest.TestCase):
    def test_nul_stdin_that_claims_a_terminal_crashes_instead_of_waiting_for_the_signal_file(self):
        """On Windows, stdin redirected from NUL says isatty() and then ends at once; the capture must fall back to
        the signal file instead of dying with EOFError."""
        import io
        import sys
        from unittest import mock

        from msp.capture import wait_for_operator

        class NulStdin(io.StringIO):
            def isatty(self):
                return True

        with tempfile.TemporaryDirectory() as folder:
            signal = Path(folder) / "started"
            signal.write_text("")
            with mock.patch.object(sys, "stdin", NulStdin("")), mock.patch("builtins.print"):
                wait_for_operator(signal, lambda: 1234)


class LogWatchTest(unittest.TestCase):
    def test_empty_logs_the_game_creates_at_startup_end_the_capture_early(self):
        """Stellaris creates both logs empty when it starts; only the profiler's non-empty dump ends a capture."""
        import os

        from msp.capture import LOG_FILES, LOG_STABLE_SECONDS, LogWatch

        with tempfile.TemporaryDirectory() as folder:
            logs = Path(folder)
            watch = LogWatch(logs, {name: None for name in LOG_FILES})
            for name in LOG_FILES:
                (logs / name).write_text("")
            self.assertFalse(watch.written(0.0))
            self.assertFalse(watch.written(LOG_STABLE_SECONDS + 1.0), "empty startup logs counted as the dump")
            for name in LOG_FILES:
                (logs / name).write_text("Node, Total Time, Hits\n")
                os.utime(logs / name, ns=(10**18, 10**18))
            self.assertFalse(watch.written(100.0))
            self.assertTrue(watch.written(100.0 + LOG_STABLE_SECONDS))
