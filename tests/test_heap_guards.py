"""The engine race guards are installed whatever the heap: with mimalloc_heap off too.

A development build made mimalloc_heap default off. The trigger instance lock and the modifier links were installed only
inside `if(config.features&smt::mimalloc_heap)`, so that build ran without them, and a new game corrupted the Windows heap (a double
free in the engine's id set grow, 2026-12-02). They guard engine races, not the allocator.

This test reads src/extension.cpp:
- each guard's install (the instance lock's start and its two hooks, the value release hook, the link pass run) must sit in
  a block opened by `if(heap_guards)`, never inside one whose condition names mimalloc_heap;
- heap_guards must be set from the guard routines alone (their reviewed bytes), not from a feature bit.

It also runs the check on a mutated copy that puts the guards back under mimalloc_heap, which it must reject.
Usage: python tests/test_heap_guards.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GUARD_LINES = ('smt::instance_lock_start(', '&smt::instance_build_entry', '&smt::instance_release_entry',
               '&smt::value_release_entry', 'smt::modifier_links_pass_spec(', 'smt::apply_mid_hooks(&link_hook,1))')


def enclosing_conditions(text: str, at: int) -> list[str]:
    """The conditions of every `if(...) {` block that is still open at offset `at`."""
    stack = []
    for m in re.finditer(r'if\s*\((?P<cond>[^{};]*)\)\s*\{|\{|\}', text[:at]):
        token = m.group(0)
        if token == '}':
            if stack:
                stack.pop()
        elif token == '{':
            stack.append(None)
        else:
            stack.append(m.group('cond'))
    return [c for c in stack if c]


def problems(text: str) -> list[str]:
    found = []
    for needle in GUARD_LINES:
        at = text.find(needle)
        if at < 0:
            found.append(f'{needle}: not found')
            continue
        conds = enclosing_conditions(text, at)
        if not any(c.strip() == 'heap_guards' for c in conds):
            found.append(f'{needle}: not inside if(heap_guards)')
        if any('mimalloc_heap' in c for c in conds):
            found.append(f'{needle}: inside a block that depends on mimalloc_heap')
    # The multiplayer latch keeps the guard hooks on (it turns every other hook off).
    latch = text[text.find('static bool latch_shut_down'):text.find('// The version of this DLL')]
    for routine in ('heap.instance_build', 'heap.instance_release', 'heap.value_release'):
        at = latch.find(routine)
        if at < 0 or not any(c.strip() == 'heap_guards' for c in enclosing_conditions(latch, at)):
            found.append(f'the latch does not keep {routine} under heap_guards')
    # The 30-day report runs from the merge task.
    if 'smt::merge_task_observer=&report_guards;' not in text:
        found.append('the race guard report is not attached to the merge task')
    m = re.search(r'heap_guards=([^;]*);', text)
    if not m:
        found.append('heap_guards is never set')
    elif 'features' in m.group(1) or 'mimalloc_heap)' in m.group(1):
        found.append('heap_guards depends on a feature bit')
    return found


def main() -> int:
    text = (ROOT / 'src' / 'extension.cpp').read_text(encoding='utf-8')
    bad = problems(text)
    if bad:
        print('FAIL: ' + '; '.join(bad))
        return 1
    # The old shape must be caught.
    mutated = text.replace('if(heap_guards) {', 'if(config.features&smt::mimalloc_heap) {')
    if not problems(mutated):
        print('FAIL: the check does not catch the guards under mimalloc_heap')
        return 1
    print(f'heap guards: the trigger instance lock and the modifier links install whatever the heap '
          f'({len(GUARD_LINES)} install points checked, the old shape caught)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
