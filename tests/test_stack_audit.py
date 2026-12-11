"""The stack audit (tools/stack_audit.py) on the built DLLs: no frame over its limit, no stack probe sized at run time,
no large frame on a call cycle and no small thread stack, except what tests/stack_audit_allowlist.json allows with a
reason. Static only; the game is never started.

    python tests/test_stack_audit.py <build folder>

When research/private/deploy_v14_crashed holds the development build's files that crashed the game at start (a stack overflow in the
loader's DllMain on a thread with a 64 KB stack), the audit must fail on them and name both causes: the audit is only
worth running if it catches the crash it was written for. That copy is private, so a fresh clone skips that half.
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import stack_audit  # noqa: E402

CRASHED = ROOT / 'research' / 'private' / 'deploy_v14_crashed'
failures = 0


def check(ok: bool, what: str) -> None:
    global failures
    print(('ok    ' if ok else 'FAIL  ') + what)
    failures += 0 if ok else 1


def open_findings(report: dict) -> tuple[list[str], list[str]]:
    """The functions flagged and not allowed, and the threads with a small stack."""
    return ([r['name'] for r in report['flagged'] if not r.get('allowed')],
            [t['caller'] for t in report['threads'] if t['small']])


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    build = Path(sys.argv[1])
    allowlist = json.loads((ROOT / 'tests' / 'stack_audit_allowlist.json').read_text(encoding='utf-8'))['entries']
    check(all(str(a.get('reason', '')).strip() for a in allowlist), 'every allowlist entry gives a reason')
    sys.setrecursionlimit(20000)
    for name in stack_audit.SHIPPED:
        path = build / name
        if not path.exists():
            check(False, f'{name} is in {build}')
            continue
        report = stack_audit.audit(path, allowlist)
        functions, threads = open_findings(report)
        check(report['functions'] > 100 and report['with_symbols'] == report['functions'],
              f"{name}: {report['functions']} functions read, every one named")
        check(not functions, f'{name}: every frame within its limit, no unbounded probe, no large recursion'
              + (f' (flagged: {", ".join(functions)})' if functions else ''))
        check(not threads, f'{name}: every thread it starts has a stack of at least 256 KB'
              + (f' (small: {", ".join(threads)})' if threads else ''))
        check(not report['disagree'], f'{name}: every static stack probe agrees with its frame')
    if CRASHED.is_dir():
        winmm = stack_audit.audit(CRASHED / 'winmm.dll', allowlist)
        extension = stack_audit.audit(CRASHED / 'stellaris_mt.dll', allowlist)
        check('DllMain' in open_findings(winmm)[0], "the crashed loader: DllMain's 64 KB frame is flagged")
        check(any('script_sampler' in c for c in open_findings(extension)[1]),
              "the crashed extension: the script sampler's 64 KB thread stack is flagged")
    else:
        print('skip  the crashed build\'s files are not here (research/private is not in the repository)')
    print('stack audit test: ' + ('FAILED' if failures else 'passed'))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
