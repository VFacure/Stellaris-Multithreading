"""The one-command port (tools/port.py) on a reviewed build's executable treated as new.

- Every feature it ports automatically gives the reviewed build's setup: each of its manifest sections equals the
  reviewed manifest's leaf by leaf (review evidence and notes aside: they name what a tool proved, not what the DLL
  reads), and the build adapter generated from its manifest for those features is the adapter generated from the
  reviewed manifest for the same features, line for line (the game label aside: the port names the build from the game's
  files, the review by hand; a section every adapter holds whatever its features, phase_map, set equal on both sides
  when no ported feature reads it).
- Every stable feature it does not port is in PORT_REPORT.md as NEEDS REVIEW, with its reason.
- It writes nothing in the repository (it writes into a folder of the test's), and copies no executable.

Run twice: self-location only (--no-old-exe), and with the porter when the newest other reviewed build's executable is
in research/private/<id>/exe/ (the porter then ports features outside the stable set too, under the same checks).

Usage: test_port.py <build id> <stellaris.exe of the build>
"""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
NO_WINDOW = 0x08000000


def fail(message):
    print(f'FAIL: {message}', file=sys.stderr)
    sys.exit(1)


def status():
    return subprocess.run(['git', '-C', str(ROOT), 'status', '--porcelain'], capture_output=True, text=True,
                          creationflags=NO_WINDOW).stdout


def main():
    if len(sys.argv) != 3:
        fail(__doc__.split('Usage: ')[1])
    build, exe = sys.argv[1], Path(sys.argv[2])
    check(build, exe, ['--no-old-exe'], 'self-location only')
    import port
    source_id, source, _ = port.newest_with_plan()
    previous = next((ROOT / f'research/private/{source_id}/exe').glob('*.exe'), None) if source_id != build else None
    if previous is not None:
        check(build, exe, ['--old-exe', str(previous)], f'with the porter ({source_id})')


def check(build, exe, mode, label):
    reviewed = json.loads((ROOT / f'research/builds/{build}/manifest.json').read_text(encoding='utf-8'))
    version = '.'.join(build.split('_')[:3])
    before = status()
    with tempfile.TemporaryDirectory() as work:
        done = subprocess.run([sys.executable, str(ROOT / 'tools/port.py'), str(exe), '--version', version,
                               '--treat-as-new', '--into', work, '--no-fixtures', *mode],
                              capture_output=True, text=True, creationflags=NO_WINDOW)
        if done.returncode not in (0, 2):
            fail(f'tools/port.py failed: {done.stderr.strip()[-800:]}')
        folder = Path(work) / build
        ported = json.loads((folder / 'manifest.json').read_text(encoding='utf-8'))
        report = (folder / 'PORT_REPORT.md').read_text(encoding='utf-8')
        if not (Path(work) / f'{build}.private' / 'draft_manifest.json').exists():
            fail('the port wrote no draft for review')
        import port
        refused = port.generator_check(folder / 'manifest.json')
        if refused:
            fail(f'the adapter generator refuses the port\'s manifest: {refused}')
        copied = [p for p in Path(work).rglob('*') if p.suffix.lower() == '.exe']
        if copied:
            fail(f'the port copied an executable: {copied[0]}')
    if status() != before:
        fail('the port changed the repository')
    import generate_build_adapters as gba
    names = ported['stable']['features']
    others = [n for n, e in ported['features'].items() if n not in reviewed['stable']['features'] and
              e['state'] != 'disabled' and reviewed['features'][n]['state'] != 'disabled']
    mask = 0
    for name in names + others:
        mask |= gba.FEATURES[name]
    import port_new_build

    def leaves(node, path, out):
        if isinstance(node, dict):
            for k, v in node.items():
                if k not in ('note', 'evidence'):
                    leaves(v, f'{path}.{k}', out)
        elif isinstance(node, list):
            for i, v in enumerate(node):
                leaves(v, f'{path}[{i}]', out)
        else:
            out[path] = node
        return out
    qualified = [n for n, e in ported['features'].items() if e['state'] in gba.QUALIFIED]

    def kept(section):
        """Whether the generator keeps the section with the port's features (gba.trim's rules)."""
        owners = gba.SECTION_OWNERS.get(section)
        return (owners is None or any(o in qualified for o in owners)) and \
            all(any(g in qualified for g in group) for group in gba.SECTION_NEEDS.get(section, ()))
    # Only facts about this build: every section a qualified feature reads, no other.
    readers = {s for n in qualified for s in ([n] if n in reviewed else []) + port_new_build.FEATURE_SECTIONS.get(n, [])}
    _, _, plan = port.newest_with_plan()
    readers |= {p.split('.')[0].split('[')[0] for n in qualified for p, _ in plan.rows.get(n, {}).get('addresses', [])}
    unread = [s for s in ported if s not in port.CORE and s not in readers]
    if unread:
        fail(f'the manifest holds sections no qualified feature reads: {unread[:5]}')
    for name in names + others:
        for s in dict.fromkeys(([name] if name in reviewed else []) + port_new_build.FEATURE_SECTIONS.get(name, [])):
            if s != 'routines' and s not in ported and not kept(s):
                continue  # read by the feature's tool, refused by the generator without its own feature: left out
            parts = [(f'routines.{r}', ported['routines'].get(r), reviewed['routines'].get(r)) for r in gba.NEEDS.get(name, [])] \
                if s == 'routines' else [(s, ported.get(s), reviewed.get(s))]
            for label_, a, b in parts:
                la, lb = leaves(a, label_, {}), leaves(b, label_, {})
                differ = [k for k in sorted(set(la) | set(lb)) if la.get(k) != lb.get(k)]
                if differ:
                    fail(f'{name}: {label_} differs from the reviewed manifest at {differ[0]}: '
                         f'port {la.get(differ[0])}, reviewed {lb.get(differ[0])}')
    # The same stable list on both sides: the ported features (the adapter's last words name it).
    same = json.loads(json.dumps(reviewed))
    same['stable'] = dict(same['stable'], features=list(names))
    readers = {s for n in names + others for s in port_new_build.FEATURE_SECTIONS.get(n, [])}
    for s in ('phase_map',):
        if s not in readers and s in same:
            ported[s] = same[s]
    _, ours = gba.adapter_header(ported, mask)
    _, theirs = gba.adapter_header(same, mask)
    label_line = re.compile(r'^(\s*"[^"]*",)"[^"]*"', re.M)
    ours, theirs = label_line.sub(r'\1"(label)"', ours), label_line.sub(r'\1"(label)"', theirs)
    if ours != theirs:
        a, b = ours.splitlines(), theirs.splitlines()
        k = next(i for i in range(min(len(a), len(b))) if a[i] != b[i]) if any(x != y for x, y in zip(a, b)) else min(len(a), len(b))
        fail(f'the adapter for the {len(names)} ported features differs from the reviewed one at line {k + 1}:\n'
             f'  port:     {a[k][:200] if k < len(a) else "(end)"}\n  reviewed: {b[k][:200] if k < len(b) else "(end)"}')
    stable = reviewed['stable']['features']
    missing = [n for n in stable if n not in names and not re.search(rf'^\| {re.escape(n)} \| NEEDS REVIEW \| .+', report, re.M)]
    if missing:
        fail(f'stable features neither ported nor listed for review: {missing[:5]}')
    print(f'{build} treated as new, {label}: {len(names)} of {len(stable)} stable features ported'
          + (f' and {len(others)} other{"s" if len(others) != 1 else ""}' if others else '') + ', their adapter the reviewed one line for line; '
          f'{len(stable) - len(names)} listed for review; nothing written in the repository, no executable copied')


if __name__ == '__main__':
    main()
