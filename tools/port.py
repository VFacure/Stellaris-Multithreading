"""Port the extension to a game build it does not know, in one command: for contributors and their agents.

    python tools/port.py <stellaris.exe> [--version 4.6.2] [--old-exe <the previous build's stellaris.exe>]
        [--no-fixtures] [--into <folder>] [--treat-as-new]

What it does:
 1. Hashes the executable. A build the repository already knows is reported and left alone (`--treat-as-new` ports it
    anyway, for the tests). The build id is <version with underscores>_<first 8 hex of its SHA-256>; the version is
    `--version`, else the `version` the game's launcher-settings.json beside the executable names.
 2. Self-location (tools/self_locate.py) with the newest reviewed build's plan: every stable feature whose routines are
    found byte for byte (relocations and the two proven normalisations aside) at consistent addresses is ported
    automatically, its manifest sections translated through what was found.
 3. With the previous build's executable (`--old-exe`, or the loader's archive in Documents\\Paradox Interactive\\
    Stellaris\\stellaris_mt_exe_archive), the porter (tools/port_new_build.py) maps every feature too; a stable feature is
    ported only when the porter and self-location agree on every address, and a feature outside the stable set when the
    porter grades it `unique`. Without it, every feature outside the stable set needs review.
 4. Writes research/builds/<id>/manifest.json (every feature not ported is `disabled`, with the reason) and
    research/builds/<id>/PORT_REPORT.md: each feature ported automatically or NEEDS REVIEW, with the routine, the first
    differing offset, and the reviewed and new code side by side where both executables are at hand. Then regenerates the
    adapters (tools/generate_build_adapters.py) and runs the feature tools' fixtures against the executable
    (`--no-fixtures` skips them).
 5. Writes nothing outside the repository (research/builds/<id>/, src/adapters/<id>/ and the git-ignored
    research/private/<id>/; `--into` writes the build folder elsewhere and touches nothing in the repository), never
    copies the executable, never starts the game, never downloads anything.
Exit status: 0 every feature ported, 2 some need review, 1 an error.
"""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

import capstone

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import self_locate  # noqa: E402

ARCHIVE = Path.home() / 'Documents' / 'Paradox Interactive' / 'Stellaris' / 'stellaris_mt_exe_archive'
HEX = re.compile(r'0x[0-9a-f]+')
BYTE_KEYS = ('original', 'patched', 'bytes')
LISTING = 24                       # instructions per side in a NEEDS REVIEW listing
# Sections the adapter holds for every build, whatever its features (tools/generate_build_adapters.py, phase_map_literal):
# translated as far as self-location reaches even when no ported feature reads them, their gaps listed.
UNCONDITIONAL = ('phase_map',)


def known_builds():
    """{executable sha256: build id} of every reviewed build."""
    out = {}
    for path in sorted((ROOT / 'research/builds').glob('*/manifest.json')):
        m = json.loads(path.read_text(encoding='utf-8'))
        out[m['executable']['sha256']] = m['build_id']
    return out


def newest_with_plan():
    """The newest reviewed build that has a stable set and a self-location plan: (build id, manifest, plan)."""
    best = None
    for path in sorted((ROOT / 'research/builds').glob('*/manifest.json')):
        build = path.parent.name
        doc = self_locate.read_plan(build)
        if doc is None:
            continue
        key = tuple(int(x) for x in build.split('_')[:3])
        if best is None or key > best[0]:
            best = (key, build, json.loads(path.read_text(encoding='utf-8')), self_locate.Plan.from_json(doc))
    if best is None:
        raise SystemExit('no reviewed build has a self-location plan (research/builds/<id>/self_locate.json.gz)')
    return best[1:]


def game_version(exe: Path, given: str | None):
    """(version, label): --version, else the game's launcher-settings.json beside the executable."""
    settings = exe.parent / 'launcher-settings.json'
    label = None
    if settings.exists():
        try:
            doc = json.loads(settings.read_text(encoding='utf-8-sig'))
            label = doc.get('version')
            raw = doc.get('rawVersion') or label or ''
            found = re.search(r'(\d+)\.(\d+)\.(\d+)', raw)
            if found and not given:
                given = '.'.join(found.groups())
        except (OSError, ValueError):
            pass
    if not given or not re.fullmatch(r'\d+\.\d+\.\d+', given):
        raise SystemExit('the game version is unknown: give --version (for example --version 4.6.2)')
    return given, label or f'Stellaris {given}'


class Translation:
    """A manifest subtree translated through what self-location found: every address by the map (one not found is a
    problem, or a note inside `evidence`), addresses inside free text where they map, keys of tables keyed by address,
    each routine's SHA-256 re-read from the new executable, each byte string at a site re-read, a patch's fields that
    reach outside its routine re-encoded for the new place, and the TLS offsets and copied source lines
    (self_locate.TLS_KEYS, LINE_KEYS) through self-location's TLS map and the found code."""

    def __init__(self, plan, exe, result, source):
        import self_locate_header
        self.plan, self.exe, self.result = plan, exe, result
        self.resolve = self_locate._resolver(plan, result)
        self.external = self_locate_header._external_fields
        self.lines = {old: self_locate.line_value(plan, exe, result, sites)
                      for old, sites in self_locate.line_fields(source, plan).items()}
        self.special = {}
        for table, kind in ((self_locate.TLS_KEYS, 'tls'), (self_locate.LINE_KEYS, 'line')):
            for record_path, keys in table.items():
                for key in keys:
                    self.special[f'{record_path}.{key}'] = kind

    def address(self, value, path, problems, notes):
        new = self.resolve(value)
        if new is None:
            (notes if '.evidence' in path else problems).append(f'{path}: {value:#x} not found in the new build')
            return value
        return new

    def text(self, value):
        def one(match):
            x = int(match.group(0), 16)
            new = self.resolve(x) if x >= self_locate.FLOOR else None
            return hex(new) if new is not None else match.group(0)
        return HEX.sub(one, value)

    def special_value(self, kind, value, path, problems):
        if kind == 'tls':
            new = self.result.tls.get(value)
        else:
            new = self.lines.get(value)
        if new is None:
            problems.append(f'{path}: the {"TLS offset" if kind == "tls" else "source line"} {value:#x} was not found')
            return value
        return new

    def __call__(self, node, problems, notes, path=''):
        if isinstance(node, dict):
            out = {}
            keyed = [k for k in node if HEX.fullmatch(k) and int(k, 16) >= self_locate.FLOOR]
            for key, value in node.items():
                child = f'{path}.{key}' if path else key
                new_key = hex(self.address(int(key, 16), f'{path}[{key}]', problems, notes)) if key in keyed else key
                if child in self.special and isinstance(value, str) and HEX.fullmatch(value):
                    out[new_key] = hex(self.special_value(self.special[child], int(value, 16), child, problems))
                elif isinstance(value, str) and HEX.fullmatch(value) and key != 'offset' and not key.endswith('mask') and \
                        int(value, 16) >= self_locate.FLOOR and key not in ('sha256',) + BYTE_KEYS:
                    out[new_key] = hex(self.address(int(value, 16), child, problems, notes))
                elif isinstance(value, str) and key not in ('sha256',) + BYTE_KEYS and not HEX.fullmatch(value) and \
                        HEX.search(value):
                    out[new_key] = self.text(value)
                elif isinstance(value, (dict, list)):
                    out[new_key] = self(value, problems, notes, child)
                else:
                    out[new_key] = value
            if {'rva', 'size', 'sha256'} <= out.keys() and isinstance(out['size'], int):
                out['sha256'] = hashlib.sha256(self.exe.read(int(out['rva'], 16), out['size'])).hexdigest()
            site_key = 'site' if 'site' in out else ('rva' if 'rva' in out else None)
            if site_key and isinstance(out[site_key], str) and HEX.fullmatch(out[site_key]) and isinstance(out.get('original'), str):
                old_site, new_site = int(node[site_key], 16), int(out[site_key], 16)
                length = len(bytes.fromhex(out['original'].replace(' ', '')))
                out['original'] = self.exe.read(new_site, length).hex()
                if isinstance(out.get('patched'), str):
                    out['patched'] = self.patched(old_site, new_site, bytes.fromhex(node['patched'].replace(' ', '')),
                                                  f'{path}.patched', problems)
            return out
        if isinstance(node, list):
            out = []
            for i, value in enumerate(node):
                if isinstance(value, str) and HEX.fullmatch(value) and int(value, 16) >= self_locate.FLOOR:
                    out.append(hex(self.address(int(value, 16), f'{path}[{i}]', problems, notes)))
                else:
                    out.append(self(value, problems, notes, f'{path}[{i}]'))
            return out
        return node

    def patched(self, old_site, new_site, patched, path, problems):
        """The patch for the new place: its RIP and branch fields that reach outside the routine re-encoded."""
        fp = next((f for f in self.plan.fingerprints if f.rva <= old_site < f.rva + f.size), None)
        if fp is None:
            problems.append(f'{path}: the patched site is in no fingerprint')
            return patched.hex()
        out = bytearray(patched)
        for offset, width, end, target in self.external(old_site, bytes(patched), fp):
            new_target = self.resolve(target)
            if new_target is None:
                problems.append(f'{path}: the patch reaches {target:#x}, not found in the new build')
                return patched.hex()
            out[offset:offset + width] = (new_target - (new_site + end)).to_bytes(4, 'little', signed=True)
        return bytes(out).hex()


def listing(exe, rva, size, mark=None):
    """Up to LISTING instructions from `rva` (from the block holding `mark`, when given)."""
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    start = rva if mark is None else rva + max(0, mark - 16)
    out = []
    for ins in cs.disasm(exe.read(start, min(size, 512)), start):
        out.append(f'{ins.address:#010x}  {ins.mnemonic} {ins.op_str}')
        if len(out) == LISTING:
            break
    return out


def leaves(node, path, out):
    """Every leaf of a manifest subtree by path, review evidence and notes aside."""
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


def previous_exe(given, source_id, source):
    """The previous build's executable: --old-exe, else the loader's archive copy; its hash must be the manifest's."""
    path = Path(given) if given else ARCHIVE / f'{source_id}.exe'
    if not path.exists():
        if given:
            raise SystemExit(f'{path}: no such file')
        return None
    if hashlib.sha256(path.read_bytes()).hexdigest() != source['executable']['sha256']:
        raise SystemExit(f'{path} is not the executable of {source_id}')
    return path


def porter_draft(source, source_id, old_exe, new_exe, workers):
    """The porter's graded draft of the previous manifest on the new executable, in memory (writes nothing)."""
    import build_map
    import defines_map
    import port_new_build
    rows = defines_map.scan(build_map.Image(new_exe))
    port_new_build.fill_define_moves(defines_map.scan(build_map.Image(old_exe)), rows)
    bmap = build_map.build(old_exe, new_exe, workers)
    graded = port_new_build.grade(source, bmap, source_id)
    return graded['draft'], graded['features'], bmap


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('exe')
    ap.add_argument('--version')
    ap.add_argument('--old-exe', help="the previous build's stellaris.exe (default: the loader's archive copy, if any)")
    ap.add_argument('--no-old-exe', action='store_true', help="never use the loader's archive copy")
    ap.add_argument('--workers', type=int, default=2, help='processes for the porter\'s map (with the previous exe)')
    ap.add_argument('--no-fixtures', action='store_true')
    ap.add_argument('--into', help='write the build folder here instead of research/builds (the repository untouched)')
    ap.add_argument('--treat-as-new', action='store_true', help='port a build the repository already knows (tests)')
    a = ap.parse_args(argv)
    exe_path = Path(a.exe).resolve()
    if not exe_path.exists():
        raise SystemExit(f'{exe_path}: no such file')
    exe = self_locate.Exe(exe_path)
    known = known_builds()
    if exe.sha256 in known and not a.treat_as_new:
        print(f'{exe_path.name} is build {known[exe.sha256]}, which the repository already supports: nothing to port')
        return 0
    version, label = game_version(exe_path, a.version)
    build_id = f'{version.replace(".", "_")}_{exe.sha256[:8]}'
    source_id, source, plan = newest_with_plan()
    out_dir = Path(a.into) / build_id if a.into else ROOT / 'research/builds' / build_id
    if not a.into and out_dir.exists():
        raise SystemExit(f'{out_dir} exists (a build already in the repository): port into another folder with --into')
    print(f'{exe_path.name}: SHA-256 {exe.sha256}, build {build_id}; self-location with the plan of {source_id}')
    result = self_locate.locate(plan, exe)
    print(f'  {result.summary()}')
    translation = Translation(plan, exe, result, source)

    import generate_build_adapters as gba
    import port_new_build
    manifest = copy.deepcopy(source)
    manifest['build_id'] = build_id
    manifest['game_label'] = label
    manifest['executable'] = dict(manifest['executable'], sha256=exe.sha256, size=exe_path.stat().st_size,
                                  image_size=exe.image.image_size, timestamp=exe.image.timestamp)
    stable = list(source.get('stable', {}).get('features', []))
    rows = {name: result.rows.get(name) for name in stable}
    ported, review, problems_by = [], {}, {}
    sections_of = {name: ([name] if name in source else []) + port_new_build.FEATURE_SECTIONS.get(name, []) for name in gba.FEATURES}
    translated, section_problems, notes = {}, {}, []
    # The build guard: every build's adapter holds it, and no start runs without it.
    guard = self_locate.GUARD
    guard_problems = []
    translated[('routines', guard)] = translation(source['routines'][guard], guard_problems, notes, f'routines.{guard}')
    section_problems[('routines', guard)] = guard_problems
    guard_row = result.rows.get(guard)
    guard_missing = (not guard_row or not guard_row[0]) and 'the multiplayer guard routine was not found' or \
        (guard_problems and f'the multiplayer guard: {guard_problems[0]}')
    for name in stable:
        if guard_missing:
            review[name] = dict(reason=f'nothing ports without the build guard: {guard_missing}', routine=None, size=None,
                                first_difference=None)
            continue
        row = rows.get(name)
        if not row or not row[0]:
            ok, how_, why, i = row if row else (False, 'not_located', 'no row in the plan', None)
            review[name] = dict(reason=why, routine=plan.fingerprints[i].rva if i is not None else None,
                                size=plan.fingerprints[i].size if i is not None else None,
                                first_difference=result.differs.get(name))
            continue
        problems = []
        row_paths = [p for p, _ in plan.rows.get(name, {}).get('addresses', [])]
        extra = [p.split('.')[0].split('[')[0] for p in row_paths if not p.startswith('routines.')]
        extra_routines = [p.split('.')[1].split('[')[0] for p in row_paths if p.startswith('routines.')]
        for s in dict.fromkeys(list(sections_of[name]) + extra + (['routines'] if extra_routines else [])):
            names_ = list(dict.fromkeys(gba.NEEDS.get(name, []) + extra_routines))
            parts = [(('routines', r), source['routines'][r], f'routines.{r}') for r in names_ if r in source['routines']] \
                if s == 'routines' else ([((s, None), source[s], s)] if s in source else [])
            for key, node, path in parts:
                if key not in translated:
                    found = []
                    translated[key] = translation(node, found, notes, path)
                    section_problems[key] = found
                problems += section_problems[key]
        if problems:
            review[name] = dict(reason=f'found by self-location, but {len(problems)} reviewed facts its tool uses were not '
                                       f'(e.g. {problems[0]}): re-derive them with tools/{name}.py (or the tool of its section)',
                                routine=None, size=None, first_difference=None)
            problems_by[name] = problems
        else:
            ported.append(name)
    unconditional_gaps = {}
    for s in UNCONDITIONAL:
        if s in source and (s, None) not in translated:
            found = []
            translated[(s, None)] = translation(source[s], found, notes, s)
            unconditional_gaps[s] = found
    # The new manifest: the ported features' sections translated, every other feature disabled with its reason.
    for (s, r), value in translated.items():
        if r is None:
            manifest[s] = value
        else:
            manifest['routines'][r] = value
    old_exe = None if a.no_old_exe and not a.old_exe else previous_exe(a.old_exe, source_id, source)
    porter_notes = {}
    porter = None
    if old_exe is not None:
        print(f'  the porter, with {old_exe.name} as the previous build ({a.workers} processes)')
        draft, graded, bmap = porter_draft(source, source_id, old_exe, exe_path, a.workers)
        porter = graded
        # Stable features self-location found: the porter cross-checks every value both translate (the TLS-valued
        # and copied-line keys aside: only self-location proves those). Its grade is per section and knows neither
        # normalisation, so it is reported, not obeyed.
        proven_only = {f'{rp}.{k}' for table in (self_locate.TLS_KEYS, self_locate.LINE_KEYS) for rp, ks in table.items() for k in ks}
        for name in list(ported):
            status = graded.get(name, {}).get('status')
            parts = []
            for (s, r), value in translated.items():
                if s == 'routines':
                    if r in gba.NEEDS.get(name, []) or any(p.startswith(f'routines.{r}') for p, _ in
                                                          plan.rows.get(name, {}).get('addresses', [])):
                        parts.append((f'routines.{r}', value, draft['routines'].get(r)))
                elif s in sections_of[name] or any(p.split('.')[0].split('[')[0] == s for p, _ in
                                                   plan.rows.get(name, {}).get('addresses', [])):
                    parts.append((s, value, draft.get(s)))
            differ = None
            for label, ours, theirs in parts:
                la, lb = leaves(ours, label, {}), leaves(theirs, label, {})
                d = [k for k in sorted(set(la) & set(lb)) if la[k] != lb[k] and k not in proven_only]
                if d:
                    differ = f'{d[0]}: self-location {la.get(d[0])}, porter {lb.get(d[0])}'
                    break
            if differ:
                ported.remove(name)
                review[name] = dict(reason=f'self-location and the porter disagree at {differ}', routine=None, size=None,
                                    first_difference=None)
            elif status != 'unique':
                porter_notes[name] = f'the porter grades its sections {status}; self-location proved its routines'
        # Features outside the stable set: the porter's draft, when it grades them unique.
        for name, entry in graded.items():
            if name in stable or entry.get('status') != 'unique' or name not in manifest['features']:
                continue
            for s in dict.fromkeys(entry.get('sections', [])):
                if s in draft and s != 'routines' and (s, None) not in translated:
                    manifest[s] = draft[s]
            for r in gba.NEEDS.get(name, []):
                if r in draft.get('routines', {}) and ('routines', r) not in translated:
                    manifest['routines'][r] = draft['routines'][r]
            ported.append(name)
        for name, entry in manifest['features'].items():
            if name in ported and entry.get('state') == 'disabled' and source['features'][name]['state'] != 'disabled':
                entry['state'] = source['features'][name]['state']
                entry.pop('reason', None)
    for name, entry in manifest['features'].items():
        if name in ported or entry['state'] == 'disabled':
            continue
        entry['state'] = 'disabled'
        entry['reason'] = review[name]['reason'] if name in review else \
            'outside the stable set: not ported without the previous executable'
    manifest['stable'] = dict(manifest.get('stable', {}), features=[n for n in stable if n in ported])
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / 'manifest.json').write_text(json.dumps(manifest, indent=1) + '\n', encoding='utf-8', newline='\n')
    report = report_text(build_id, version, exe, exe_path, source_id, result, stable, ported, review, plan,
                         old_exe, source, porter, porter_notes)
    for s, gaps in unconditional_gaps.items():
        if gaps:
            report += (f'\n## {s}\n\nThe adapter holds `{s}` for every build; no ported feature reads it. {len(gaps)} of its '
                       f'values were not found and keep the reviewed build\'s (e.g. {gaps[0]}): its feature tool re-derives them.\n')
    (out_dir / 'PORT_REPORT.md').write_text(report, encoding='utf-8', newline='\n')
    print(f'  {len(ported)} of {len(stable)} stable features ported automatically; {len(review)} need review')
    print(f'  wrote {out_dir / "manifest.json"} and {out_dir / "PORT_REPORT.md"}')
    if not a.into:
        subprocess.run([sys.executable, str(ROOT / 'tools/generate_build_adapters.py')], check=True)
        if not a.no_fixtures:
            report_doc = dict(build_id=build_id)
            (ROOT / 'research/private' / build_id).mkdir(parents=True, exist_ok=True)
            port_new_build.run_fixtures(report_doc, exe_path)
            failed = [t for t, r in report_doc['fixtures'].items() if not r.get('ok')]
            print(f'  fixtures: {len(report_doc["fixtures"]) - len(failed)} passed' + (f', failed: {failed}' if failed else ''))
    return 0 if not review else 2


def report_text(build_id, version, exe, exe_path, source_id, result, stable, ported, review, plan, old_exe, source,
                porter, porter_notes=None):
    lines = [f'# Port report: {build_id}', '',
             f'- Game version {version}; executable `{exe_path.name}`, SHA-256 `{exe.sha256}`.',
             f'- Matched against the stable set of `{source_id}` by self-location (tools/self_locate.py).',
             f'- {len([n for n in stable if n in ported])} of {len(stable)} stable features ported automatically; '
             f'{len([n for n in stable if n in review])} need review.',
             f'- The previous executable: ' + (f'`{old_exe.name}`; the porter (tools/port_new_build.py) mapped every '
                                                f'feature, and {len([n for n in ported if n not in stable])} outside the '
                                                f'stable set ported too.' if old_exe else
                                                'not at hand: features outside the stable set are not ported (give '
                                                '--old-exe).'), '',
             '| Feature | Status | How, or why not | Routine | First difference |', '|---|---|---|---|---|']
    for name in stable:
        if name in ported:
            how = result.rows[name][1].replace('_', ' ')
            if porter_notes and name in porter_notes:
                how += f' ({porter_notes[name]})'
            lines.append(f'| {name} | ported | {how} | | |')
        else:
            r = review[name]
            routine = f'`{r["routine"]:#x}`' if r['routine'] is not None else ''
            first = f'+{r["first_difference"]:#x}' if r.get('first_difference') is not None else ''
            lines.append(f'| {name} | NEEDS REVIEW | {r["reason"]} | {routine} | {first} |')
    lines += ['', '## Needs review', '']
    for name, r in review.items():
        lines.append(f'### {name}')
        lines.append('')
        lines.append(f'{r["reason"]}.')
        if r['routine'] is not None:
            where = result.mapping.get(r['routine'])
            if where is not None:
                lines += ['', f'Where the reviewed routine `{r["routine"]:#x}` should now be (`{where:#x}`, from the code '
                          f'that calls or names it), from its first difference:', '']
                new = listing(exe, where, r['size'] or 64, r.get('first_difference'))
                if old_exe is not None:
                    old = listing(self_locate.Exe(old_exe), r['routine'], r['size'] or 64, r.get('first_difference'))
                    width = max([len(x) for x in old] + [20])
                    lines += ['```', f'{"reviewed (" + source["build_id"] + ")":{width}}  |  new']
                    lines += [f'{o:{width}}  |  {n}' for o, n in zip(old + [''] * len(new), new + [''] * len(old))][:LISTING]
                    lines.append('```')
                else:
                    lines += ['```', *new, '```']
            else:
                lines += ['', f'No located code names the reviewed routine `{r["routine"]:#x}`: find it by its tool '
                          '(tools/<feature>.py) or with the previous executable (`--old-exe`).']
        lines.append('')
    lines += ['## Next', '',
              'Review each NEEDS REVIEW feature with its tool (`tools/<feature>.py`, check mode then write mode) and the '
              'routine named above; record each decision in `review.json`; run the suite; then open a pull request with '
              '`research/builds/' + build_id + '/` (never the executable).', '']
    return '\n'.join(lines)


if __name__ == '__main__':
    sys.exit(main())
