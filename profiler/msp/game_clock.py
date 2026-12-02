"""How many game days have passed in the running game, read without changing it.

Two sources, best first:

- **Memory.** For a Stellaris build whose executable hash is in KNOWN_BUILDS, the date is a signed 32-bit count of
  hours behind a pointer in the executable's data. The process is opened with query and read rights only, never
  write rights, so the reader cannot change the game. The hours' epoch is not verified, so only differences are used.
- **Autosaves.** Any build writes autosave_YYYY.MM.DD.sav into the campaign's save folder, as often as the player's
  settings say (monthly, every six months or yearly). The newest one written since the clock opened gives the date,
  so this source lags the game by up to one autosave interval.

The Stellaris calendar has 12 months of 30 days, so a year is 360 days.
"""

from __future__ import annotations

import ctypes
import hashlib
import re
import struct
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

GAME_PROCESS = "stellaris.exe"

HOURS_PER_DAY = 24
DAYS_PER_MONTH = 30
DAYS_PER_YEAR = 360


@dataclass(frozen=True)
class DateLocation:
    """The date is the int32 at [[module_base + rva] + offset]."""

    rva: int
    offset: int


# Executable SHA-256 -> where that build keeps the date. A build not listed here falls back to autosaves, because a
# guessed address on another build would read an unrelated number and report it as days.
KNOWN_BUILDS: dict[str, DateLocation] = {
    # Stellaris 4.6.0
    "6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c": DateLocation(rva=0x3340908, offset=0xC0),
    # Stellaris 4.6.1: the game state global and its date field, as the multithreading project's reviewed 4.6.1
    # manifest records them (weekly_ai.game_state_global_rva, date_offset).
    "9b78ebc26d2a11e08a9d19bd158cae23e3b01797eb96505c775311f375948c8f": DateLocation(rva=0x334C990, offset=0xC0),
}

# A date in a save's file name, as the game writes it: autosave_2261.01.01.sav or 2200.01.02.sav.
_SAVE_DATE = re.compile(r"(\d{4})\.(\d{2})\.(\d{2})\.sav$", re.IGNORECASE)
_AUTOSAVE = re.compile(r"^autosave_\d{4}\.\d{2}\.\d{2}\.sav$", re.IGNORECASE)


def date_days(year: int, month: int, day: int) -> int:
    """Days since 0000.01.01 on the Stellaris calendar."""
    return year * DAYS_PER_YEAR + (month - 1) * DAYS_PER_MONTH + (day - 1)


def elapsed_days(start_hours: int, now_hours: int) -> int:
    """Whole game days between two memory readings."""
    return (now_hours - start_hours) // HOURS_PER_DAY


def _days_between(start_days: int, now_days: int) -> int:
    return now_days - start_days


def save_name_date(name: str) -> tuple[int, int, int] | None:
    """The (year, month, day) in a save's file name, or None if the name carries no date."""
    match = _SAVE_DATE.search(name)
    if match is None:
        return None
    year, month, day = (int(part) for part in match.groups())
    if not (1 <= month <= 12 and 1 <= day <= DAYS_PER_MONTH):
        return None
    return year, month, day


def newest_autosave_days(save_folder: Path, written_since: float) -> int | None:
    """The latest date among the autosaves written at or after `written_since` (epoch seconds), in days.

    Older autosaves are ignored: the folder keeps autosaves from earlier play, which can be later in game time than
    the save the capture loaded.
    """
    newest = None
    try:
        entries = list(save_folder.iterdir())
    except OSError:
        return None
    for entry in entries:
        if not _AUTOSAVE.match(entry.name):
            continue
        try:
            if entry.stat().st_mtime < written_since:
                continue
        except OSError:
            continue
        date = save_name_date(entry.name)
        if date is not None:
            days = date_days(*date)
            newest = days if newest is None else max(newest, days)
    return newest


def file_sha256(path: Path) -> str:
    with open(path, "rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


class GameClock:
    """Game days since the clock's start reading.

    `read` returns the current reading in the source's own units, or None while it cannot be read (the game is on
    the main menu, no autosave has been written yet). `elapsed(start, now)` turns two readings into days.
    """

    def __init__(self, source: str, read: Callable[[], int | None], elapsed: Callable[[int, int], int],
                 start: int | None, exe_sha256: str | None = None, close: Callable[[], None] | None = None):
        self.source = source
        self.exe_sha256 = exe_sha256
        self._read = read
        self._elapsed = elapsed
        self._start = start
        self._close = close

    @classmethod
    def open(cls, pid: int, exe_path: Path, save_folder: Path, start_days: int | None = None) -> "GameClock":
        """Memory for a known build, autosaves otherwise. Takes its start reading now.

        `start_days` is the loaded save's date in days, when its name has one; the autosave source measures from it.
        Without it, the first autosave written becomes the start, and the days before it are not counted.
        """
        exe_sha256 = file_sha256(exe_path)
        location = KNOWN_BUILDS.get(exe_sha256)
        if location is not None and sys.platform == "win32":
            try:
                memory = ProcessMemory(pid)
            except OSError:
                memory = None
            if memory is not None:
                def read() -> int | None:
                    return read_hours(memory, memory.module_base, location)
                return cls("memory", read, elapsed_days, read(), exe_sha256, memory.close)
        opened_at = time.time()
        return cls("autosave", lambda: newest_autosave_days(save_folder, opened_at), _days_between, start_days,
                   exe_sha256)

    def days_since_start(self) -> int | None:
        now = self._read()
        if now is None:
            return None
        if self._start is None:
            self._start = now
        return self._elapsed(self._start, now)

    def close(self) -> None:
        if self._close is not None:
            self._close()
            self._close = None


def read_hours(memory: "ProcessMemory", module_base: int, location: DateLocation) -> int | None:
    """Follow [[module_base + rva] + offset] and read the int32 there; None if any step is unreadable or null."""
    pointer_bytes = memory.read(module_base + location.rva, 8)
    if pointer_bytes is None:
        return None
    (pointer,) = struct.unpack("<Q", pointer_bytes)
    if pointer == 0:
        return None
    hours_bytes = memory.read(pointer + location.offset, 4)
    if hours_bytes is None:
        return None
    (hours,) = struct.unpack("<i", hours_bytes)
    return hours


# Rights for reading another process's memory and listing its modules; write rights are never requested.
PROCESS_QUERY_INFORMATION = 0x0400
PROCESS_VM_READ = 0x0010
LIST_MODULES_ALL = 0x03
TH32CS_SNAPPROCESS = 0x00000002
MAX_PATH = 260


class ProcessMemory:
    """A read-only handle to a process: its main module's base address and reads of its memory."""

    def __init__(self, pid: int):
        from ctypes import wintypes

        self._kernel32 = _kernel32()
        psapi = ctypes.WinDLL("psapi", use_last_error=True)
        psapi.EnumProcessModulesEx.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.HMODULE), wintypes.DWORD,
                                               ctypes.POINTER(wintypes.DWORD), wintypes.DWORD]
        psapi.EnumProcessModulesEx.restype = wintypes.BOOL

        handle = self._kernel32.OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
        if not handle:
            raise ctypes.WinError(ctypes.get_last_error())
        self._handle = handle
        # The first module the process lists is its executable.
        modules = (wintypes.HMODULE * 1)()
        needed = wintypes.DWORD()
        if not psapi.EnumProcessModulesEx(handle, modules, ctypes.sizeof(modules), ctypes.byref(needed),
                                          LIST_MODULES_ALL) or not modules[0]:
            error = ctypes.WinError(ctypes.get_last_error())
            self.close()
            raise error
        self.module_base: int = modules[0]

    def read(self, address: int, size: int) -> bytes | None:
        buffer = ctypes.create_string_buffer(size)
        done = ctypes.c_size_t()
        ok = self._kernel32.ReadProcessMemory(self._handle, ctypes.c_void_p(address), buffer, size,
                                              ctypes.byref(done))
        if not ok or done.value != size:
            return None
        return buffer.raw

    def close(self) -> None:
        if self._handle:
            self._kernel32.CloseHandle(self._handle)
            self._handle = None


def find_pids(image_name: str = GAME_PROCESS) -> list[int]:
    """Ids of the running processes whose executable file name is `image_name` (case-insensitive)."""
    from ctypes import wintypes

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.c_size_t),
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", wintypes.LONG),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * MAX_PATH),
        ]

    kernel32 = _kernel32()
    entry_pointer = ctypes.POINTER(PROCESSENTRY32W)
    kernel32.Process32FirstW.argtypes = [wintypes.HANDLE, entry_pointer]
    kernel32.Process32NextW.argtypes = [wintypes.HANDLE, entry_pointer]
    snapshot = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if snapshot is None or snapshot == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        wanted = image_name.lower()
        pids = []
        more = kernel32.Process32FirstW(snapshot, ctypes.byref(entry))
        while more:
            if entry.szExeFile.lower() == wanted:
                pids.append(entry.th32ProcessID)
            more = kernel32.Process32NextW(snapshot, ctypes.byref(entry))
        return pids
    finally:
        kernel32.CloseHandle(snapshot)


def find_game() -> int | None:
    """The id of a running Stellaris, or None."""
    pids = find_pids(GAME_PROCESS)
    return pids[0] if pids else None


def _kernel32():
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.ReadProcessMemory.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.LPVOID, ctypes.c_size_t,
                                           ctypes.POINTER(ctypes.c_size_t)]
    kernel32.ReadProcessMemory.restype = wintypes.BOOL
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL
    kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    return kernel32
