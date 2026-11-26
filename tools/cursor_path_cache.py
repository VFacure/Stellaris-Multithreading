"""Discovery report and test fixture for feature cursor_path_cache. Static only; the game is never launched.

    python tools/cursor_path_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/cursor_path_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                      --output research/private/<id>

The idea is stellaris-perf's (Yidhar, MIT: cursor_path_cache): with fleets selected, the mouse cursor and the map's
hover indicator ask every frame whether each selected fleet can move to what lies under the mouse. Rules, checked on
the executable:

- CalcCanMoveTo: of the routines that name FLEET_NO_PATH_SYSTEM_LOCKED, the one most called with the fleet's movement
  manager (`lea rcx, [reg+0x510]`). Its arguments are (manager, system, ai cache, reason); the GUI passes no cache and
  no reason (`xor r8d, r8d ; xor r9d, r9d` before the call).
- The cursor site: the call inside the routine that reads the idler's input device and the mouse position on it
  (`mov rcx, [reg+input] ; mov rax, [rcx] ; lea rdx, [...] ; call [rax+mouse]`, the slots CTooltipManager::Update
  reads) and walks the selection (+0xb10, count +0xb1c).
- The hover site: the call inside the routine that loads the in-game idler global and walks its selection
  (`mov rax, [rip+idler] ; ... ; movsxd r9, dword ptr [rax+0xb1c]`) without reading the mouse.

Every other caller (orders, the AI, the simulation, the fleet window's own checks) is listed with its strings and is
never answered from the cache. The fixture cursor_path_cache.bin holds the routine and both site spans (fingerprints
only), from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import string_rva, text_section
from fleet_kernels import kernel_size
from fleet_power_cache import call_sites, describe_routine, describe_span, span_of, strings_in

MANAGER_OFFSET = 0x510
SELECTION, SELECTION_COUNT = 0xb10, 0xb1c
INPUT_OFFSET, MOUSE_SLOT = 0xf8, 0xc8


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def routine_start(binary, rva):
    begin = span_of(binary, rva)[0]
    while True:
        previous = binary.enclosing(begin - 1)
        if not previous or previous[1] != begin:
            return begin
        begin = previous[0]


def string_users(binary, text_rva, code, name):
    target = string_rva(binary, name)
    users = set()
    for i in range(len(code) - 7):
        if code[i] in (0x48, 0x4c) and code[i + 1] in (0x8d, 0x8b) and (code[i + 2] & 0xc7) == 5 and \
                text_rva + i + 7 + struct.unpack_from('<i', code, i + 3)[0] == target:
            users.add(routine_start(binary, text_rva + i))
    return users


def manager_calls(binary, site):
    """True when the call at `site` takes the fleet's movement manager in rcx and no cache and no reason."""
    begin = span_of(binary, site)[0]
    window = [i for i in binary.cs.disasm(binary.read(max(begin, site - 48), site - max(begin, site - 48)), max(begin, site - 48))]
    window = [text(i) for i in window if i.address + i.size <= site][-6:]
    manager = any(t.startswith('lea rcx, [') and t.endswith(f' + {hex(MANAGER_OFFSET)}]') for t in window)
    return manager, 'xor r8d, r8d' in window and 'xor r9d, r9d' in window


def calc_can_move_to(binary, text_rva, code):
    counted = []
    for routine in string_users(binary, text_rva, code, 'FLEET_NO_PATH_SYSTEM_LOCKED'):
        sites = call_sites(text_rva, code, routine)
        counted.append((sum(manager_calls(binary, s)[0] for s in sites), routine, sites))
    counted.sort(reverse=True)
    if not counted or counted[0][0] < 10 or (len(counted) > 1 and counted[1][0] * 4 > counted[0][0]):
        raise SystemExit(f'CalcCanMoveTo: no routine stands out as called with the movement manager: {counted[:3]}')
    return counted[0][1], counted[0][2]


def reads_mouse(body):
    for a, b, c, d in zip(body, body[1:], body[2:], body[3:]):
        if text(a).startswith('mov rcx, qword ptr [') and text(a).endswith(f' + {hex(INPUT_OFFSET)}]') and \
                text(b) == 'mov rax, qword ptr [rcx]' and text(c).startswith('lea rdx, [') and \
                text(d) == f'call qword ptr [rax + {hex(MOUSE_SLOT)}]':
            return True
    return False


def walks_selection(body):
    joined = [text(i) for i in body]
    return any(f' + {hex(SELECTION_COUNT)}]' in t for t in joined) and any(f' + {hex(SELECTION)}]' in t for t in joined)


def selection_from_global(body):
    for i, ins in enumerate(body):
        if text(ins).startswith('mov rax, qword ptr [rip + '):
            for later in body[i + 1:i + 24]:
                if text(later).startswith('movsxd') and text(later).endswith(f'[rax + {hex(SELECTION_COUNT)}]'):
                    return True
    return False


def fixture(binary, manifest_path, output):
    """cursor_path_cache.bin: b'SMTCUR01'; the routine (size, bytes); the site count; per site: site rva, span rva,
    span size, span bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    cache = manifest['cursor_path_cache']
    data = bytearray(b'SMTCUR01')
    routine = cache['can_move']
    rva, size = int(routine['rva'], 16), routine['size']
    body = binary.read(rva, size)
    if hashlib.sha256(body).hexdigest() != routine['sha256']:
        raise SystemExit('can_move: bytes differ from the reviewed manifest')
    data += struct.pack('<I', size) + body
    data += struct.pack('<I', len(cache['sites']))
    for site in cache['sites']:
        at = int(site['site'], 16)
        span = site['routine']
        begin, length = int(span['rva'], 16), span['size']
        code = binary.read(begin, length)
        if hashlib.sha256(code).hexdigest() != span['sha256'] or (begin, begin + length) != span_of(binary, at):
            raise SystemExit(f'site {site["site"]}: span differs from the reviewed manifest')
        if code[at - begin] != 0xe8 or at + 5 + struct.unpack_from('<i', code, at - begin + 1)[0] != rva:
            raise SystemExit(f'site {site["site"]}: not a call to CalcCanMoveTo')
        data += struct.pack('<QQI', at, begin, length) + code
    output.mkdir(parents=True, exist_ok=True)
    (output / 'cursor_path_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='cursor_path_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'cursor_path_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                           newline='\n')
    print('Wrote cursor_path_cache.bin; game was not launched')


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
    text_rva, code = text_section(binary)
    can_move, callers = calc_can_move_to(binary, text_rva, code)
    sites = []
    for site in callers:
        begin, end = span_of(binary, site)
        # The checks read the whole routine: its unwind entries may chain, and the mouse read need not share the
        # call's entry.
        start = routine_start(binary, site)
        body = list(binary.cs.disasm(binary.read(start, kernel_size(binary, start)), start))
        manager, plain = manager_calls(binary, site)
        role = None
        if plain and walks_selection(body) and reads_mouse(body):
            role = 'cursor'
        elif plain and selection_from_global(body) and not reads_mouse(body):
            role = 'hover'
        sites.append(dict(site=hex(site), routine=describe_span(binary, site), manager=manager, no_cache_no_reason=plain,
                          gui=role, strings=strings_in(binary, begin, end)[:12]))
    roles = [s['gui'] for s in sites if s['gui']]
    if sorted(roles) != ['cursor', 'hover']:
        raise SystemExit(f'GUI sites: expected one cursor and one hover site, found {roles}')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  cursor_path_cache=dict(can_move=describe_routine(binary, can_move), call_sites=sites))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    gui = ', '.join(f'{s["gui"]} {s["site"]}' for s in sites if s['gui'])
    print(f'CalcCanMoveTo {can_move:#x}, {len(sites)} call sites, GUI: {gui}; wrote {args.output}')


if __name__ == '__main__':
    main()
