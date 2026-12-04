"""Triage the logs a player sends: what happened, in plain words, and what to do next.

    python tools/triage_logs.py <folder or files...>

Reads `stellaris_mt.log`, `stellaris_mt_script.log` (and `.previous.log`) and `stellaris_mt_crash.log`, from the
files given or from every folder given (searched recursively). See docs/TRIAGE.md. It reports:
- the loader and DLL versions, whether the extension started, and why not when it did not (an unsupported game build,
  a patched executable, a version mismatch...);
- the active features, and which of them are not the release defaults;
- crash records: the faulting module and address, mapped to the extension's own routines when it is in the game
  executable (both supported builds are checked), or named as the extension's DLL or another program's;
- the spam guard's trips (which loop, which empire or call site), the map end guard's repairs;
- the fleet ceiling's stops;
- the script watch's last report: the mods behind the costliest script;
- then "what to do": a mod to report to its author, a setting to try, or "send the crash dump".

Standard library only. It reads files, writes nothing and never starts the game.
"""
import argparse
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILDS = {'4_6_1_9b78ebc2': '4.6.1', '4_6_0_6b23d65a': '4.6.0'}
STATUS = {
    0: 'started normally',
    1: 'refused its settings (invalid configuration)',
    2: 'did not start: this Stellaris version is not supported',
    3: 'did not start: the game executable was changed by another program or mod (its routines are not the reviewed ones)',
    4: 'did not start: a hook could not be installed',
    5: 'was started twice (another copy was already running)',
    6: 'did not start: a Windows call failed',
}
# Not the release defaults: developer switches, features waiting for evidence and the 1.4 release-off features, from
# the one table that mirrors src/feature_names.hpp (a sibling tool, standard library only).
sys.path.insert(0, str(Path(__file__).resolve().parent))
from hook_overlaps import EVIDENCE_GATED, INJECTOR_ONLY, OBSERVERS, RELEASE_OFF  # noqa: E402

NOT_DEFAULT = OBSERVERS | INJECTOR_ONLY | EVIDENCE_GATED | RELEASE_OFF
# What each spam guard loop is, for the player.
LOOPS = {
    'ethics_repair': ('an empire\'s ethics were repaired again and again', 'a mod that changes ethics or ethic points '
                      '(for example Ethics and Civics Classic) puts an empire over the ethics limit every day'),
    'name_pick': ('the engine kept retrying a name', 'a mod\'s name lists run out of unique names'),
    'species_name': ('the engine kept retrying a species name', 'a species or name-list mod'),
    'trait_pick': ('the engine kept retrying a trait pick', 'a mod\'s species traits cannot all be satisfied'),
}


# ---- Reading -------------------------------------------------------------------------------------------------------
def collect(paths: list[Path]) -> dict:
    """The log files to read, by kind; each folder is searched recursively."""
    found = defaultdict(list)
    names = {'stellaris_mt.log': 'main', 'stellaris_mt_script.log': 'script', 'stellaris_mt_script.previous.log': 'script',
             'stellaris_mt_crash.log': 'crash'}
    for p in paths:
        files = [p] if p.is_file() else sorted(q for q in p.rglob('*') if q.is_file())
        for f in files:
            n = f.name.lower()
            kind = names.get(n) or ('crash' if n.endswith('stellaris_mt_crash.log') else
                                    'script' if n.endswith('stellaris_mt_script.log') else
                                    'main' if n.endswith('stellaris_mt.log') else None)
            if kind:
                found[kind].append(f)
    return found


def read(path: Path) -> list[str]:
    return path.read_text(encoding='utf-8', errors='replace').splitlines()


# ---- Features ------------------------------------------------------------------------------------------------------
def feature_bits() -> tuple[dict, dict]:
    """Bit -> name for both mask words, from the two enums in src/smt_api.hpp (values written as `1ull<<n` or as the
    power of two itself)."""
    text = (ROOT / 'src' / 'smt_api.hpp').read_text(encoding='utf-8')

    def body(head):
        start = text.index('{', text.index(head))
        return text[start:text.index('};', start) + 1]

    def bits(src):
        out = {}
        for m in re.finditer(r'(\w+)\s*=\s*(1ull\s*<<\s*(\d+)|(\d+)(?:ull)?)\s*[,}]', src):
            value = 1 << int(m.group(3)) if m.group(3) else int(m.group(4))
            if value and value & (value - 1) == 0:
                out[value.bit_length() - 1] = m.group(1)
        return out
    return bits(body('enum Feature :')), bits(body('enum class Feature2'))


def decode(mask: int, bits: dict) -> list[str]:
    return [bits.get(b, f'bit {b}') for b in range(64) if mask >> b & 1]


# ---- Crashes -------------------------------------------------------------------------------------------------------
def routines(node, path=''):
    """Every reviewed routine in a manifest section: (path, rva, size)."""
    if isinstance(node, dict):
        if isinstance(node.get('rva'), str) and isinstance(node.get('size'), int) and 'sha256' in node:
            yield path, int(node['rva'], 16), node['size']
        for k, v in node.items():
            if k not in ('externals', 'features'):
                yield from routines(v, f'{path}.{k}' if path else k)
    elif isinstance(node, list):
        for i, v in enumerate(node):
            yield from routines(v, f'{path}[{i}]')


def ours(rva: int) -> list[str]:
    """The extension's reviewed routines (in either supported build) that contain the address."""
    hits = []
    for build, version in BUILDS.items():
        manifest_path = ROOT / 'research' / 'builds' / build / 'manifest.json'
        if not manifest_path.exists():
            continue
        manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
        for key, section in manifest.items():
            if key in ('features', 'executable', 'build_id', 'routines') or not isinstance(section, (dict, list)):
                continue
            for path, start, size in routines(section, key):
                if start <= rva < start + size:
                    hits.append(f'{path} (on {version}, +{rva - start:#x} into it)')
    return hits


def crash_findings(files: list[Path]) -> tuple[list[str], list[str]]:
    lines, todo = [], []
    for f in files:
        for l in read(f):
            m = re.search(r'(crash|heap): exception (0x[0-9a-f]+) at ([^+\s]+)\+(0x[0-9a-f]+), (\w+) address (0x[0-9a-f]+)', l)
            if not m:
                continue
            when = l[:19]
            kind, code, module, rva, access, address = m.groups()
            what = {'0xc0000005': 'an access violation', '0xc0000374': 'heap corruption', '0xc00000fd': 'a stack overflow',
                    '0x80000003': 'a breakpoint'}.get(code, f'exception {code}')
            lines.append(f'- {when}: {what} in {module} at +{rva} ({access} of {address}).')
            if module.lower() == 'stellaris_mt.dll':
                lines.append('  It is inside the extension itself.')
                todo.append('A crash inside stellaris_mt.dll is the extension\'s own bug: send `stellaris_mt_crash.dmp` '
                            'with the logs.')
            elif module.lower() == 'stellaris.exe':
                hit = ours(int(rva, 16))
                if hit:
                    features = sorted({h.split('.')[0].split(' ')[0].split('[')[0] for h in hit})
                    lines.append('  It is inside an engine routine the extension hooks or changes: ' + '; '.join(hit[:3]) +
                                 '. That makes the extension a suspect, not the proven cause: some hooks guard an engine '
                                 'routine against a known engine bug.')
                    todo.append('The crash is in an engine routine the extension hooks (' + ', '.join(features) + '): send '
                                '`stellaris_mt_crash.dmp` with the logs. To tell the two apart, try once with that '
                                'feature set to off in `stellaris_mt.ini`.')
                else:
                    lines.append('  It is in the game\'s own code, outside every routine the extension changes.')
                    todo.append('The crash is in the game\'s own code. Try once with the extension off (rename winmm.dll '
                                'beside stellaris.exe): if it still crashes, it is the game or a mod; if not, send '
                                '`stellaris_mt_crash.dmp` with the logs.')
            else:
                lines.append(f'  It is in {module}, another program\'s code loaded into the game.')
                todo.append(f'The crash is in {module}: check the program that installs it (an overlay, a recorder, an '
                            'antivirus) before anything else.')
    return lines, todo


# ---- The main log --------------------------------------------------------------------------------------------------
def main_findings(files: list[Path]) -> tuple[list[str], list[str]]:
    out, todo = [], []
    first, second = feature_bits()
    for f in files:
        text = read(f)
        out.append(f'### {f}')
        loader = next((l for l in text if l.startswith('Stellaris Multithreading loader')), None)
        out.append(f'- Loader: {loader.split("loader", 1)[1].strip() if loader else "not named"}.')
        for l in text:
            if l.startswith('extension:') and 'is version' in l:
                out.append('- ' + l[len('extension: '):])
                todo.append('The loader (winmm.dll) and the extension (stellaris_mt.dll) are different versions: install '
                            'both files from the same release.')
            if l.startswith('settings:') and 'nothing started' in l:
                out.append('- ' + l)
                todo.append('The settings file could not be read: reinstall, or delete `stellaris_mt.ini` to get the '
                            'release defaults back.')
        status = None
        for l in text:
            m = re.match(r'extension: status (\d+) \([^)]*\), active features (0x[0-9a-f]+), second word (0x[0-9a-f]+)', l)
            if m:
                status = int(m.group(1))
                active = decode(int(m.group(2), 16), first) + decode(int(m.group(3), 16), second)
                out.append(f'- The extension {STATUS.get(status, f"returned status {status}")}.')
                if status == 0:
                    off_default = sorted(set(active) & NOT_DEFAULT)
                    out.append(f'- {len(active)} features active' +
                               (f'; not the release defaults: {", ".join(off_default)}.' if off_default else ', the release defaults.'))
                    racy = [n for n in off_default if n in ('piece_projects', 'piece_diplomacy')]
                    if racy:
                        one = len(racy) == 1
                        names = ' and '.join(f'`{n}`' for n in racy)
                        todo.append(f'{names} {"is" if one else "are"} on, but off by default: a race with the engine '
                                    '(new games crashed with `piece_projects` on). '
                                    f'Turn {"it" if one else "them"} off in `stellaris_mt.ini` first.')
        if status == 2:
            todo.append('This game version is not supported yet. Remove winmm.dll until a version for it is released.')
        elif status == 3:
            todo.append('Another program or mod changed the game executable (for example another engine fix that also '
                        'uses winmm.dll). Only one of them can be installed.')
        elif status in (4, 6):
            todo.append('The extension could not start on this PC: send the logs.')
        # Spam guard trips and repairs.
        trips = [l for l in text if l.startswith('spam_guard ') and 'tripped' in l]
        if trips:
            by = defaultdict(set)
            for l in trips:
                m = re.match(r'spam_guard (\w+) .* day \d+: (scope (\d+)|call site (0x[0-9a-f]+))', l)
                if m:
                    by[m.group(1)].add(m.group(3) or m.group(4))
            for op, scopes in by.items():
                said, cause = LOOPS.get(op, (f'the loop {op} ran far past its normal rate', 'a mod'))
                where = 'empire' if op == 'ethics_repair' else 'call site'
                out.append(f'- Spam guard: {said} ({op}); cut for {len(scopes)} {where}{"s" if len(scopes) != 1 else ""} '
                           f'({", ".join(sorted(scopes)[:5])}).')
                todo.append(f'A runaway loop was cut ({op}): most likely {cause}. The game stays playable; report it to that '
                            'mod\'s author with this log.')
        repairs = [l for l in text if l.startswith('map_end_guard') and 'repair' in l]
        if repairs:
            out.append(f'- Map end guard: {len(repairs)} repairs of a broken engine id set (a known engine bug in new '
                       'modded games; repaired, not a crash).')
        # Fleet ceiling.
        firsts = [l for l in text if re.match(r'fleet_ceiling day \d+: country', l)]
        stopped = sum(int(m.group(1)) for l in text for m in [re.match(r'fleet_ceiling days \d+-\d+: (\d+) military ship orders stopped', l)] if m)
        if firsts or stopped:
            out.append(f'- Fleet ceiling: {len(firsts)} countr{"y" if len(firsts) == 1 else "ies"} reached 4,000 naval '
                       f'capacity; {stopped} warship orders were not queued.')
            todo.append('The fleet ceiling stopped warship orders (no country starts a warship at 4,000 naval capacity or '
                        'more). If that is not wanted, set `naval_capacity = 0` under `[fleet_ceiling]`.')
        if not any(l.startswith('extension:') for l in text):
            out.append('- No start-up line: the loader did not run (winmm.dll is not beside stellaris.exe, or another '
                       'winmm.dll replaced it).')
            todo.append('The extension never started: check that winmm.dll and stellaris_mt.dll are beside stellaris.exe.')
    return out, todo


# ---- The script watch ----------------------------------------------------------------------------------------------
def script_findings(files: list[Path]) -> tuple[list[str], list[str]]:
    out, todo = [], []
    latest = None
    for f in files:
        text = read(f)
        starts = [i for i, l in enumerate(text) if l.startswith('script_watch: game days')]
        if starts and (latest is None or f.stat().st_mtime > latest[0]):
            latest = (f.stat().st_mtime, f, text[starts[-1]:])
    if not latest:
        return (['- No script watch report.'] if files else []), todo
    report = latest[2]
    out.append(f'- Last report ({latest[1].name}): {report[0][len("script_watch: "):]}')
    mods, rows, counting = Counter(), [], True
    for l in report:
        if l.strip().startswith('by runs'):
            counting = False
        elif l.strip().startswith('by time') or 'sampled main thread' in l:
            counting = True
            if 'sampled main thread' in l:
                out.append('  ' + l.strip())
        elif counting and re.match(r'\s+\d+\. ', l):
            rows.append(l)
            m = re.search(r'([\d.]+) ms/day(?: sampled)?(?: \(trigger [^)]*\))?\s{2}(.+)$', l)
            if m and m.group(2) != '(mod not known)':
                mods[m.group(2)] += float(m.group(1))
    for l in rows[:5]:
        out.append('  ' + re.sub(r'\s{2,}', '  ', l.strip()))
    if mods:
        out.append('  Mods behind the costliest script, by time: ' +
                   '; '.join(f'{name} {ms:.2f} ms/day' for name, ms in mods.most_common(5)))
        name, ms = mods.most_common(1)[0]
        if ms >= 5:
            todo.append(f'Script from {name} costs {ms:.1f} ms a game day on the main thread. If the game is slow, '
                        'report it to that mod\'s author with `stellaris_mt_script.log`.')
    elif rows and all('(unnamed)' in l for l in rows):
        out.append('  The rows are unnamed: this log comes from a build before 1.4 (update to name the mods).')
    return out, todo


def triage(paths: list[Path]) -> str:
    found = collect(paths)
    if not found:
        return 'No stellaris_mt log found in what was given.'
    lines = ['# Log triage', '']
    todo = []
    if found['main']:
        lines.append('## Start-up and the extension\'s own lines')
        o, t = main_findings(found['main']); lines += o + ['']; todo += t
    lines.append('## Crashes')
    o, t = crash_findings(found['crash'])
    lines += (o or ['- No crash record.']) + ['']; todo += t
    if found['script']:
        lines.append('## Script cost (the script watch)')
        o, t = script_findings(found['script']); lines += o + ['']; todo += t
    lines.append('## What to do')
    seen = []
    for t in todo:
        if t not in seen:
            seen.append(t)
    lines += [f'- {t}' for t in seen] if seen else ['- Nothing in these logs needs action.']
    return '\n'.join(lines)


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('paths', nargs='+', type=Path)
    print(triage(p.parse_args().paths))
    return 0


if __name__ == '__main__':
    sys.exit(main())
