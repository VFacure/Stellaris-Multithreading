"""Runs the profiler's own unit tests (profiler/tests) as one step of the suite.

The profiler is a separate tool (standard library only), so its tests run in a child process from its own folder,
exactly as its README documents: python -m unittest discover -s tests. The exit code is the result.
"""
import pathlib
import subprocess
import sys

PROFILER = pathlib.Path(__file__).resolve().parent.parent / "profiler"


def main() -> int:
    result = subprocess.run(
        [sys.executable, "-B", "-m", "unittest", "discover", "-s", "tests"],
        cwd=PROFILER,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        # Never a window on the tester's screen, whatever started this script.
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    print(result.stdout.strip())
    if result.returncode == 0:
        print("profiler: every unit test passed")
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
