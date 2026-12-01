"""`python -m msp <command>`: argument parsing for analyze, and the capture command's wiring."""

from __future__ import annotations

import argparse
import sys
import time
from datetime import datetime
from pathlib import Path

from msp import paths
from msp.mod_index import build_index
from msp.profile_log import parse_summary, parse_tree
from msp.report import UNATTRIBUTED, build_report, write_report

TREE_LOG = "script_profiling.log"
SUMMARY_LOG = "script_profiling_summary.log"
DEFAULT_TOP = 20
SUMMARY_MODS = 10  # mods printed to the terminal after analyze


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m msp", description="Rank mods by the script time they cost.")
    commands = parser.add_subparsers(dest="command", required=True)

    analyze = commands.add_parser("analyze", help="Analyze the script profiler's logs.")
    analyze.add_argument("--logs", type=Path, help="Folder holding the two profiler logs (default: the game's logs).")
    analyze.add_argument("--dlc-load", type=Path, help="The mod list that was active (default: the current one).")
    analyze.add_argument("--documents", type=Path, help="The Stellaris user folder.")
    analyze.add_argument("--game", type=Path, help="The Stellaris install folder.")
    analyze.add_argument("--days", type=float, help="Game days the profiler was on.")
    analyze.add_argument("--out", type=Path, help="Output folder (default: out/<date>_<time>).")
    analyze.add_argument("--top", type=int, default=DEFAULT_TOP, help="Rows in each ranked list.")
    analyze.set_defaults(handler=run_analyze)

    watch = commands.add_parser("script-watch", help="Name the mod of each event in Stellaris Multithreading's script watch log.")
    watch.add_argument("log", type=Path, nargs="?", help="stellaris_mt_script.log (default: the one beside stellaris.exe).")
    watch.add_argument("--dlc-load", type=Path, help="The mod list that was active (default: the current one).")
    watch.add_argument("--documents", type=Path, help="The Stellaris user folder.")
    watch.add_argument("--game", type=Path, help="The Stellaris install folder.")
    watch.add_argument("--out", type=Path, help="Write the named log here instead of printing it.")
    watch.set_defaults(handler=run_script_watch)

    capture = _capture_module()
    if capture is not None:
        capture_parser = commands.add_parser("capture", help="Run a guided capture, then analyze it.")
        capture.add_arguments(capture_parser)
        capture_parser.set_defaults(handler=capture.run)

    args = parser.parse_args(argv)
    return args.handler(args)


def run_analyze(args) -> int:
    started = time.perf_counter()
    documents = args.documents or paths.documents_dir()
    game = args.game or paths.game_dir()
    logs = args.logs or Path(documents) / "logs"
    tree_path, summary_path = logs / TREE_LOG, logs / SUMMARY_LOG
    for log in (tree_path, summary_path):
        if not log.is_file():
            print(f"Missing {log}. Run the profiler in game first, or pass --logs.", file=sys.stderr)
            return 2
    dlc_load = args.dlc_load or Path(documents) / "dlc_load.json"

    tree = parse_tree(tree_path)
    summary = parse_summary(summary_path)
    if not tree or not summary:
        # The game creates both logs empty at startup; a report of zeros would read as "no mod costs anything".
        print(f"No profiler data in {logs}: the logs are empty. Stop the profiler in game (script_profiler again) "
              "so it writes them, then analyze.", file=sys.stderr)
        return 2
    index =build_index(documents, game, dlc_load)
    sources = {
        "tree_log": str(tree_path),
        "summary_log": str(summary_path),
        "dlc_load": str(dlc_load),
        "documents": str(documents),
        "game": str(game),
    }
    report = build_report(tree, summary, index, sources=sources, days=args.days, top=args.top)
    out = args.out or Path("out") / datetime.now().strftime("%Y-%m-%d_%H%M")
    markdown = write_report(report, out, args.top)

    print(f"Report: {markdown.resolve()}")
    rows = [(mod["name"], mod["own_code_ms"], mod["own_code_share"]) for mod in report["mods"]]
    unattributed = report["unattributed"]
    rows.append((UNATTRIBUTED, unattributed["own_code_ms"], unattributed["own_code_share"]))
    rows.sort(key=lambda row: -row[1])
    for name, ms, share in rows[:SUMMARY_MODS]:
        print(f"{ms:10.1f} ms  {(share or 0) * 100:5.1f}%  {name}")
    if not report["totals_check"]["passed"]:
        print("Totals check FAILED; see the report.", file=sys.stderr)
    print(f"Done in {time.perf_counter() - started:.1f} s.")
    return 0


def run_script_watch(args) -> int:
    from msp.script_watch import annotate

    documents = args.documents or paths.documents_dir()
    game = args.game or paths.game_dir()
    log = args.log or Path(game) / "stellaris_mt_script.log"
    if not log.is_file():
        print(f"Missing {log}. Play with Stellaris Multithreading's script_watch on, or pass the log's path.", file=sys.stderr)
        return 2
    index = build_index(documents, game, args.dlc_load or Path(documents) / "dlc_load.json")
    named = annotate(log.read_text(encoding="utf-8", errors="replace"), index)
    if args.out:
        args.out.write_text(named, encoding="utf-8")
        print(f"Named log: {args.out.resolve()}")
    else:
        sys.stdout.write(named)
    return 0


def _capture_module():
    """msp.capture, or None if this checkout does not have it yet; analyze works either way."""
    try:
        from msp import capture
    except ModuleNotFoundError as error:
        if error.name != "msp.capture":
            raise
        return None
    return capture
