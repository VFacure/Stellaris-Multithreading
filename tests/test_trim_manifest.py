"""tools/generate_build_adapters.py trim(): the generator's own rules for a manifest that leaves features off.

On every reviewed manifest, with each qualified feature left off alone, and with every owner of each section left off
together, trim() must give a manifest that load() and adapter_header() accept (nothing it should have left off is
left in), and every feature it left off beside them must be one load() refuses when put back (nothing left off that
load() would have taken). Then three broken copies of trim() must each fail those checks: one that removes no section,
one that disables no feature that needs another, and one that disables a feature that needs nothing.

Usage: test_trim_manifest.py
"""
import contextlib
import copy
import io
import json
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import generate_build_adapters as gba  # noqa: E402


def fail(message):
    print(f'FAIL: {message}', file=sys.stderr)
    sys.exit(1)


def accepted(manifest, work):
    """None when load() and adapter_header() take the manifest, else why not."""
    folder = Path(work) / manifest['build_id']
    folder.mkdir(exist_ok=True)
    path = folder / 'manifest.json'
    path.write_text(json.dumps(manifest), encoding='utf-8')
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            _, mask = gba.load(path)
            gba.adapter_header(manifest, mask)
    except SystemExit as e:
        return str(e)
    except (KeyError, TypeError, ValueError) as e:
        return f'{type(e).__name__}: {e}'
    return None


def cases(reviewed):
    """(label, features left off) for one reviewed manifest."""
    qualified = [n for n, e in reviewed['features'].items() if e['state'] in gba.QUALIFIED]
    out = [(f'{n} off', [n]) for n in qualified]
    for section, owners in gba.SECTION_OWNERS.items():
        if section in reviewed and len(owners) > 1:
            out.append((f'every owner of {section} off', [o for o in owners if o in qualified]))
    return out


def run(trim, manifests, work):
    """The first problem trim() leaves on these manifests, or None; and how many cases it ran."""
    count = 0
    for reviewed in manifests:
        for label, off in cases(reviewed):
            count += 1
            manifest = copy.deepcopy(reviewed)
            for name in off:
                manifest['features'][name]['state'] = 'disabled'
            disabled, dropped = trim(manifest)
            why = accepted(manifest, work)
            if why:
                return f'{reviewed["build_id"]}, {label}: the trimmed manifest is refused: {why}', count
            if any(manifest['features'][n]['state'] in gba.QUALIFIED for n in off):
                return f'{reviewed["build_id"]}, {label}: trim() raised a feature left off', count
            for name in disabled:
                # Put the one feature back, with the sections it owns: load() must refuse it.
                back = copy.deepcopy(manifest)
                back['features'][name]['state'] = reviewed['features'][name]['state']
                for section in dropped:
                    if name in gba.SECTION_OWNERS.get(section, ()):
                        back[section] = copy.deepcopy(reviewed[section])
                if accepted(back, work) is None:
                    return (f'{reviewed["build_id"]}, {label}: trim() left off {name} ({disabled[name]}), which load() '
                            f'takes back'), count
    return None, count


def main():
    manifests = []
    for path in sorted((ROOT / 'research/builds').glob('*/manifest.json')):
        m = json.loads(path.read_text(encoding='utf-8'))
        if 'stable' in m:
            manifests.append(m)
    if len(manifests) < 2:
        fail('fewer than two reviewed manifests with a stable set')
    with tempfile.TemporaryDirectory() as work:
        for m in manifests:
            why = accepted(m, work)
            if why:
                fail(f'{m["build_id"]}: the reviewed manifest itself is refused: {why}')
            untouched = copy.deepcopy(m)
            if gba.trim(untouched) != ({}, []) or untouched != m:
                fail(f'{m["build_id"]}: trim() changed a manifest whose features are all qualified')
        problem, count = run(gba.trim, manifests, work)
        if problem:
            fail(problem)
        print(f'trim: {count} cases on {len(manifests)} reviewed manifests, each accepted by the generator, nothing '
              'left off that it takes back')
        # Broken copies of trim() must fail.
        saved = (gba.SECTION_OWNERS, gba.SECTION_NEEDS, gba.FEATURE_NEEDS)
        mutants = {
            'removes no section': dict(SECTION_OWNERS={}, SECTION_NEEDS={}),
            'disables no feature that needs another': dict(FEATURE_NEEDS={}),
            'disables a feature that needs nothing': dict(FEATURE_NEEDS=dict(gba.FEATURE_NEEDS, byte_compare=[('weekly_ai',)])),
        }
        for label, change in mutants.items():
            for key, value in change.items():
                setattr(gba, key, value)
            try:
                problem, _ = run(gba.trim, manifests, work)
            finally:
                gba.SECTION_OWNERS, gba.SECTION_NEEDS, gba.FEATURE_NEEDS = saved
            if not problem:
                fail(f'a trim() that {label} passed the checks')
            print(f'caught a trim() that {label}: {problem[:160]}')


if __name__ == '__main__':
    main()
