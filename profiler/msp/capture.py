"""A guided capture: run the game's script profiler over a set number of game days and keep its logs.

The capture changes three of the user's files (the mod list, the main menu's Continue target and settings.txt, which
the game rewrites), so it backs them up first, checks the copies by hash, and puts them back at the end, even after
an error or Ctrl+C. It never types or clicks in the game: it prints numbered steps for a person or an assistant, and
watches the game's date and log files to know when each step is done.

Everything the capture touches outside its own folder (the game process, the clock, the operator, time) comes in
through `Environment`, so tests drive a whole capture with temp folders and a fake game.
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

from msp import game_clock, paths
from msp.game_clock import GameClock, file_sha256

USER_FILES = ("dlc_load.json", "continue_game.json", "settings.txt")
LOG_FILES = ("script_profiling.log", "script_profiling_summary.log")
SAVE_GAMES = "save games"

POLL_SECONDS = 10
# The game writes each log in one go when the profiler stops; a size unchanged this long means the write finished.
LOG_STABLE_SECONDS = 5
# Closing a heavily modded game can take minutes; past this the capture restores anyway and says the game is open.
EXIT_WAIT_SECONDS = 600
STARTED_SIGNAL = "started"


class CaptureError(Exception):
    """A problem the operator can act on; the message says what happened and what to do."""


class GameExited(Exception):
    """The game process went away before the profiler logs were written."""


@dataclass(frozen=True)
class SaveTarget:
    path: Path
    campaign: str            # the save's folder under "save games"
    stem: str                # the file name without .sav
    date: str                # "YYYY.MM.DD" from the file name, or "" if it has none

    @property
    def folder(self) -> Path:
        return self.path.parent


@dataclass(frozen=True)
class BackedUpFile:
    original: Path
    copy: Path | None        # None: the file did not exist, so restoring removes it
    sha256: str | None


@dataclass(frozen=True)
class Plan:
    documents: Path
    game: Path
    save: SaveTarget
    days: int
    out: Path
    dlc_load: Path | None = None


@dataclass
class Environment:
    """The outside world of a capture. `default_environment()` is the real one."""

    launch: Callable[[Path], None]                       # start the game from its folder
    find_game: Callable[[], int | None]                  # id of the running game, or None
    open_clock: Callable[[int, Path, Path, int | None], GameClock]
    wait_for_start: Callable[[Path, Callable[[], int | None]], None]   # operator says the profiler is on
    sleep: Callable[[float], None] = time.sleep
    monotonic: Callable[[], float] = time.monotonic
    alert: Callable[[], None] = lambda: None
    say: Callable[[str], None] = print
    copy_file: Callable[[Path, Path], object] = shutil.copyfile


@dataclass
class Outcome:
    complete: bool = False
    days_measured: int | None = None
    clock_source: str | None = None
    exe_sha256: str | None = None
    logs: list[str] = field(default_factory=list)


def add_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--save", required=True, type=Path, help="the save to load (use a copy)")
    parser.add_argument("--days", required=True, type=_positive_int, help="game days to profile")
    parser.add_argument("--dlc-load", type=Path, help="a dlc_load.json to use for this capture only")
    parser.add_argument("--out", type=Path, help="the capture folder (default captures/<YYYY-MM-DD_HHMM>)")
    parser.add_argument("--no-analyze", action="store_true", help="collect the logs without running analyze")


def run(args: argparse.Namespace) -> int:
    # Line buffering, so a capture run in the background with its output sent to a file shows its progress as it
    # happens; errors="replace", so a path the console code page cannot show never stops the capture.
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace", line_buffering=True)
    try:
        documents = paths.documents_dir()
        game = paths.game_dir()
        save = resolve_save(documents, args.save)
        if args.dlc_load is not None and not args.dlc_load.is_file():
            raise CaptureError(f"The mod list {args.dlc_load} does not exist.")
        out = args.out or Path("captures") / datetime.datetime.now().strftime("%Y-%m-%d_%H%M")
        plan = Plan(documents, game, save, args.days, out, args.dlc_load)
        code = capture(plan, default_environment())
    except (CaptureError, FileNotFoundError) as error:
        print(f"\nCapture stopped: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nCapture interrupted.", file=sys.stderr)
        return 130
    if code == 0 and not args.no_analyze:
        return analyze_capture(plan)
    return code


def capture(plan: Plan, env: Environment) -> int:
    """Run one capture. Returns 0 when both logs were collected, 1 when the game exited before writing them.

    The user's files are restored in a `finally`, so an exception or Ctrl+C anywhere after the backup still puts
    them back; it then propagates to the caller.
    """
    say = env.say
    if env.find_game() is not None:
        raise CaptureError("Stellaris is already running. Close it, then run the capture again.")
    out = plan.out.resolve()
    if out.exists() and any(out.iterdir()):
        raise CaptureError(f"The capture folder {out} is not empty. Pick another --out.")

    say(f"[1] Save: {plan.save.path}")
    say(f"    Capture folder: {out}")
    out.mkdir(parents=True, exist_ok=True)

    say("[2] Backing up dlc_load.json, continue_game.json and settings.txt")
    backups = back_up(plan.documents, out / "backup", env.copy_file)
    say(f"    Backups checked by hash in {out / 'backup'}")
    saves_before = _file_names(plan.save.folder)
    started_at = None
    outcome = Outcome()
    restore_problems: list[str] = []
    new_saves: list[str] = []
    try:
        mod_list = plan.dlc_load or plan.documents / "dlc_load.json"
        if plan.dlc_load is not None:
            _replace(env.copy_file, plan.dlc_load, plan.documents / "dlc_load.json")
            say(f"[3] Mod list for this capture: {plan.dlc_load}")
        else:
            say("[3] Mod list: your current dlc_load.json")
        if mod_list.is_file():
            env.copy_file(mod_list, out / "dlc_load.json")
        write_continue_game(plan.documents / "continue_game.json", plan.save)
        say(f"    The main menu's Continue now points at {plan.save.campaign}/{plan.save.stem}")

        logs_before = {name: _stat(plan.documents / "logs" / name) for name in LOG_FILES}
        say("[4] Noted the current profiler logs, so the new ones can be told apart")

        say("[5] Starting Stellaris")
        env.launch(plan.game)
        for line in GAME_STEPS:
            say(line)
        say("[6] When the console says \"Script Profiler started\", signal this capture.")
        env.wait_for_start(out / STARTED_SIGNAL, env.find_game)
        pid = env.find_game()
        if pid is None:
            raise GameExited
        started_at = _now_text()
        clock = env.open_clock(pid, plan.game / "stellaris.exe", plan.save.folder, _save_days(plan.save))
        outcome.clock_source = clock.source
        outcome.exe_sha256 = clock.exe_sha256
        say(f"    Profiler on. Reading the game date from {_describe_source(clock.source)}.")
        say(f"[7] Watching the game for {plan.days} game days")
        try:
            outcome.complete, outcome.days_measured = watch(plan, env, clock, logs_before)
        finally:
            clock.close()
        if not outcome.complete:
            say("    The game exited before the profiler logs were written (a crash or an early quit).")

        outcome.logs = collect_logs(plan.documents / "logs", out / "logs", logs_before, env.copy_file)
        say(f"[8] Copied {', '.join(outcome.logs) or 'no logs'} to {out / 'logs'}")

        say("[9] Close Stellaris now (main menu > Quit). Your files are restored once it has closed.")
        if not wait_for_exit(env):
            say("    Stellaris is still running; restoring now. It may rewrite settings.txt when it closes.")
    except GameExited:
        say("    Stellaris is not running; it exited or crashed before the profiler was stopped.")
        outcome.logs = collect_logs(plan.documents / "logs", out / "logs", logs_before, env.copy_file)
    finally:
        say("    Restoring your files")
        restore_problems = restore(backups, env.copy_file)
        for problem in restore_problems:
            say(f"    NOT RESTORED: {problem}")
        if not restore_problems:
            say("    Your files are restored and match their backups by hash.")
        new_saves = sorted(_file_names(plan.save.folder) - saves_before)
        if new_saves:
            say(f"    The game wrote new files in {plan.save.folder} (left in place): {', '.join(new_saves)}")

    write_record(out / "capture.json", plan, outcome, backups, started_at, new_saves, restore_problems)
    if restore_problems:
        raise CaptureError(f"Some files were not restored; their backups are in {out / 'backup'}.")
    if not outcome.complete:
        return 1
    say(f"    Capture complete: {outcome.days_measured} game days measured.")
    return 0


GAME_STEPS = (
    "    In the game:",
    "    a. Wait for the main menu, then click Continue. If Continue is missing or names another save (some mods",
    "       replace the main menu), use Load Game and pick the save named above.",
    "    b. When the save has loaded, open the console. The key depends on the keyboard layout: ` on US,",
    "       ' on Brazilian ABNT; other layouts differ (see the game's controls settings).",
    "    c. Type script_profiler and press Enter. The console answers \"Script Profiler started\". It also warns that",
    "       debug commands disable achievements for this game. Close the console.",
    "    d. Set the fastest speed and unpause. Do not open menus or run other console commands while it runs.",
)

STOP_STEPS = (
    "    a. Pause the game. While profiling it reads the keyboard only between game days and can look frozen;",
    "       give each key press a few seconds, and do not close it until the logs are written.",
    "    b. Open the console, type script_profiler and press Enter. It answers \"Script Profiler off, dumping data...\".",
    "    The capture continues by itself once both log files are written; no signal is needed.",
)


def watch(plan: Plan, env: Environment, clock: GameClock, logs_before: dict) -> tuple[bool, int | None]:
    """Poll the clock and the logs until both logs are rewritten or the game exits.

    Returns (logs written, days measured). The logs, not the day count, end the capture: the operator may stop the
    profiler a little early or late, and the days measured are read when the logs appear.
    """
    logs = LogWatch(plan.documents / "logs", logs_before)
    announced = False
    last_shown = None
    days = None
    while True:
        env.sleep(POLL_SECONDS)
        reading = clock.days_since_start()
        if reading is not None:
            days = reading
        if logs.written(env.monotonic()):
            return True, days
        if env.find_game() is None:
            # The game can quit right after dumping; logs on disk count even if they were not seen settling.
            return logs.written(None), days
        if days != last_shown:
            env.say(f"    day {days if days is not None else '?'} of {plan.days}")
            last_shown = days
        if not announced and days is not None and days >= plan.days:
            announced = True
            env.alert()
            env.say("")
            env.say(f"*** {plan.days} GAME DAYS HAVE PASSED: STOP THE PROFILER NOW ***")
            for line in STOP_STEPS:
                env.say(line)


class LogWatch:
    """Both profiler logs rewritten since the capture began, and not growing."""

    def __init__(self, folder: Path, before: dict):
        self._folder = folder
        self._before = before
        self._seen: tuple | None = None
        self._seen_at = 0.0

    def written(self, now: float | None) -> bool:
        """True once both logs are newer than at the start and unchanged for LOG_STABLE_SECONDS.

        `now=None` skips the settling check, for when the game has exited and nothing can write them any more.
        """
        stats = tuple(_stat(self._folder / name) for name in LOG_FILES)
        if not all(_is_newer(stat, self._before[name]) for stat, name in zip(stats, LOG_FILES)):
            return False
        if now is None:
            return True
        if stats != self._seen:
            self._seen, self._seen_at = stats, now
            return False
        return now - self._seen_at >= LOG_STABLE_SECONDS


def resolve_save(documents: Path, save: Path) -> SaveTarget:
    """The save, checked to be a .sav file directly in a campaign folder under <documents>/save games."""
    path = save.resolve()
    if not path.is_file():
        raise CaptureError(f"The save {save} does not exist.")
    if path.suffix.lower() != ".sav":
        raise CaptureError(f"{save} is not a .sav file.")
    save_games = (documents / SAVE_GAMES).resolve()
    if path.parent.parent != save_games:
        raise CaptureError(f"The save must be in a campaign folder inside {save_games}; the game loads only those.")
    date = game_clock.save_name_date(path.name)
    return SaveTarget(path, path.parent.name, path.stem, "%04d.%02d.%02d" % date if date else "")


def back_up(documents: Path, backup_dir: Path, copy_file=shutil.copyfile) -> list[BackedUpFile]:
    """Copy each user file into backup_dir and check the copy by hash.

    Raises CaptureError on any mismatch, before anything is changed, because a capture whose backup is wrong could
    not put the user's files back.
    """
    backup_dir.mkdir(parents=True, exist_ok=True)
    backups = []
    for name in USER_FILES:
        original = documents / name
        if not original.is_file():
            backups.append(BackedUpFile(original, None, None))
            continue
        digest = file_sha256(original)
        copy = backup_dir / name
        copy_file(original, copy)
        if file_sha256(copy) != digest:
            raise CaptureError(f"The backup of {original} does not match the original; nothing was changed.")
        backups.append(BackedUpFile(original, copy, digest))
    return backups


def restore(backups: list[BackedUpFile], copy_file=shutil.copyfile) -> list[str]:
    """Put each backed-up file back and check it by hash. Returns the problems; an empty list means all restored.

    A backup that no longer matches its recorded hash is never copied over the user's file: a damaged backup would
    destroy the file it was meant to protect.
    """
    problems = []
    for backup in backups:
        original = backup.original
        try:
            if backup.copy is None:
                # It did not exist before the capture; removing it returns the folder to how it was.
                if original.exists():
                    original.unlink()
                continue
            if file_sha256(backup.copy) != backup.sha256:
                problems.append(f"{original}: its backup {backup.copy} changed since it was made")
                continue
            if original.is_file() and file_sha256(original) == backup.sha256:
                continue
            _replace(copy_file, backup.copy, original)
            if file_sha256(original) != backup.sha256:
                problems.append(f"{original}: the restored file does not match its backup {backup.copy}")
        except OSError as error:
            problems.append(f"{original}: {error}")
    return problems


def write_continue_game(target: Path, save: SaveTarget) -> None:
    """Point the main menu's Continue at the save, in the game's own layout: tab-indented JSON, no BOM."""
    fields = {"title": f"{SAVE_GAMES}/{save.campaign}/{save.stem}", "desc": save.campaign, "date": save.date}
    body = ",\n".join(f"\t{json.dumps(key)}:\t{json.dumps(value, ensure_ascii=False)}" for key, value in fields.items())
    target.write_bytes(("{\n" + body + "\n}\n").encode("utf-8"))


def collect_logs(logs_dir: Path, dest: Path, before: dict, copy_file=shutil.copyfile) -> list[str]:
    """Copy the logs written since the capture began; an older log belongs to another run and is left out."""
    copied = []
    for name in LOG_FILES:
        source = logs_dir / name
        if _is_newer(_stat(source), before[name]):
            dest.mkdir(parents=True, exist_ok=True)
            copy_file(source, dest / name)
            copied.append(name)
    return copied


def wait_for_exit(env: Environment) -> bool:
    """True once the game is gone; False if it is still running after EXIT_WAIT_SECONDS."""
    deadline = env.monotonic() + EXIT_WAIT_SECONDS
    while env.find_game() is not None:
        if env.monotonic() >= deadline:
            return False
        env.sleep(POLL_SECONDS)
    return True


def write_record(target: Path, plan: Plan, outcome: Outcome, backups: list[BackedUpFile], started_at: str | None,
                 new_saves: list[str], restore_problems: list[str]) -> None:
    mod_list = plan.out / "dlc_load.json"
    record = {
        "save": str(plan.save.path),
        "mod_list": str(mod_list) if mod_list.is_file() else None,
        "enabled_mods": _enabled_mods(mod_list),
        "days_requested": plan.days,
        "days_measured": outcome.days_measured,
        "clock_source": outcome.clock_source,
        "complete": outcome.complete,
        "started_at": started_at,
        "ended_at": _now_text(),
        "game_exe_sha256": outcome.exe_sha256,
        "logs": outcome.logs,
        "backed_up": {b.original.name: b.sha256 for b in backups},
        "restored": not restore_problems,
        "restore_problems": restore_problems,
        "new_save_files": new_saves,
    }
    target.write_text(json.dumps(record, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def analyze_capture(plan: Plan) -> int:
    """Run analyze on the capture's logs, mod list and measured days."""
    record = json.loads((plan.out / "capture.json").read_text(encoding="utf-8"))
    argv = ["analyze", "--logs", str(plan.out / "logs"), "--documents", str(plan.documents),
            "--game", str(plan.game), "--out", str(plan.out / "report")]
    if record["mod_list"]:
        argv += ["--dlc-load", record["mod_list"]]
    if record["days_measured"]:
        argv += ["--days", str(record["days_measured"])]
    print("[10] Analyzing the logs")
    try:
        from msp import cli
        main = cli.main
    except (ImportError, AttributeError):
        print("     The analysis is not available here. Run:")
        print("     python -m msp " + subprocess.list2cmdline(argv))
        return 0
    return main(argv)


def default_environment() -> Environment:
    def launch(game: Path) -> None:
        subprocess.Popen([str(game / "stellaris.exe")], cwd=game)

    return Environment(
        launch=launch,
        find_game=game_clock.find_game,
        open_clock=GameClock.open,
        wait_for_start=wait_for_operator,
        alert=_beep,
    )


def wait_for_operator(signal_file: Path, find_game: Callable[[], int | None]) -> None:
    """Enter in an interactive terminal; otherwise the signal file, so an assistant without a terminal can answer."""
    # On Windows the NUL device reports itself as a terminal, so isatty() alone is not proof that anyone can press
    # Enter: an end of input falls through to the signal file.
    if sys.stdin is not None and sys.stdin.isatty():
        try:
            input("    Press Enter here once the profiler is started. ")
            return
        except EOFError:
            print()
    print(f"    No interactive terminal: create the file {signal_file} once the profiler is started")
    print(f"    (for example: type nul > \"{signal_file}\").")
    while not signal_file.exists():
        if find_game() is None:
            raise GameExited
        time.sleep(1)


def _beep() -> None:
    try:
        import winsound
    except ImportError:
        return
    for _ in range(3):
        winsound.Beep(880, 300)


def _replace(copy_file, source: Path, target: Path) -> None:
    """Copy through a temporary file and rename, so the target is never left half-written."""
    temporary = target.with_name(target.name + ".msp-tmp")
    copy_file(source, temporary)
    os.replace(temporary, target)


def _stat(path: Path) -> tuple[int, int] | None:
    try:
        stat = path.stat()
    except OSError:
        return None
    return stat.st_mtime_ns, stat.st_size


def _is_newer(stat: tuple[int, int] | None, before: tuple[int, int] | None) -> bool:
    # The game creates both logs empty when it starts, so only a non-empty rewrite is the profiler's dump.
    return stat is not None and stat[1] > 0 and (before is None or stat[0] > before[0])


def _file_names(folder: Path) -> set[str]:
    try:
        return {entry.name for entry in folder.iterdir()}
    except OSError:
        return set()


def _save_days(save: SaveTarget) -> int | None:
    date = game_clock.save_name_date(save.path.name)
    return game_clock.date_days(*date) if date else None


def _enabled_mods(mod_list: Path) -> list[str] | None:
    try:
        return json.loads(mod_list.read_text(encoding="utf-8-sig")).get("enabled_mods")
    except (OSError, ValueError, AttributeError):
        return None


def _describe_source(source: str) -> str:
    if source == "memory":
        return "the game's memory (read-only)"
    return "autosave file names; progress moves only when the game autosaves"


def _now_text() -> str:
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")


def _positive_int(text: str) -> int:
    value = int(text)
    if value <= 0:
        raise argparse.ArgumentTypeError("must be a positive number of days")
    return value
