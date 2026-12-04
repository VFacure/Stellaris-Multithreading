"""Watch a long Stellaris run without touching it, and keep what a crash or a hang leaves behind.

Usage (hidden, no console window; the .venv's pythonw.exe):
    .venv\\Scripts\\pythonw.exe tools\\run_watch.py --out <folder> [--pid <id>] [--stop-date 2275.01.01]

Every --interval seconds (30) it writes one row to <out>\\watch.csv: wall time, the in-game date, the newest
autosave's date beside it (a check on the memory date's calibration), CPU (percent of one
core, so 400 means four cores busy), working set and private bytes in MB, and whether the game's window responds.
<out>\\events.log gets one line per event: start, a hang (no response for more than --hang-seconds, 120), the end of
a hang, each autosave copied, the stop date reached, the game's exit and its exit code, each file collected.

- **The date** is read from the game's memory with the profiler's read-only clock (profiler/msp/game_clock.py: the
  process is opened for query and read, never for writing) on the 4.6.0 and 4.6.1 builds, and turned into a calendar
  date with the calibration of research's year logger. On another build, and before the first reading, the date is
  the newest autosave's.
- **Autosaves** written after the watcher started are copied from the save folder into <out>\\saves\\ as soon as
  they are complete (five seconds unchanged), before the game's rotation deletes them. tools' save timer may run at
  the same time: both only read the save folder.
- **On exit** (the game ends, or the stop date is reached) it copies stellaris_mt.log, stellaris_mt_script.log and any
  stellaris_mt_*.dmp written during the run from the game folder; the game's logs\\error.log and any crashes\\ folder
  made during the run from the game's Documents folder; and Windows' own dump of this process (CrashDumps), if any.
- It stops at the stop date or when the process ends, and never stops or signals the game.

Exit code 0 after a clean stop or exit, 1 when the game was not found (or had already ended), 2 on an argument error.
"""
from __future__ import annotations

import argparse
import csv
import ctypes
import os
import shutil
import sys
import time
from ctypes import wintypes
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "profiler"))
from msp import game_clock as gc  # noqa: E402

DOCUMENTS = Path(os.environ.get("USERPROFILE", "")) / "Documents" / "Paradox Interactive" / "Stellaris"
GAME_DIR = Path(r"D:\SteamLibrary\steamapps\common\Stellaris")
# The memory date is hours since an unverified epoch; hours // 24 minus this is the calendar day number
# (year * 360 + (month - 1) * 30 + day - 1). Calibrated on 4.6.1: 2260.02.03 = day 813632 at 63327312 hours.
DAY_OFFSET = 63327312 // 24 - 813632

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
SYNCHRONIZE = 0x00100000
STILL_ACTIVE = 259


def ymd(day: int) -> str:
    return f"{day // 360}.{(day % 360) // 30 + 1:02d}.{day % 30 + 1:02d}"


def parse_date(text: str) -> int:
    y, m, d = (int(p) for p in text.split("."))
    if not (1 <= m <= 12 and 1 <= d <= 30):
        raise ValueError(text)
    return gc.date_days(y, m, d)


class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD), ("PeakWorkingSetSize", ctypes.c_size_t),
                ("WorkingSetSize", ctypes.c_size_t), ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t), ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t), ("PagefileUsage", ctypes.c_size_t),
                ("PeakPagefileUsage", ctypes.c_size_t), ("PrivateUsage", ctypes.c_size_t)]


k32 = ctypes.WinDLL("kernel32", use_last_error=True)
u32 = ctypes.WinDLL("user32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.OpenProcess.restype = wintypes.HANDLE
k32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
k32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
k32.CloseHandle.argtypes = [wintypes.HANDLE]
k32.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS_EX), wintypes.DWORD]
WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
u32.EnumWindows.argtypes = [WNDENUMPROC, wintypes.LPARAM]
u32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
u32.IsWindowVisible.argtypes = [wintypes.HWND]
u32.IsHungAppWindow.argtypes = [wintypes.HWND]
u32.GetWindow.argtypes = [wintypes.HWND, wintypes.UINT]
u32.GetWindow.restype = wintypes.HWND


class Process:
    """A query-only handle (no write, terminate or debug rights)."""

    def __init__(self, pid: int):
        self.pid = pid
        self.handle = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, False, pid)
        if not self.handle:
            raise ctypes.WinError(ctypes.get_last_error())
        self._last = None  # (monotonic seconds, CPU seconds)

    def image(self) -> Path | None:
        size = wintypes.DWORD(1024)
        buf = ctypes.create_unicode_buffer(size.value)
        return Path(buf.value) if k32.QueryFullProcessImageNameW(self.handle, 0, buf, ctypes.byref(size)) else None

    def exit_code(self) -> int | None:
        code = wintypes.DWORD()
        if not k32.GetExitCodeProcess(self.handle, ctypes.byref(code)):
            return None
        return None if code.value == STILL_ACTIVE else code.value

    def cpu_percent(self) -> float | None:
        c, e, kern, user = (wintypes.FILETIME() for _ in range(4))
        if not k32.GetProcessTimes(self.handle, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kern), ctypes.byref(user)):
            return None
        cpu = ((kern.dwHighDateTime << 32 | kern.dwLowDateTime) + (user.dwHighDateTime << 32 | user.dwLowDateTime)) / 1e7
        now = time.monotonic()
        if self._last is not None and now - self._last[0] < 1.0:
            return None  # too short a window to mean anything; the baseline stays
        last, self._last = self._last, (now, cpu)
        if last is None:
            return None
        return 100.0 * (cpu - last[1]) / (now - last[0])

    def memory_mb(self) -> tuple[float, float] | tuple[None, None]:
        counters = PROCESS_MEMORY_COUNTERS_EX()
        counters.cb = ctypes.sizeof(counters)
        if not psapi.GetProcessMemoryInfo(self.handle, ctypes.byref(counters), counters.cb):
            return None, None
        return counters.WorkingSetSize / 2**20, counters.PrivateUsage / 2**20

    def responding(self) -> bool | None:
        """False when a visible top-level window of the process is hung; None when it has no visible window."""
        found: list[int] = []

        def visit(hwnd, _):
            owner = wintypes.DWORD()
            u32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
            if owner.value == self.pid and u32.IsWindowVisible(hwnd) and not u32.GetWindow(hwnd, 4):  # GW_OWNER
                found.append(hwnd)
            return True

        u32.EnumWindows(WNDENUMPROC(visit), 0)
        if not found:
            return None
        return not any(u32.IsHungAppWindow(h) for h in found)

    def close(self) -> None:
        if self.handle:
            k32.CloseHandle(self.handle)
            self.handle = None


class Watcher:
    def __init__(self, args: argparse.Namespace):
        self.args = args
        self.out = Path(args.out)
        self.saves_out = self.out / "saves"
        self.saves_out.mkdir(parents=True, exist_ok=True)
        self.started = time.time()
        self.stop_day = parse_date(args.stop_date)
        self.events = open(self.out / "events.log", "a", encoding="utf-8")
        new = not (self.out / "watch.csv").exists()
        self.csv_file = open(self.out / "watch.csv", "a", newline="", encoding="utf-8")
        self.csv = csv.writer(self.csv_file)
        if new:
            self.csv.writerow(["wall_time", "seconds", "date", "date_source", "newest_autosave", "cpu_percent",
                               "working_set_mb", "private_mb", "responding"])
        self.copied: set[str] = set()
        self.newest_save_day: int | None = None
        self.hung_since: float | None = None
        self.hang_reported = False

    def event(self, text: str) -> None:
        self.events.write(f"{datetime.now().isoformat(timespec='seconds')}  {text}\n")
        self.events.flush()

    def copy_autosaves(self) -> None:
        root = Path(self.args.save_root)
        try:
            found = list(root.rglob("autosave_*.sav"))
        except OSError:
            return
        for p in found:
            key = f"{p.parent.name}__{p.name}"
            if key in self.copied:
                continue
            try:
                mtime = p.stat().st_mtime
            except OSError:
                continue
            if mtime < self.started or time.time() - mtime < 5:
                continue
            try:
                shutil.copy2(p, self.saves_out / key)
            except OSError as error:
                self.event(f"autosave {key}: not copied ({error})")
                continue
            self.copied.add(key)
            date = gc.save_name_date(p.name)
            if date:
                day = gc.date_days(*date)
                self.newest_save_day = day if self.newest_save_day is None else max(self.newest_save_day, day)
            self.event(f"autosave copied: {key}")

    def collect(self, pid: int) -> None:
        """Copy what a run leaves behind; never fails the watcher."""
        dest = self.out / "collected"
        dest.mkdir(exist_ok=True)
        game_dir, docs = Path(self.args.game_dir), Path(self.args.documents)

        def take(src: Path, name: str | None = None) -> None:
            try:
                if src.is_dir():
                    shutil.copytree(src, dest / (name or src.name), dirs_exist_ok=True)
                else:
                    shutil.copy2(src, dest / (name or src.name))
                self.event(f"collected: {src}")
            except OSError as error:
                self.event(f"not collected: {src} ({error})")

        for name in ("stellaris_mt.log", "stellaris_mt_script.log"):
            if (game_dir / name).is_file():
                take(game_dir / name)
        for dump in sorted(game_dir.glob("stellaris_mt_*.dmp")):
            if dump.stat().st_mtime >= self.started:
                take(dump)
        if (docs / "logs" / "error.log").is_file():
            take(docs / "logs" / "error.log")
        crashes = docs / "crashes"
        if crashes.is_dir():
            for folder in sorted(crashes.iterdir()):
                try:
                    if folder.is_dir() and folder.stat().st_mtime >= self.started:
                        take(folder, "crashes__" + folder.name)
                except OSError:
                    pass
        wer = Path(self.args.crash_dumps)
        if wer.is_dir():
            for dump in wer.glob(f"*.{pid}.dmp"):
                take(dump)

    def run(self) -> int:
        try:
            return self._run()
        finally:
            self.events.close()
            self.csv_file.close()

    def _run(self) -> int:
        pid = self.args.pid or gc.find_game()
        if not pid:
            self.event("no running game found")
            return 1
        try:
            proc = Process(pid)
        except OSError as error:
            self.event(f"game {pid} cannot be opened for query: {error}")
            return 1
        if proc.exit_code() is not None:
            self.event(f"game {pid} has already exited")
            proc.close()
            return 1
        image = proc.image()
        clock_read = None
        if image is not None:
            try:
                clock = gc.GameClock.open(pid, image, Path(self.args.save_root))
                if clock.source == "memory":
                    clock_read = clock._read
            except OSError:
                clock_read = None
        self.event(f"watching pid {pid} ({image}); date from {'memory' if clock_read else 'autosaves'}; "
                   f"every {self.args.interval} s; stop at {ymd(self.stop_day)}; out {self.out}")
        proc.cpu_percent()  # the first sample only sets the baseline
        next_row = time.monotonic()
        t0 = next_row
        reason = "exit"
        while True:
            code = proc.exit_code()
            if code is not None:
                self.event(f"game exited, code {code} (0x{code:08X})")
                break
            self.copy_autosaves()
            now = time.monotonic()
            responding = proc.responding()
            if responding is False:
                if self.hung_since is None:
                    self.hung_since = now
                elif not self.hang_reported and now - self.hung_since > self.args.hang_seconds:
                    self.hang_reported = True
                    self.event(f"HANG: not responding for {now - self.hung_since:.0f} s")
            else:
                if self.hang_reported:
                    self.event(f"hang ended after {now - self.hung_since:.0f} s")
                self.hung_since, self.hang_reported = None, False
            if now >= next_row:
                next_row += self.args.interval
                day, source = None, ""
                if clock_read is not None:
                    try:
                        hours = clock_read()
                    except OSError:
                        hours = None
                    if hours:
                        day, source = hours // 24 - DAY_OFFSET, "memory"
                if day is None and self.newest_save_day is not None:
                    day, source = self.newest_save_day, "autosave"
                ws, private = proc.memory_mb()
                cpu = proc.cpu_percent()
                self.csv.writerow([datetime.now().isoformat(timespec="seconds"), f"{now - t0:.0f}",
                                   ymd(day) if day is not None else "", source,
                                   ymd(self.newest_save_day) if self.newest_save_day is not None else "",
                                   f"{cpu:.0f}" if cpu is not None else "", f"{ws:.0f}" if ws else "",
                                   f"{private:.0f}" if private else "",
                                   "" if responding is None else ("yes" if responding else "no")])
                self.csv_file.flush()
                if day is not None and day >= self.stop_day:
                    self.event(f"stop date reached: {ymd(day)} ({source})")
                    reason = "stop date"
                    break
            time.sleep(1)
        self.copy_autosaves()
        self.collect(pid)
        proc.close()
        self.event(f"watcher done ({reason})")
        return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--out", required=True, help="folder for watch.csv, events.log, saves and collected files")
    parser.add_argument("--pid", type=int, default=0, help="the game's process id (default: the running stellaris.exe)")
    parser.add_argument("--stop-date", default="2275.01.01", help="stop when the game reaches this date (Y.M.D)")
    parser.add_argument("--interval", type=float, default=30.0, help="seconds between rows (default 30)")
    parser.add_argument("--hang-seconds", type=float, default=120.0, help="no response longer than this is a hang")
    parser.add_argument("--save-root", default=str(DOCUMENTS / "save games"))
    parser.add_argument("--documents", default=str(DOCUMENTS), help="the game's Documents folder (logs, crashes)")
    parser.add_argument("--game-dir", default=str(GAME_DIR), help="the game folder (stellaris_mt.log, its dumps)")
    parser.add_argument("--crash-dumps", default=str(Path(os.environ.get("LOCALAPPDATA", "")) / "CrashDumps"))
    try:
        args = parser.parse_args(argv)
        parse_date(args.stop_date)
    except (SystemExit, ValueError):
        return 2
    return Watcher(args).run()


if __name__ == "__main__":
    sys.exit(main())
