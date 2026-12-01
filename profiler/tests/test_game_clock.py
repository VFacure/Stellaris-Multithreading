"""Game clock tests: calendar arithmetic, autosave reading, source choice, and the read-only memory plumbing.

The memory test reads this test process's own memory, so it needs Windows but not the game.
"""

import ctypes
import os
import shutil
import sys
import tempfile
import time
import unittest
from pathlib import Path

from msp.game_clock import (DateLocation, GameClock, ProcessMemory, date_days, elapsed_days, find_pids,
                            newest_autosave_days, read_hours, save_name_date)


class CalendarTest(unittest.TestCase):
    def test_calendar_with_real_month_lengths_miscounts_days(self):
        self.assertEqual(date_days(2200, 1, 1), 2200 * 360)
        self.assertEqual(date_days(2201, 1, 1) - date_days(2200, 12, 30), 1)
        self.assertEqual(date_days(2200, 3, 1) - date_days(2200, 2, 1), 30)

    def test_partial_days_round_up_or_go_negative(self):
        self.assertEqual(elapsed_days(100, 100 + 47), 1)
        self.assertEqual(elapsed_days(-30, -30 + 24 * 360), 360)

    def test_save_names_without_a_valid_date_give_a_date(self):
        self.assertEqual(save_name_date("autosave_2261.01.01.sav"), (2261, 1, 1))
        self.assertEqual(save_name_date("2200.01.02.sav"), (2200, 1, 2))
        self.assertIsNone(save_name_date("my_empire.sav"))
        self.assertIsNone(save_name_date("autosave_2261.13.01.sav"))


class AutosaveTest(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.folder, ignore_errors=True)

    def touch(self, name: str, mtime: float) -> Path:
        path = self.folder / name
        path.write_text("save\n")
        os.utime(path, (mtime, mtime))
        return path

    def test_autosaves_from_earlier_play_count_as_progress(self):
        opened = time.time()
        self.touch("autosave_2300.01.01.sav", opened - 3600)
        self.touch("autosave_2250.05.01.sav", opened + 1)
        self.touch("autosave_2250.04.01.sav", opened + 2)
        self.touch("2251.01.01.sav", opened + 3)
        self.assertEqual(newest_autosave_days(self.folder, opened), date_days(2250, 5, 1))

    def test_unknown_build_reads_memory_instead_of_autosaves(self):
        exe = self.folder / "stellaris.exe"
        exe.write_bytes(b"not a known build")
        clock = GameClock.open(os.getpid(), exe, self.folder, start_days=date_days(2250, 3, 15))
        self.assertEqual(clock.source, "autosave")
        self.assertIsNone(clock.days_since_start())
        self.touch("autosave_2250.06.15.sav", time.time() + 5)
        self.assertEqual(clock.days_since_start(), 90)


@unittest.skipUnless(sys.platform == "win32", "reads process memory through the Windows API")
class MemoryTest(unittest.TestCase):
    def test_pointer_chain_or_module_base_read_wrong(self):
        location = DateLocation(rva=0x40, offset=0xC0)
        target = (ctypes.c_ubyte * 0x100)()
        ctypes.c_int32.from_address(ctypes.addressof(target) + location.offset).value = -123456
        pointer = ctypes.c_uint64(ctypes.addressof(target))
        fake_base = ctypes.addressof(pointer) - location.rva

        memory = ProcessMemory(os.getpid())
        try:
            get_module = ctypes.WinDLL("kernel32").GetModuleHandleW
            get_module.restype = ctypes.c_void_p
            self.assertEqual(memory.module_base, get_module(None))
            self.assertEqual(read_hours(memory, fake_base, location), -123456)
            pointer.value = 0
            self.assertIsNone(read_hours(memory, fake_base, location))
        finally:
            memory.close()

    def test_own_process_not_found_by_name(self):
        name = Path(sys.executable).name
        self.assertIn(os.getpid(), find_pids(name.upper()))


if __name__ == "__main__":
    unittest.main()
