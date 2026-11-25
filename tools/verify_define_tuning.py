"""Check a build's tuned defines against the installed game, then write the private fixture define_tuning_test reads.

For each define in the manifest's `defines` section it checks, by static reading only:

- the registration thunk's bytes hash as reviewed, and its RIP-relative loads name the define's section and key
  strings, its global, and the reader of its kind;
- each reader's bytes hash as reviewed;
- the manifest's vanilla value equals the value in the game's own common/defines/00_defines.txt (fixed64 values
  scaled by 100000, as the engine's reader stores them).

The fixture holds only the reviewed reader and thunk bytes; like every fixture here it is private and never shipped.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import pefile

ROOT = Path(__file__).resolve().parents[1]
FIXED_SCALE = 100000
FIXTURE_MAGIC = b'SMTDEF1\0'


def cstring(pe, data, rva):
    offset = pe.get_offset_from_rva(rva)
    return data[offset:offset + 128].split(b'\0')[0].decode('ascii', 'replace')


def vanilla_defines(text):
    """{(section, key): raw value text} from a defines file: top-level `NSection = {` blocks of `KEY = value`."""
    values, section, depth = {}, None, 0
    for line in text.splitlines():
        line = line.split('#', 1)[0].strip()
        if not line:
            continue
        opened = re.fullmatch(r'(N\w+)\s*=\s*\{', line)
        if opened and depth == 0:
            section, depth = opened.group(1), 1
            continue
        if depth == 1:
            entry = re.fullmatch(r'([A-Z][A-Z0-9_]*)\s*=\s*(-?[0-9.]+)', line)
            if entry:
                values[(section, entry.group(1))] = entry.group(2)
        depth += line.count('{') - line.count('}')
        if depth <= 0:
            section, depth = None, 0
    return values


def scaled(raw, kind):
    if kind == 'int32':
        if not re.fullmatch(r'-?\d+', raw):
            raise ValueError(f'{raw} is not an integer')
        return int(raw)
    whole, _, fraction = raw.partition('.')
    if len(fraction) > 5:
        raise ValueError(f'{raw} has more than five decimals')
    sign = -1 if whole.startswith('-') else 1
    return sign * (abs(int(whole or '0')) * FIXED_SCALE + int((fraction + '00000')[:5]))


def verify(manifest, exe, defines_text):
    data = exe.read_bytes()
    if hashlib.sha256(data).hexdigest() != manifest['executable']['sha256']:
        raise SystemExit(f'{exe} is not the executable of build {manifest["build_id"]}')
    pe = pefile.PE(data=data, fast_load=True)
    vanilla = vanilla_defines(defines_text)
    section = manifest['defines']

    def code(routine):
        rva, size = int(routine['rva'], 16), routine['size']
        offset = pe.get_offset_from_rva(rva)
        raw = data[offset:offset + size]
        if hashlib.sha256(raw).hexdigest() != routine['sha256']:
            raise SystemExit(f'{routine["rva"]}: bytes do not match the reviewed hash')
        return rva, raw

    blobs = [code(section['readers'][kind]) for kind in ('int32', 'fixed64')]
    readers = {kind: int(section['readers'][kind]['rva'], 16) for kind in ('int32', 'fixed64')}
    checked = []
    for value in section['values']:
        rva, raw = code(value['thunk'])
        if raw[:3] != b'\x48\x8b\xca' or raw[3:6] != b'\x4c\x8d\x0d' or raw[10:13] != b'\x48\x8d\x15' or \
           raw[17:20] != b'\x4c\x8d\x05' or raw[24] != 0xe9:
            raise SystemExit(f'{value["name"]}: thunk is not a define registration')
        rel = lambda at, end: rva + end + struct.unpack_from('<i', raw, at)[0]
        found = dict(global_rva=rel(6, 10), section=cstring(pe, data, rel(13, 17)), key=cstring(pe, data, rel(20, 24)),
                     reader=rel(25, 29))
        problems = []
        if found['key'] != value['name'] or found['section'] != value['section']:
            problems.append(f'thunk names {found["section"]}.{found["key"]}')
        if found['global_rva'] != int(value['global_rva'], 16):
            problems.append(f'thunk global is {found["global_rva"]:#x}')
        if found['reader'] != readers[value['kind']]:
            problems.append(f'thunk reader {found["reader"]:#x} is not the {value["kind"]} reader')
        text_value = vanilla.get((value['section'], value['name']))
        if text_value is None:
            problems.append('not in the game defines file')
        else:
            try:
                if scaled(text_value, value['kind']) != value['vanilla']:
                    problems.append(f'game file says {text_value}, manifest vanilla is {value["vanilla"]}')
            except ValueError as error:
                problems.append(f'game file value does not fit {value["kind"]}: {error}')
        if problems:
            raise SystemExit(f'{value["name"]}: ' + '; '.join(problems))
        blobs.append((rva, raw))
        checked.append(dict(name=value['name'], section=value['section'], kind=value['kind'],
                            game_file_value=text_value, vanilla=value['vanilla'], tuned=value['tuned']))
    return blobs, checked


def write_fixture(path, build_id, blobs):
    payload = bytearray(FIXTURE_MAGIC + build_id.encode().ljust(32, b'\0') + struct.pack('<I', len(blobs)))
    for rva, raw in blobs:
        payload += struct.pack('<II', rva, len(raw)) + raw
    path.write_bytes(bytes(payload))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--build-id', default='4_6_0_6b23d65a')
    parser.add_argument('--manifest', type=Path, help='defaults to research/builds/<build-id>/manifest.json')
    parser.add_argument('--game', type=Path, default=Path(r'D:\SteamLibrary\steamapps\common\Stellaris'))
    parser.add_argument('--output', type=Path, required=True, help='folder for define_tuning.bin and the report')
    args = parser.parse_args()
    manifest_path = args.manifest or ROOT / 'research/builds' / args.build_id / 'manifest.json'
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['build_id'] != args.build_id or 'defines' not in manifest:
        raise SystemExit(f'{manifest_path} is not a manifest of {args.build_id} with tuned defines')
    defines_text = (args.game / 'common/defines/00_defines.txt').read_text(encoding='utf-8-sig')
    blobs, checked = verify(manifest, args.game / 'stellaris.exe', defines_text)
    args.output.mkdir(parents=True, exist_ok=True)
    write_fixture(args.output / 'define_tuning.bin', args.build_id, blobs)
    report = dict(build_id=args.build_id, manifest=str(manifest_path.relative_to(ROOT)) if manifest_path.is_relative_to(ROOT)
                  else str(manifest_path), defines=checked, game_launched=False)
    (args.output / 'define_tuning_verification.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(f'{len(checked)} defines verified against the executable and the game defines file; fixture written.')


if __name__ == '__main__':
    main()
