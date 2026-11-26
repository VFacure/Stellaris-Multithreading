"""Discovery report and test fixture for feature render_cap. Static only; the game is never launched.

    python tools/render_cap.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/render_cap.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                               --output research/private/<id>

Rules (RenderFrame's from stellaris-perf by Yidhar, MIT, checked again here):

- RenderFrame: the engine inlines "render the frame if one is due" at many places:
  `cmp byte [reg+5D0h], 0 ; je ; cmp byte [rip+g_bFrameSmoothing], 0 ; je ; cmp dword [rip+g_nTicksPerTurn], 1 ; jne ;
  cmp byte [reg+0A0h], 0 ; je ; call RenderFrame`. Every such site must call the same function.
- The micro update: the routine that calls UpdateShipParallel (itself found by its log string), once per tick.

The fixture render_cap.bin holds both routines with their external references, from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records, rip_users, routine_of, string_rva, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size

SITE = re.compile(rb'\x80[\x80-\xbf][\x00-\xff]\x05\x00\x00\x00\x74.\x80\x3d....\x00\x74.\x83\x3d....\x01\x75.'
                  rb'\x41?\x80[\xb8-\xbf]\xa0\x00\x00\x00\x00\x74.\xe8', re.S)


def render_frame(text_rva, text):
    targets = {}
    for match in SITE.finditer(text):
        call = match.end() - 1
        if text[match.start() + 2:match.start() + 4] != b'\xd0\x05':
            continue
        target = text_rva + call + 5 + struct.unpack_from('<i', text, call + 1)[0]
        targets.setdefault(target, []).append(text_rva + match.start())
    if len(targets) != 1:
        raise SystemExit(f'RenderFrame: the call sites name {len(targets)} functions (expected 1)')
    (target, sites), = targets.items()
    if len(sites) < 5:
        raise SystemExit(f'RenderFrame: only {len(sites)} call sites')
    return target, sites


def micro_update(binary, text_rva, text):
    log = string_rva(binary, 'UpdateShipParallel, created %d random values, last one is %d')
    users = {routine_of(binary, r)[0] for r, _, _ in rip_users(binary, text_rva, text, log)}
    if len(users) != 1:
        raise SystemExit('UpdateShipParallel: not one routine')
    ship_update = users.pop()
    callers = set()
    for i in range(len(text) - 5):
        if text[i] == 0xe8 and text_rva + i + 5 + struct.unpack_from('<i', text, i + 1)[0] == ship_update:
            callers.add(routine_of(binary, text_rva + i)[0])
    if len(callers) != 1:
        raise SystemExit(f'micro update: UpdateShipParallel has {len(callers)} calling routines (expected 1)')
    return callers.pop()


def describe(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def fixture(binary, manifest_path, output):
    """render_cap.bin: b'SMTRND01'; per routine (render_frame, micro_update): size, external count, the bytes, then
    (kind, offset, displacement offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    cap = manifest['render_cap']
    data = bytearray(b'SMTRND01')
    for name in ('render_frame', 'micro_update'):
        routine = cap[name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            raise SystemExit(f'{name}: external references differ from the manifest')
        records = external_records(binary, code, rva)
        data += struct.pack('<II', size, len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'render_cap.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='render_cap.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'render_cap_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote render_cap.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    expected = args.expected_sha256
    if args.fixture:
        expected = json.loads(args.fixture.read_text(encoding='utf-8'))['executable']['sha256']
    if not expected:
        parser.error('supply --expected-sha256 or --fixture')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    text_rva, text = text_section(binary)
    frame, sites = render_frame(text_rva, text)
    tick = micro_update(binary, text_rva, text)
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  render_cap=dict(render_frame=describe(binary, frame), micro_update=describe(binary, tick),
                                  call_sites=len(sites), call_site_rvas=[hex(s) for s in sites]))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'RenderFrame {frame:#x} ({len(sites)} call sites), micro update {tick:#x}; wrote {args.output}')


if __name__ == '__main__':
    main()
