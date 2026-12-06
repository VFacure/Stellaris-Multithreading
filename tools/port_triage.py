"""Which features' reviewed routines no longer match a new game executable: the list a port starts from. Static only:
the game is never started, and nothing is written but the optional --json report.

    python tools/port_triage.py --new-exe <new stellaris.exe> [--build <supported build id>]
        [--old-exe <that build's stellaris.exe>] [--workers 8] [--json <report.json>]

--build names the supported build whose manifest holds the reviewed routines; the default is the newest folder of
research/builds (by game version). A feature's reviewed routines are every object with `rva`, `size` and `sha256` in
the manifest sections the feature reads: its own section, and the ones `port_new_build.FEATURE_SECTIONS` names.

Two passes:
1. In place (always; seconds). Each reviewed routine is hashed at its own address in the new executable, as the
   extension's start-up check hashes it. A new executable whose code did not move (a repack, a data-only hotfix)
   keeps every routine: then only the build id is new. A real update moves code, so most routines leave their place;
   the second pass finds where they went.
2. By shape (with --old-exe; minutes). The porter's own address map (tools/build_map.py) pairs every routine of the
   two executables by its masked instruction shape, and the porter's own grading (port_new_build.grade) grades each
   feature: `unique` (every address found, no routine changed), `review` (an address the map could not settle) or
   `changed` (one of its routines' instructions changed). It names the changed routines. This is the porter's
   mapping and report without the draft manifest: `tools/port_new_build.py` then does the port.

Output: one line per feature of the manifest, the most work first: `changed`, then `review`, then `unique`; without
--old-exe, the fewest routines in place first. Exit code 0; the list is the result.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_map  # noqa: E402
import defines_map  # noqa: E402
import port_new_build  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
ORDER = dict(changed=0, review=1, unique=2)


def newest_build() -> str:
    """The research/builds folder of the highest game version (a build id is <version with underscores>_<hash>)."""
    builds = [p.name for p in (ROOT / 'research' / 'builds').iterdir() if (p / 'manifest.json').exists()]
    return max(builds, key=lambda b: tuple(int(x) for x in b.split('_')[:-1]))


def reviewed_routines(node, path: str, out: dict) -> None:
    """Every object with rva, size and sha256 under `node`, by its manifest path."""
    if isinstance(node, dict):
        if {'rva', 'size', 'sha256'} <= node.keys() and isinstance(node['size'], int):
            out[path] = (int(node['rva'], 16), node['size'], node['sha256'])
        for key, value in node.items():
            if key not in ('externals', 'note'):
                reviewed_routines(value, f'{path}.{key}', out)
    elif isinstance(node, list):
        for i, value in enumerate(node):
            reviewed_routines(value, f'{path}[{i}]', out)


def feature_sections(manifest: dict, name: str) -> list[str]:
    """The manifest sections a feature reads, as the porter grades it."""
    needs = ([name] if name in manifest else []) + port_new_build.FEATURE_SECTIONS.get(name, [])
    return [s for s in dict.fromkeys(needs) if s in manifest]


def in_place(manifest: dict, image: build_map.Image) -> dict:
    """Per feature: its reviewed routines and which of them hash the same at their own address in `image`."""
    by_section = {}
    for section, value in manifest.items():
        if section not in ('schema', 'build_id', 'game_label', 'executable', 'features'):
            found = {}
            reviewed_routines(value, section, found)
            by_section[section] = found
    result = {}
    for name, feature in manifest['features'].items():
        routines = {}
        for section in feature_sections(manifest, name):
            routines.update(by_section.get(section, {}))
        same = []
        for path, (rva, size, sha) in routines.items():
            code = image.read(rva, size) if image.offset(rva) is not None else b''
            if len(code) == size and hashlib.sha256(code).hexdigest() == sha:
                same.append(path)
        result[name] = dict(state=feature.get('state'), sections=feature_sections(manifest, name),
                            routines=len(routines), in_place=len(same),
                            moved_or_changed=sorted(set(routines) - set(same)))
    return result


def by_shape(manifest: dict, build: str, old_exe: Path, new_exe: Path, workers: int) -> dict:
    """Per feature: the porter's grade and the routines whose instructions changed."""
    port_new_build.fill_define_moves(defines_map.scan(build_map.Image(old_exe)),
                                     defines_map.scan(build_map.Image(new_exe)))
    bmap = build_map.build(old_exe, new_exe, workers)
    graded = port_new_build.grade(manifest, bmap, build)
    changed_by_section = {}
    for d in graded['translator'].diffs:
        changed_by_section.setdefault(d['section'], []).append(
            f"{d['path']} ({d['equal']} of {d['old_count']} instructions unchanged)")
    result = {}
    for name, f in graded['features'].items():
        problems = [p for s in f['sections'] for p in graded['sections'][s]['problems'] if p.get('severity') != 'note']
        result[name] = dict(status=f['status'], sections=f['sections'],
                            changed=[c for s in f['sections'] for c in changed_by_section.get(s, [])],
                            to_review=[f"{p['path']}: {p['reason']}" for p in problems if 'changed' not in p['reason']])
    return dict(paired=bmap.paired_count, ranges=len(bmap.old.ranges), features=result)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--new-exe', required=True, type=Path)
    parser.add_argument('--build', help='a supported build id (default: the newest in research/builds)')
    parser.add_argument('--old-exe', type=Path, help="that build's executable: adds the by-shape pass")
    parser.add_argument('--workers', type=int, default=8)
    parser.add_argument('--json', type=Path, help='also write the whole report here')
    args = parser.parse_args()
    build = args.build or newest_build()
    manifest = json.loads((ROOT / 'research' / 'builds' / build / 'manifest.json').read_text(encoding='utf-8'))
    new_sha = hashlib.sha256(args.new_exe.read_bytes()).hexdigest()
    report = dict(build=build, new_executable_sha256=new_sha, game_launched=False)
    if new_sha == manifest['executable']['sha256']:
        print(f'{args.new_exe} is {build} itself: nothing to port')
        return 0
    report['in_place'] = in_place(manifest, build_map.Image(args.new_exe))
    if args.old_exe:
        if hashlib.sha256(args.old_exe.read_bytes()).hexdigest() != manifest['executable']['sha256']:
            raise SystemExit(f'{args.old_exe} is not the executable of {build}')
        report['by_shape'] = by_shape(manifest, build, args.old_exe, args.new_exe, args.workers)
    place = report['in_place']
    total = sum(f['routines'] for f in place.values())
    kept = sum(f['in_place'] for f in place.values())
    print(f'{build} to the new executable ({new_sha[:8]}): {kept} of {total} reviewed routine references in place')
    if 'by_shape' in report:
        shape = report['by_shape']
        print(f"map: {shape['paired']} of {shape['ranges']} ranges paired")
        rows = sorted(shape['features'].items(), key=lambda kv: (ORDER[kv[1]['status']], kv[0]))
        for name, f in rows:
            line = f"{f['status']:8s} {name}"
            if f['changed']:
                line += ': changed ' + '; '.join(f['changed'])
            if f['to_review']:
                line += ('; ' if f['changed'] else ': ') + 'review ' + '; '.join(f['to_review'][:3])
            print(line[:400])
    else:
        rows = sorted(place.items(), key=lambda kv: (kv[1]['in_place'] - kv[1]['routines'], kv[0]))
        for name, f in rows:
            print(f"{f['in_place']:4d} of {f['routines']:4d} in place  {name}  ({f['state']})")
    if args.json:
        args.json.write_text(json.dumps(report, indent=1) + '\n', encoding='utf-8', newline='\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
