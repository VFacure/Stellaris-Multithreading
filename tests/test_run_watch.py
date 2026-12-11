"""tools/run_watch.py against a stand-in game: a hidden child process and stand-in save, log and crash folders.

1. The stop date: autosaves appear; each is copied once it is complete, rows are written, and the 2275.01.01
   autosave stops the watcher, which collects the logs, the run's dump and crash folder (and not older ones).
2. An exit: the stand-in game ends; the watcher records its exit code and collects Windows' dump of that process.
3. No game: exit code 1. A bad date: exit code 2.
Every process is started without a window.
"""
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import run_watch  # noqa: E402

CREATE_NO_WINDOW = 0x08000000
failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print(f"FAIL: {what}")


def stand_in(seconds, code=0):
    return subprocess.Popen([sys.executable, "-c", f"import time,sys; time.sleep({seconds}); sys.exit({code})"],
                            creationflags=CREATE_NO_WINDOW)


def folders(base: Path):
    saves = base / "save games" / "campaign_1"
    docs = base / "docs"
    game = base / "game"
    wer = base / "CrashDumps"
    for p in (saves, docs / "logs", docs / "crashes" / "old_crash", game, wer):
        p.mkdir(parents=True, exist_ok=True)
    old = time.time() - 3600
    (docs / "logs" / "error.log").write_text("error log\n")
    os.utime(docs / "crashes" / "old_crash", (old, old))
    (game / "stellaris_mt.log").write_text("loader 1.0\n")
    (game / "stellaris_mt_old.dmp").write_bytes(b"old")
    os.utime(game / "stellaris_mt_old.dmp", (old, old))
    old_save = saves / "autosave_2199.12.01.sav"
    old_save.write_bytes(b"old save")
    os.utime(old_save, (old, old))
    return saves.parent, docs, game, wer


def run(argv):
    result = {}
    t = threading.Thread(target=lambda: result.setdefault("code", run_watch.main(argv)), daemon=True)
    t.start()
    return t, result


def write_save(folder: Path, name: str):
    (folder / name).write_bytes(b"save " + name.encode())


def main():
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        save_root, docs, game, wer = folders(base)
        out = base / "out1"
        proc = stand_in(120)
        try:
            argv = ["--out", str(out), "--pid", str(proc.pid), "--interval", "1", "--save-root", str(save_root),
                    "--documents", str(docs), "--game-dir", str(game), "--crash-dumps", str(wer)]
            t, result = run(argv)
            time.sleep(1.5)
            write_save(save_root / "campaign_1", "autosave_2210.01.01.sav")
            (docs / "crashes" / "run_crash").mkdir()
            (docs / "crashes" / "run_crash" / "exception.txt").write_text("crash")
            (game / "stellaris_mt_heap.dmp").write_bytes(b"dump")
            time.sleep(7)
            write_save(save_root / "campaign_1", "autosave_2275.01.01.sav")
            t.join(30)
            check(not t.is_alive(), "the stop date ends the watcher")
            check(result.get("code") == 0, "a stop at the stop date exits 0")
            check(proc.poll() is None, "the watcher never stops the game")
        finally:
            proc.kill()
            proc.wait()
        events = (out / "events.log").read_text()
        rows = (out / "watch.csv").read_text().splitlines()
        check("date from autosaves" in events, "a build without a known clock reads the date from autosaves")
        check("autosave copied: campaign_1__autosave_2210.01.01.sav" in events, "the first autosave copied")
        check("stop date reached: 2275.01.01 (autosave)" in events, "the stop date event")
        check((out / "saves" / "campaign_1__autosave_2275.01.01.sav").is_file(), "the last autosave copied")
        check(not (out / "saves" / "campaign_1__autosave_2199.12.01.sav").exists(), "an autosave from before is left")
        check(len(rows) >= 5 and rows[0].startswith("wall_time,"), "rows every interval")
        check(any(",2210.01.01,autosave," in r for r in rows), "a row carries the autosave's date")
        check(all(r.split(",")[6] for r in rows[2:]), "the working set on every row")
        check(rows[0].split(",")[4] == "newest_autosave", "the autosave date column")
        c = out / "collected"
        check((c / "stellaris_mt.log").is_file() and (c / "error.log").is_file(), "the logs collected")
        check((c / "stellaris_mt_heap.dmp").is_file() and not (c / "stellaris_mt_old.dmp").exists(),
              "the run's dump collected, the older one left")
        check((c / "crashes__run_crash" / "exception.txt").is_file() and not (c / "crashes__old_crash").exists(),
              "the run's crash folder collected, the older one left")

        # 2. The game exits with a code; Windows' dump of that process is collected.
        out2 = base / "out2"
        proc = stand_in(3, code=0xC0000374 - (1 << 32))
        (wer / f"stellaris.exe.{proc.pid}.dmp").write_bytes(b"wer")
        argv = ["--out", str(out2), "--pid", str(proc.pid), "--interval", "1", "--save-root", str(save_root),
                "--documents", str(docs), "--game-dir", str(game), "--crash-dumps", str(wer)]
        t, result = run(argv)
        t.join(30)
        proc.wait()
        events = (out2 / "events.log").read_text()
        check(result.get("code") == 0, "an exit ends the watcher with 0")
        check("game exited, code 3221226356 (0xC0000374)" in events, "the exit code recorded")
        check((out2 / "collected" / f"stellaris.exe.{proc.pid}.dmp").is_file(), "Windows' dump of the process collected")

        # 3. No game, a bad date.
        gone = stand_in(0)
        gone.wait()
        check(run_watch.main(["--out", str(base / "out3"), "--pid", str(gone.pid)]) == 1, "a process that has ended: 1")
        check(run_watch.main(["--out", str(base / "out4"), "--stop-date", "2275.13.01"]) == 2, "a bad date: 2")

    if failures:
        return 1
    print("PASS: run watcher: rows every interval, autosaves copied once complete (none from before), the stop date from "
          "an autosave, the exit code, the run's logs, dumps and crash folder collected (older ones left), no window, "
          "the game never touched")
    return 0


if __name__ == "__main__":
    sys.exit(main())
