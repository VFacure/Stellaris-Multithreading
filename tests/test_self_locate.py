"""Self-location on a reviewed build's real executable (tools/self_locate.py; src/self_locate.cpp).

For every plan (research/builds/*/self_locate.json.gz) against this build's executable:
- the DLL's matcher (tests/self_locate_test.cpp) gives the same rows and the same address for every row address as the
  reference matcher (tools/self_locate.py; its answer is cached by plan and executable hash in research/private/
  self_locate/);
- no address it resolves differs from this build's reviewed manifest at the same path (a wrong address is the one
  outcome self-location must never have);
- its TLS map is the reference's, and maps each TLS-valued manifest key (tools/self_locate.py, TLS_KEYS) to this
  build's reviewed value; each source line the adapter copies (LINE_KEYS) reads as the reference reads it and, where the
  row is found, as this build's reviewed value;
- the build's own plan finds every row (the build treated as unknown starts), in under a second;
- with one byte changed inside one of its own reviewed routines (outside every field), its own plan refuses: that row is
  not found, and the row names the routine;
- on a moved-only copy of the executable (tests/moved_exe.py: functions swapped in place, every reference pointed again)
  its own plan finds every row, each address at its moved place.

Usage: test_self_locate.py <build id> <stellaris.exe of the build> <self_locate_test.exe>
"""
import bisect
import gzip
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / 'research/private/self_locate'
HEX = re.compile(r'0x[0-9a-f]+')
NO_WINDOW = 0x08000000


def fail(message):
    print(f'FAIL: {message}', file=sys.stderr)
    sys.exit(1)


def run(args):
    done = subprocess.run(args, capture_output=True, text=True, creationflags=NO_WINDOW)
    if done.returncode:
        fail(f'{Path(args[0]).name} {" ".join(map(str, args[1:]))} failed: {done.stderr.strip() or done.stdout[-400:]}')
    return done.stdout


def native(test_exe, exe, plan_build):
    out = {'rows': {}, 'addresses': {}, 'tls': {}, 'lines': {}}
    for line in run([str(test_exe), str(exe), plan_build]).splitlines():
        parts = line.split()
        if parts[0] == 'match':
            out['located'], out['all'], out['ms'] = int(parts[2]), parts[3] == 'yes', float(parts[4])
        elif parts[0] == 'row':
            out['rows'][parts[1]] = dict(result=parts[2], routine=int(parts[3], 16), candidates=int(parts[4]),
                                         first_difference=None if parts[5] == 'none' else int(parts[5], 16))
        elif parts[0] == 'line':
            out['lines'][int(parts[1], 16)] = None if parts[2] == 'none' else int(parts[2], 16)
        elif parts[0] == 'tls':
            out['tls'][int(parts[1], 16)] = int(parts[2], 16)
        elif parts[0] == 'address':
            out['addresses'][int(parts[1], 16)] = None if parts[2] == 'none' else int(parts[2], 16)
    return out


def reference(exe, exe_hash, plan_build, plan_path):
    plan_hash = hashlib.sha256(plan_path.read_bytes()).hexdigest()[:16]
    cached = CACHE / f'reference_{plan_build}_{plan_hash}_{exe_hash[:16]}.json'
    if not cached.exists():
        CACHE.mkdir(parents=True, exist_ok=True)
        subprocess.run([sys.executable, str(ROOT / 'tools/self_locate.py'), 'locate', '--build', plan_build, '--exe', str(exe),
                        '--json', str(cached)], check=True, capture_output=True, creationflags=NO_WINDOW)
    doc = json.loads(cached.read_text(encoding='utf-8'))
    return dict(rows=doc['rows'], addresses={int(k, 16): (int(v, 16) if v else None) for k, v in doc['addresses'].items()},
                tls={int(k, 16): int(v, 16) for k, v in doc.get('tls', {}).items()},
                lines={int(k, 16): (int(v, 16) if v else None) for k, v in doc.get('lines', {}).items()})


def moved_copy(build, exe, plan_path):
    """The moved-only copy of the executable for this plan (made once, kept in research/private/self_locate/)."""
    key = hashlib.sha256(plan_path.read_bytes() + exe.read_bytes()[:4096]).hexdigest()[:16]
    out = CACHE / f'moved_{build}_{key}.exe'
    meta = out.with_suffix('.json')
    if not out.exists() or not meta.exists():
        CACHE.mkdir(parents=True, exist_ok=True)
        done = subprocess.run([sys.executable, str(ROOT / 'tests/moved_exe.py'), build, str(exe), str(out)],
                              capture_output=True, text=True, creationflags=NO_WINDOW)
        if done.returncode:
            fail(f'tests/moved_exe.py failed: {done.stderr.strip()[-500:]}')
        meta.write_text(done.stdout, encoding='utf-8')
    moves = [(int(b, 16), int(e, 16), d) for b, e, d in json.loads(meta.read_text(encoding='utf-8'))['moves']]
    return out, sorted(moves)


def truth_at(manifest, path):
    node = manifest
    for part in re.findall(r'[^.\[\]]+|\[\d+\]', path):
        try:
            node = node[int(part[1:-1])] if part.startswith('[') else node[part]
        except (KeyError, IndexError, TypeError):
            return None
    return int(node, 16) if isinstance(node, str) and HEX.fullmatch(node) else None


def main():
    if len(sys.argv) != 4:
        fail(__doc__.split('Usage: ')[1])
    build, exe, test_exe = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    exe_hash = hashlib.sha256(exe.read_bytes()).hexdigest()
    manifest = json.loads((ROOT / f'research/builds/{build}/manifest.json').read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != exe_hash:
        fail(f'{exe} is not the executable of {build}')
    plans = sorted(ROOT.glob('research/builds/*/self_locate.json.gz'))
    if not plans:
        fail('no self-location plan in research/builds')
    checked = 0
    for plan_path in plans:
        plan_build = plan_path.parent.name
        plan = json.loads(gzip.decompress(plan_path.read_bytes()).decode('utf-8'))
        ours, ref = native(test_exe, exe, plan_build), reference(exe, exe_hash, plan_build, plan_path)
        for name, row in ref['rows'].items():
            mine = ours['rows'].get(name)
            if mine is None:
                fail(f'{plan_build} on {build}: the DLL has no row {name}')
            if row['ok'] != (mine['result'] in ('located', 'located_normalised')):
                fail(f'{plan_build} on {build}: {name} is {mine["result"]} in the DLL, {"found" if row["ok"] else "not found"} '
                     f'by the reference ({row["reason"]})')
            if not row['ok'] and row['routine'] and int(row['routine'], 16) != mine['routine']:
                fail(f'{plan_build} on {build}: {name} names routine {mine["routine"]:#x}, the reference {row["routine"]}')
            if not row['ok'] and row.get('first_difference') != mine['first_difference']:
                fail(f'{plan_build} on {build}: {name} differs first at {mine["first_difference"]} in the DLL, '
                     f'{row.get("first_difference")} in the reference')
        for old, new in ref['addresses'].items():
            if ours['addresses'].get(old, 'absent') != new:
                fail(f'{plan_build} on {build}: address {old:#x} is {ours["addresses"].get(old)} in the DLL, {new} in the reference')
        if ours['tls'] != ref['tls']:
            fail(f'{plan_build} on {build}: the TLS map differs from the reference: {ours["tls"]} / {ref["tls"]}')
        # Each TLS-valued key of the plan's build, through the map, must be this build's reviewed value.
        source = json.loads((ROOT / f'research/builds/{plan_build}/manifest.json').read_text(encoding='utf-8'))
        sys.path.insert(0, str(ROOT / 'tools'))
        import self_locate
        for record_path, keys in self_locate.TLS_KEYS.items():
            for key in keys:
                old, new = truth_at(source, f'{record_path}.{key}'), truth_at(manifest, f'{record_path}.{key}')
                if old is None or new is None or old not in ours['tls']:
                    continue
                if ours['tls'][old] != new:
                    fail(f'{plan_build} on {build}: {record_path}.{key} maps {old:#x} to {ours["tls"][old]:#x}, reviewed {new:#x}')
        if ours['lines'] != ref['lines']:
            fail(f'{plan_build} on {build}: the copied source lines differ from the reference: {ours["lines"]} / {ref["lines"]}')
        for record_path, keys in self_locate.LINE_KEYS.items():
            for key in keys:
                old, new = truth_at(source, f'{record_path}.{key}'), truth_at(manifest, f'{record_path}.{key}')
                found = ours['lines'].get(old)
                if found is not None and new is not None and found != new:
                    fail(f'{plan_build} on {build}: {record_path}.{key} reads {found:#x}, reviewed {new:#x}')
        wrong = []
        for name, row in plan['rows'].items():
            if not ref['rows'][name]['ok']:
                continue
            for path, old in row['addresses']:
                t = truth_at(manifest, path)
                new = ours['addresses'].get(int(old, 16))
                if t is not None and new is not None and t != new:
                    wrong.append(f'{name}: {path} found at {new:#x}, reviewed {t:#x}')
        if wrong:
            fail(f'{plan_build} on {build}: {len(wrong)} addresses differ from the reviewed manifest: ' + '; '.join(wrong[:5]))
        found = sum(1 for r in ours['rows'].values() if r['result'] in ('located', 'located_normalised'))
        print(f'{plan_build} on {build}: {found} of {len(ours["rows"])} rows found, {ours["located"]} routines, '
              f'{ours["ms"]:.0f} ms; the same as the reference; no address differs from the reviewed manifest')
        if plan_build == build:
            if not ours['all']:
                fail(f'{build} treated as unknown: its own plan does not find every row')
            if ours['ms'] >= 1000:
                fail(f'{build} treated as unknown: the match took {ours["ms"]:.0f} ms (1 s at most)')
            # One changed byte inside one of its reviewed routines, outside every field: that row must not be found.
            reviewed = {i for row in plan['rows'].values() for i in row['routines']}
            fp = next(f for i, f in enumerate(plan['fingerprints']) if i in reviewed and f['first_len'] and f['size'] > 64)
            taken = {int(f.split()[0], 16) + k for f in fp['fields'].split(';') if f for k in range(int(f.split()[1]))}
            offset = next(o for o in range(8, fp['size']) if o not in taken)
            data = bytearray(exe.read_bytes())
            rva = int(fp['rva'], 16) + offset
            pe = int.from_bytes(data[0x3c:0x40], 'little')
            count = int.from_bytes(data[pe + 6:pe + 8], 'little')
            optional = int.from_bytes(data[pe + 20:pe + 22], 'little')
            for s in range(count):
                o = pe + 24 + optional + 40 * s
                va, raw = int.from_bytes(data[o + 12:o + 16], 'little'), int.from_bytes(data[o + 20:o + 24], 'little')
                size = int.from_bytes(data[o + 16:o + 20], 'little')
                if va <= rva < va + size:
                    data[raw + rva - va] ^= 0xff
                    break
            with tempfile.TemporaryDirectory() as work:
                changed = Path(work) / 'changed.exe'
                changed.write_bytes(bytes(data))
                mutant = native(test_exe, changed, plan_build)
            if mutant['all']:
                fail(f'{build}: one changed byte at {rva:#x} inside reviewed routine {fp["rva"]} did not stop self-location')
            named = [n for n, r in mutant['rows'].items() if r['routine'] == int(fp['rva'], 16)]
            if not named:
                fail(f'{build}: with one changed byte in {fp["rva"]}, no row names that routine')
            print(f'{build} with one changed byte at {rva:#x} (routine {fp["rva"]}): refused; '
                  f'{named[0]} is {mutant["rows"][named[0]]["result"]}')
            # The moved-only copy: every row found, every address where the move put it.
            moved, moves = moved_copy(build, exe, plan_path)
            begins = [m[0] for m in moves]

            def where(x):
                i = bisect.bisect_right(begins, x) - 1
                return x + moves[i][2] if i >= 0 and x < moves[i][1] else x
            result = native(test_exe, moved, plan_build)
            if not result['all']:
                missing = [n for n, r in result['rows'].items() if r['result'] not in ('located', 'located_normalised')]
                fail(f'{build} moved only: its own plan does not find {missing[:5]}')
            misplaced = [old for old, new in result['addresses'].items() if new != where(old)]
            if misplaced:
                fail(f'{build} moved only: {len(misplaced)} addresses not at their moved place, e.g. {misplaced[0]:#x} at '
                     f'{result["addresses"][misplaced[0]]}, expected {where(misplaced[0]):#x}')
            shifted = sum(1 for old in result['addresses'] if where(old) != old)
            print(f'{build} moved only ({len(moves) // 2} function pairs swapped): every row found, '
                  f'{len(result["addresses"])} addresses at their moved place ({shifted} moved)')
        checked += 1
    print(f'self-location: {checked} plans checked on {build}')


if __name__ == '__main__':
    main()
