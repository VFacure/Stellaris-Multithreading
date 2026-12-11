"""Port the extension to a game build it does not know, in one command: for contributors and their agents.

    python tools/port.py <stellaris.exe> [--version 4.6.2] [--label "<game label>"]
        [--old-exe <the previous build's stellaris.exe> | --no-old-exe] [--workers 2]
        [--no-fixtures] [--into <folder>] [--treat-as-new]

What it does:
 1. Hashes the executable. A build the repository already supports is reported and left alone (`--treat-as-new` ports
    it anyway, for the tests); a build whose folder holds this tool's own port is ported again (step 5). The build id is
    <version with underscores>_<first 8 hex of its SHA-256>; the version is `--version`, else the `version` the game's
    launcher-settings.json beside the executable names, else (ported again) the build id's.
 2. Self-location (tools/self_locate.py) with the newest reviewed build's plan: every stable feature whose routines are
    found byte for byte (relocations and the two proven normalisations aside) at consistent addresses is ported
    automatically, its manifest sections translated through what was found.
 3. With the previous build's executable (`--old-exe`, or the loader's archive in Documents\\Paradox Interactive\\
    Stellaris\\stellaris_mt_exe_archive; `--no-old-exe` never uses the archive), the porter (tools/port_new_build.py,
    `--workers` processes) maps every feature too; a stable feature is ported only when the porter and self-location
    agree on every address, and a feature outside the stable set when the porter grades it `unique`. Without it, every
    feature outside the stable set needs review.
 4. The draft: every section, the ported ones translated, the rest as the porter translated them (or, without the
    previous executable, as the reviewed build has them), written to research/private/<id>/draft_manifest.json for
    review. Every feature tool's check and write modes take it as --manifest.
 5. research/builds/<id>/review.json, when it exists (the format of tools/port_new_build.py's apply_review: "set",
    "from_discovery", "write_tools" and "features"), applied on top of the draft: a feature it qualifies counts as
    reviewed; one it disables stays off with its note. Run the tool again after each review.
 6. The manifest, research/builds/<id>/manifest.json: the ported and reviewed features; every feature that needs one
    left off is left off too (and every feature whose tool reads a section left off with its own feature), and
    every section and routine no qualified feature reads is removed
    (tools/generate_build_adapters.py trim()), so it holds only facts about this build, and the generator accepts it.
    Every feature not qualified is `disabled`, with the reason; the `stable` list is the reviewed build's, less what is
    left off. Then research/builds/<id>/PORT_REPORT.md: each stable feature ported, reviewed or NEEDS REVIEW, with
    the routine, the first differing offset, and the reviewed and new code side by side where both executables are at
    hand. Then, with the previous executable, tests/ported_addresses.json (the tests' addresses in this build, as
    tools/port_new_build.py writes it), the adapters (tools/generate_build_adapters.py) and the feature tools' fixtures
    against the executable (`--no-fixtures` skips them).
 7. Writes nothing outside the repository (research/builds/<id>/, src/adapters/, tests/ported_addresses*, and the
    git-ignored research/private/<id>/;
    `--into` writes the build folder and the draft elsewhere, checks the manifest with the generator, and touches nothing
    in the repository), never copies the executable, never starts the game, never downloads anything.
Exit status: 0 every stable feature ported or reviewed, 2 some left off or a fixture failed, 1 an error.
"""
from __future__ import annotations

import argparse
import contextlib
import copy
import hashlib
import io
import json
import os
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
# What every manifest holds whatever its features.
CORE = ('schema', 'build_id', 'game_label', 'executable', 'features', 'routines', 'stable')
REPORT = 'PORT_REPORT.md'
SIGNATURE = 'Written by `tools/port.py`'


def known_builds():
    """{executable sha256: build id} of every build folder in the repository."""
    out = {}
    for path in sorted((ROOT / 'research/builds').glob('*/manifest.json')):
        m = json.loads(path.read_text(encoding='utf-8'))
        out[m['executable']['sha256']] = m['build_id']
    return out


def own_port(folder: Path) -> bool:
    """Whether the build folder holds a port this tool wrote: its PORT_REPORT.md, by that exact name, says so. (On
    Windows port_new_build's port_report.md is the same file, and then names port_new_build instead.)"""
    try:
        return REPORT in os.listdir(folder) and SIGNATURE in (folder / REPORT).read_text(encoding='utf-8')
    except OSError:
        return False


def newest_with_plan(exclude=None):
    """The newest reviewed build that has a stable set and a self-location plan: (build id, manifest, plan)."""
    best = None
    for path in sorted((ROOT / 'research/builds').glob('*/manifest.json')):
        build = path.parent.name
        if build == exclude:
            continue
        doc = self_locate.read_plan(build)
        if doc is None:
            continue
        key = tuple(int(x) for x in build.split('_')[:3])
        if best is None or key > best[0]:
            best = (key, build, json.loads(path.read_text(encoding='utf-8')), self_locate.Plan.from_json(doc))
    if best is None:
        raise SystemExit('no reviewed build has a self-location plan (research/builds/<id>/self_locate.json.gz)')
    return best[1:]


def game_version(exe: Path, given: str | None, fallback: str | None = None):
    """(version, label): --version, else the game's launcher-settings.json beside the executable, else `fallback`."""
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
    given = given or fallback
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

    def text(self, value, path, notes):
        """Free text with every address it names mapped; each one not found goes to `notes`, the text keeping it."""
        def one(match):
            x = int(match.group(0), 16)
            if x < self_locate.FLOOR:
                return match.group(0)
            new = self.resolve(x)
            if new is None:
                notes.append(f'{path}: {x:#x} not found in the new build')
                return match.group(0)
            return hex(new)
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
                    out[new_key] = self.text(value, child, notes)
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


PATH_PART = re.compile(r'([^.\[\]]+)|\[(\d+)\]')


def at(node, path):
    """The value at a manifest path (`section.key[2].field`), or None."""
    for key, index in PATH_PART.findall(path):
        try:
            node = node[int(index)] if index else node[key]
        except (KeyError, IndexError, TypeError):
            return None
    return node


def put(node, path, value):
    parts = [int(index) if index else key for key, index in PATH_PART.findall(path)]
    for part in parts[:-1]:
        node = node[part]
    node[parts[-1]] = value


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


def generator_check(manifest_path):
    """None when tools/generate_build_adapters.py accepts the manifest (load() and adapter_header()), else why not."""
    import generate_build_adapters as gba
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            manifest, mask = gba.load(manifest_path)
            gba.adapter_header(manifest, mask)
    except SystemExit as e:
        return str(e)
    except (KeyError, TypeError, ValueError) as e:
        return f'{type(e).__name__}: {e}'
    return None


def write_json(path: Path, doc) -> None:
    path.write_text(json.dumps(doc, indent=1) + '\n', encoding='utf-8', newline='\n')


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('exe')
    ap.add_argument('--version')
    ap.add_argument('--label', help="the game's label (default: the version launcher-settings.json names)")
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
    builds = Path(a.into) if a.into else ROOT / 'research/builds'
    previous_id = known.get(exe.sha256)
    if previous_id and not a.treat_as_new and not own_port(ROOT / 'research/builds' / previous_id):
        print(f'{exe_path.name} is build {previous_id}, which the repository already supports: nothing to port')
        return 0
    version, label = game_version(exe_path, a.version,
                                  '.'.join(previous_id.split('_')[:3]) if previous_id else None)
    label = a.label or label
    build_id = f'{version.replace(".", "_")}_{exe.sha256[:8]}'
    out_dir = builds / build_id
    again = out_dir.exists() and own_port(out_dir)
    if not a.into and out_dir.exists() and not again:
        raise SystemExit(f'{out_dir} exists (a build already in the repository): port into another folder with --into')
    private = Path(a.into) / f'{build_id}.private' if a.into else ROOT / 'research/private' / build_id
    # Ported again: the build's own folder may hold its self-location plan by now; the port starts from the reviewed one.
    source_id, source, plan = newest_with_plan(exclude=build_id if again else None)
    print(f'{exe_path.name}: SHA-256 {exe.sha256}, build {build_id}; self-location with the plan of {source_id}'
          + ('; ported again over this tool\'s earlier port' if again else ''))
    result = self_locate.locate(plan, exe)
    print(f'  {result.summary()}')
    translation = Translation(plan, exe, result, source)

    import generate_build_adapters as gba
    import port_new_build
    manifest = copy.deepcopy(source)
    manifest['build_id'] = build_id
    manifest['game_label'] = label
    # The new executable's own facts; nothing of the previous build's (its file size, its Steam depots).
    manifest['executable'] = dict(sha256=exe.sha256, file_size=exe_path.stat().st_size,
                                  machine=source['executable'].get('machine', '0x8664'),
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
    # The routines and sections each ported feature's plan row holds, beside those its adapter needs (gba.NEEDS).
    row_routines, row_sections = {}, {}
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
        row_routines[name], row_sections[name] = extra_routines, extra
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
    # The draft: the ported features' sections translated; every other section as the reviewed build has it, or below
    # as the porter translated it.
    for (s, r), value in translated.items():
        if r is None:
            manifest[s] = value
        else:
            manifest['routines'][r] = value
    # The addresses self-location did not find in review notes, evidence and other free text: the value keeps the
    # reviewed build's. {path: (the value, why)}; the porter maps them below, and the report lists those left.
    unmapped = {}
    for n in notes:
        p, _, why = n.partition(': ')
        if p not in unmapped:
            unmapped[p] = (copy.deepcopy(at(manifest, p)), why)
    old_exe = None if a.no_old_exe and not a.old_exe else previous_exe(a.old_exe, source_id, source)
    porter_notes = {}
    porter = bmap = None
    others = []                    # features outside the stable set the porter ported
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
            for label_, ours, theirs in parts:
                la, lb = leaves(ours, label_, {}), leaves(theirs, label_, {})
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
        # Every section and routine self-location did not translate for a ported stable feature: the porter's (the
        # unconditional ones too, which self-location translates only as far as it reaches, and those of features
        # left for review, which keep self-location's gaps otherwise).
        mine = {('routines', guard)}
        for name in ported:
            mine |= {(s, None) for s in sections_of[name] + row_sections.get(name, [])}
            mine |= {('routines', r) for r in gba.NEEDS.get(name, []) + row_routines.get(name, [])}
        mine &= set(translated)
        for s, value in draft.items():
            if s not in CORE and (s, None) not in mine:
                manifest[s] = copy.deepcopy(value)
        for r, value in draft.get('routines', {}).items():
            if ('routines', r) not in mine:
                manifest['routines'][r] = copy.deepcopy(value)
        unconditional_gaps = {s: g for s, g in unconditional_gaps.items() if (s, None) in mine}
        # Each value self-location left unmapped: the porter's, where it maps it (notes and evidence are not
        # cross-checked above; the adapter reads neither).
        for p in list(unmapped):
            theirs = at(draft, p)
            if theirs is not None and theirs != at(source, p) and at(manifest, p) == unmapped[p][0]:
                put(manifest, p, copy.deepcopy(theirs))
                del unmapped[p]
        # Features outside the stable set: ported when the porter grades them unique.
        for name, entry in graded.items():
            if name in stable or name not in manifest['features']:
                continue
            if entry.get('status') == 'unique':
                others.append(name)
    for name, entry in manifest['features'].items():
        if name in ported or name in others:
            if entry.get('state') == 'disabled' and source['features'][name]['state'] != 'disabled':
                entry['state'] = source['features'][name]['state']
            entry.pop('reason', None)
            continue
        if entry['state'] == 'disabled':
            continue
        entry['state'] = 'disabled'
        if name in review:
            entry['reason'] = review[name]['reason']
        elif porter is not None:
            entry['reason'] = f'outside the stable set: the porter grades it {porter.get(name, {}).get("status", "unknown")}'
        else:
            entry['reason'] = 'outside the stable set: not ported without the previous executable'
    out_dir.mkdir(parents=True, exist_ok=True)
    private.mkdir(parents=True, exist_ok=True)
    manifest_path = out_dir / 'manifest.json'
    # The defines map of the new executable, which the feature tools that resolve defines by name read (as
    # tools/port_new_build.py writes it).
    import build_map
    import defines_map
    write_json(private / 'defines_map.json', defines_map.scan(build_map.Image(exe_path)))
    # review.json, on the whole draft: the decisions, the reviewed values, the feature tools' write modes.
    reviewed, left_by_review, review_summary = [], {}, None
    review_path = out_dir / 'review.json'
    if review_path.exists():
        write_json(manifest_path, manifest)
        doc = json.loads(review_path.read_text(encoding='utf-8'))
        unknown = [n for n in doc.get('features', {}) if n not in manifest['features']]
        if unknown:
            raise SystemExit(f'{review_path}: unknown features {unknown}')
        state_before = {n: e['state'] for n, e in manifest['features'].items()}
        report_doc = {}
        port_new_build.apply_review(build_id, exe_path, report_doc, folder=out_dir, private=private)
        failed_tools = [t for t, r in report_doc['review']['write_tools'].items() if not r['ok']]
        if failed_tools:
            raise SystemExit(f'{review_path}: write mode failed for {failed_tools}: '
                             + '; '.join(report_doc['review']['write_tools'][t]['last'] for t in failed_tools))
        manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
        for name, decision in doc.get('features', {}).items():
            entry = manifest['features'][name]
            if entry['state'] in gba.QUALIFIED:
                entry.pop('reason', None)
                if state_before[name] not in gba.QUALIFIED:
                    reviewed.append(name)
                review.pop(name, None)
            else:
                why = decision.get('reason') or decision.get('note') or 'left off by review'
                entry['reason'] = why
                left_by_review[name] = why
                if name in ported:
                    ported.remove(name)
                if name in others:
                    others.remove(name)
                if name in stable:
                    review[name] = dict(reason=f'left off by review: {why}', routine=None, size=None, first_difference=None)
        review_summary = report_doc['review']
    write_json(private / 'draft_manifest.json', manifest)
    qualified = lambda n: manifest['features'][n]['state'] in gba.QUALIFIED  # noqa: E731
    manifest['stable'] = dict(manifest.get('stable', {}), features=[n for n in stable if qualified(n)])
    # The manifest: what the generator accepts with these features off (trim), and only facts about this build: every
    # section and routine no qualified feature reads goes.
    trimmed, dropped = {}, []
    while True:
        more, gone = gba.trim(manifest)
        trimmed.update(more)
        dropped += gone
        # A feature whose tool reads a section the generator removed with that section's own feature cannot be proven
        # on this build (mega_scores checks its profiler flag against component_weights): it is left off too.
        blind = {n: lost for n, e in manifest['features'].items() if e['state'] in gba.QUALIFIED
                 for lost in [[s for s in sections_of[n] if s in source and s not in manifest]] if lost}
        if not blind:
            break
        for name, lost in blind.items():
            manifest['features'][name]['state'] = 'disabled'
            trimmed[name] = (f'reads the {" and ".join(lost)} section{"s" if len(lost) > 1 else ""}, which this build '
                             'leaves off')
    for name, why in trimmed.items():
        manifest['features'][name]['reason'] = why
        for group in (ported, others, reviewed):
            if name in group:
                group.remove(name)
        if name in stable:
            review[name] = dict(reason=f'left off with what it needs: it {why}', routine=None, size=None,
                                first_difference=None)
    on = [n for n in manifest['features'] if qualified(n)]
    readers = {s for n in on for s in sections_of[n]}
    readers |= {s for n in on for p, _ in plan.rows.get(n, {}).get('addresses', []) for s in [p.split('.')[0].split('[')[0]]}
    unread = [s for s in manifest if s not in CORE and s not in readers]
    for s in unread:
        del manifest[s]
    needed = {guard} | {r for n in on for r in gba.NEEDS.get(n, []) + row_routines.get(n, [])}
    unused = [r for r in manifest['routines'] if r not in needed]
    for r in unused:
        del manifest['routines'][r]
    write_json(manifest_path, manifest)
    refused = generator_check(manifest_path)
    report = report_text(build_id, version, exe, exe_path, source_id, result, stable, ported, reviewed, review, plan,
                         old_exe, source, porter, porter_notes, others, again, review_summary, left_by_review,
                         dropped + unread, unused, private)
    for s, gaps in unconditional_gaps.items():
        if gaps:
            kept = 'its section is not in the manifest (no qualified feature reads it)' if s not in manifest else \
                'its feature tool re-derives them'
            report += (f'\n## {s}\n\nSelf-location did not find {len(gaps)} of its values (e.g. {gaps[0]}): {kept}.\n')
    stale = {p: why for p, (value, why) in unmapped.items() if value is not None and at(manifest, p) == value}
    if stale:
        shown = list(stale.items())[:30]
        report += ('\n## Addresses of the reviewed build left in notes and evidence\n\n'
                   f'Self-location did not find these addresses, so {len(stale)} values still name the reviewed build\'s '
                   '(with the previous executable, the porter maps those it can). The adapter reads none of them; some '
                   'feature tools read evidence. Correct each in review: `set` in review.json (the path below), or the '
                   'feature tool\'s write mode.\n\n'
                   + ''.join(f'- `{p}`: {why}\n' for p, why in shown)
                   + (f'- and {len(stale) - len(shown)} more\n' if len(stale) > len(shown) else ''))
    if refused:
        report += f'\n## The adapter generator refused this manifest\n\n{refused}\n'
    (out_dir / REPORT).write_text(report, encoding='utf-8', newline='\n')
    done_stable = [n for n in stable if qualified(n)]
    print(f'  {len(done_stable)} of {len(stable)} stable features ported or reviewed ({len(reviewed)} by review.json); '
          f'{len(review)} left off' + (f'; {len(others)} outside the stable set ported by the porter' if others else ''))
    if trimmed:
        print(f'  left off with what they need: {", ".join(sorted(trimmed))}')
    print(f'  wrote {manifest_path}, {out_dir / REPORT} and the draft {private / "draft_manifest.json"}')
    if refused:
        print(f'  the adapter generator refuses the manifest: {refused}', file=sys.stderr)
        return 1
    fixtures_failed = []
    if not a.into:
        if bmap is not None and build_id != port_new_build.BASE_BUILD:
            # The tests name 4.6.0's addresses; the fixture tests find them in this build through this table.
            count = port_new_build.write_test_addresses(bmap, source_id, build_id)
            print(f'  tests/ported_addresses.json: {count} of the tests\' addresses mapped to {build_id}')
        subprocess.run([sys.executable, str(ROOT / 'tools/generate_build_adapters.py')], check=True)
        if not a.no_fixtures:
            report_doc = dict(build_id=build_id)
            port_new_build.run_fixtures(report_doc, exe_path)
            fixtures_failed = fixture_failures(report_doc['fixtures'], manifest)
            ran = len(report_doc['fixtures'])
            print(f'  fixtures: {ran - len(fixtures_failed)} of {ran} tools passed or have nothing to write here'
                  + (f'; failed: {fixtures_failed}' if fixtures_failed else ''))
            with (out_dir / REPORT).open('a', encoding='utf-8', newline='\n') as f:
                f.write(fixture_text(report_doc['fixtures'], fixtures_failed))
    return 0 if not review and not fixtures_failed else 2


# A fixture tool's section, where it is not the tool's own name (port_new_build.DISCOVERY_SECTION and the rest).
FIXTURE_SECTION = dict(heap_swap='mimalloc_heap', isqrt_sites='isqrt_exact', threat_cache='ai_threat_day_cache',
                       fleet_kernels='fleet_trace', galaxy_offscreen='galaxy_offscreen_skip',
                       logistics_cache='logistics_class_cache', ai_code_patches='code_patches',
                       spam_loops='spam_guard', ai_cadence='weekly_ai', path_cache='path_cache')


def fixture_failures(results, manifest):
    """The fixture tools that failed although the manifest holds their section (a tool whose section this build leaves
    off has nothing to write)."""
    import port_new_build
    sections = {s for v in port_new_build.FEATURE_SECTIONS.values() for s in v} | set(manifest['features'])
    out = []
    for tool, r in results.items():
        section = FIXTURE_SECTION.get(tool, tool)
        # A tool named for no section (the kernel extractors, the loader, the defines) must always pass.
        if not r.get('ok') and (section in manifest or section not in sections):
            out.append(tool)
    return out


def fixture_text(results, failed):
    lines = ['', '## Fixtures', '', '| Tool | Result |', '|---|---|']
    for tool, r in results.items():
        result = 'ok' if r.get('ok') else ('FAILED: ' if tool in failed else 'nothing to write (its section is left off): ') \
            + r.get('last', '').replace('|', '/')[:200]
        lines.append(f'| `{tool}` | {result} |')
    return '\n'.join(lines) + '\n'


def report_text(build_id, version, exe, exe_path, source_id, result, stable, ported, reviewed, review, plan, old_exe,
                source, porter, porter_notes, others, again, review_summary, left_by_review, dropped, unused, private):
    done = [n for n in stable if n in ported or n in reviewed]
    lines = [f'# Port report: {build_id}', '',
             f'{SIGNATURE}; the game was not launched.', '',
             f'- Game version {version}; executable `{exe_path.name}`, SHA-256 `{exe.sha256}`.',
             f'- Matched against the stable set of `{source_id}` by self-location (tools/self_locate.py).',
             f'- {len([n for n in stable if n in ported])} of {len(stable)} stable features ported automatically'
             + (f', {len([n for n in stable if n in reviewed])} by review.json' if reviewed else '')
             + f'; {len([n for n in stable if n not in done])} left off and listed for review.',
             f'- The previous executable: ' + (f'`{old_exe.name}`; the porter (tools/port_new_build.py) mapped every '
                                                f'feature, and {len(others)} outside the stable set ported too'
                                                + (f' ({", ".join(others)})' if others else '') + '.' if old_exe else
                                                'not given: features outside the stable set are not ported (give '
                                                '--old-exe).'),
             f'- review.json: ' + (f'applied ({review_summary["set"]} values set, {review_summary["from_discovery"]} from '
                                   f'discovery, {review_summary["features"]} feature decisions, '
                                   f'{len(review_summary["write_tools"])} write modes run).' if review_summary else
                                   'none yet.') + (' Ported again over this tool\'s earlier port.' if again else ''),
             f'- The draft, every section for review: `{private.name}/draft_manifest.json` in the build\'s private folder '
             '(git-ignored). Values self-location did not translate are the porter\'s, or without the previous '
             'executable the reviewed build\'s.',
             f'- Left out of the manifest, as no qualified feature reads them: {len(dropped)} sections'
             + (f' ({", ".join(sorted(dropped))})' if dropped else '') + f' and {len(unused)} routines.', '',
             '| Feature | Status | How, or why not | Routine | First difference |', '|---|---|---|---|---|']
    for name in stable:
        if name in ported:
            how = result.rows[name][1].replace('_', ' ')
            if porter_notes and name in porter_notes:
                how += f' ({porter_notes[name]})'
            lines.append(f'| {name} | ported | {how} | | |')
        elif name in reviewed:
            lines.append(f'| {name} | reviewed | qualified by review.json | | |')
        else:
            r = review[name]
            routine = f'`{r["routine"]:#x}`' if r['routine'] is not None else ''
            first = f'+{r["first_difference"]:#x}' if r.get('first_difference') is not None else ''
            lines.append(f'| {name} | NEEDS REVIEW | {r["reason"].replace("|", "/")} | {routine} | {first} |')
    lines += ['', '## Needs review', '']
    for name in stable:
        if name not in review:
            continue
        r = review[name]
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
                lines += ['', f'No located code names the reviewed routine `{r["routine"]:#x}`'
                          + (': find it with its feature tool (the draft holds the porter\'s place for it).' if old_exe
                             else ': find it with its feature tool, or give the previous executable (`--old-exe`).')]
        lines.append('')
    if left_by_review:
        lines += ['## Left off by review', ''] + [f'- {n}: {why}' for n, why in left_by_review.items()] + ['']
    lines += ['## Next', '',
              'Review each NEEDS REVIEW feature: its tool (`tools/<feature>.py`, or the tool its section names) in check '
              'mode against the draft (`--manifest`), and its write mode where it has one; read the routine named above. '
              'Record each decision in `research/builds/' + build_id + '/review.json` (`features`: the state and a '
              'note naming the evidence; `write_tools`, `set` or `from_discovery` for the values), then run '
              '`tools/port.py` again: it ports again and applies review.json. A feature left off with what it needs '
              'comes back when that one does. Then build and run the suite, and open a pull request with `research/builds/'
              + build_id + '/` (never the executable).', '']
    return '\n'.join(lines)


if __name__ == '__main__':
    sys.exit(main())
