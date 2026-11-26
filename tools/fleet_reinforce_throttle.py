"""Discovery report and test fixture for feature fleet_reinforce_throttle. Static only; the game is never launched.

    python tools/fleet_reinforce_throttle.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/fleet_reinforce_throttle.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                             --output research/private/<id>

The idea is stellaris-perf's (Yidhar, MIT: fleet_manager_reinforce_ms). While the fleet manager window is open, its
update recomputes every ship the empire could reinforce, and the navy usage text, whenever a frame is "expensive"
(one frame in eight by the clock). The throttle lets that pass run at most once a second.

Rules, checked on the executable:

- The view's update: the routine that names FLEET_MANAGER_NEW_TEMPLATE and NAVY_LIMIT_VALUE. In it, one byte flag
  [rdi+F] is stored from `sete al` (the expensive-frame test), read twice later, and cleared with
  `mov byte [rdi+F], 0` at the end.
- The template grid update: the first call after the flag is stored. Its first argument is the view's grid controller,
  `lea rcx, [rdi+C]`. The throttle hooks it, because it runs between the store and the readers: from the controller it
  finds the view (controller - C) and clears the flag when the last pass was let through less than the interval ago.

The fixture fleet_reinforce_throttle.bin holds the grid update and the view update's span, from the reviewed manifest.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import string_rva, text_section
from extract_test_kernels import externals
from fleet_power_cache import describe_routine, describe_span, span_of
from fleet_upgrade_cache import users_of


def view_update(binary, text_rva, text):
    spans = users_of(binary, text_rva, text, string_rva(binary, 'FLEET_MANAGER_NEW_TEMPLATE')) & \
        users_of(binary, text_rva, text, string_rva(binary, 'NAVY_LIMIT_VALUE'))
    if len(spans) != 1:
        raise SystemExit(f'view update: {len(spans)} routines name both strings (expected 1)')
    return spans.pop()


def decode(binary, span):
    begin, end = span
    ins = list(binary.cs.disasm(binary.read(begin, end - begin), begin))
    stores = [i for k, i in enumerate(ins) if i.mnemonic == 'mov' and i.op_str.startswith('byte ptr [rdi + ')
              and i.op_str.endswith('], al') and k and ins[k - 1].mnemonic == 'sete']
    if len(stores) != 1:
        raise SystemExit(f'view update: {len(stores)} expensive-frame stores (expected 1)')
    store = stores[0]
    flag = store.op_str.split('+ ')[1].split(']')[0]
    reads = [i for i in ins if i.mnemonic == 'cmp' and i.op_str == f'byte ptr [rdi + {flag}], 0' and i.address > store.address]
    clears = [i for i in ins if i.mnemonic == 'mov' and i.op_str == f'byte ptr [rdi + {flag}], 0']
    if len(reads) != 2 or len(clears) != 1 or clears[0].address < reads[-1].address:
        raise SystemExit('view update: the flag is not read twice and then cleared')
    after = [i for i in ins if store.address < i.address < reads[0].address]
    call = next(i for i in after if i.mnemonic == 'call')
    if call.operands[0].type != 2:  # capstone CS_OP_IMM
        raise SystemExit('view update: the first call after the store is not direct')
    leas = [i for i in after if i.address < call.address and i.mnemonic == 'lea' and i.op_str.startswith('rcx, [rdi + ')]
    if not leas:
        raise SystemExit('view update: the grid update does not take a controller inside the view')
    controller = leas[-1].op_str.split('+ ')[1].rstrip(']')
    return dict(flag_offset=flag, controller_offset=controller, grid_update=call.operands[0].imm, site=call.address,
                flag_store=hex(store.address), flag_reads=[hex(r.address) for r in reads], flag_clear=hex(clears[0].address))


def fixture(binary, manifest_path, output):
    """fleet_reinforce_throttle.bin: b'SMTRNF01'; the grid update (size, bytes); the site count; per site: site rva,
    span rva, span size, span bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    throttle = manifest['fleet_reinforce_throttle']
    grid = throttle['grid_update']
    rva, size = int(grid['rva'], 16), grid['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != grid['sha256']:
        raise SystemExit('grid update: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in grid['externals']]:
        raise SystemExit('grid update: external references differ from the manifest')
    data = bytearray(b'SMTRNF01' + struct.pack('<I', size) + code + struct.pack('<I', len(throttle['sites'])))
    for site in throttle['sites']:
        at = int(site['site'], 16)
        span = site['routine']
        begin, length = int(span['rva'], 16), span['size']
        body = binary.read(begin, length)
        if hashlib.sha256(body).hexdigest() != span['sha256'] or (begin, begin + length) != span_of(binary, at):
            raise SystemExit(f'site {site["site"]}: span differs from the reviewed manifest')
        found = decode(binary, (begin, begin + length))
        if found['site'] != at or found['grid_update'] != rva or found['flag_offset'] != throttle['flag_offset'] or \
                found['controller_offset'] != throttle['controller_offset']:
            raise SystemExit(f'site {site["site"]}: the reviewed site, flag or controller does not match the code')
        data += struct.pack('<QQI', at, begin, length) + body
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_reinforce_throttle.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_reinforce_throttle.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fleet_reinforce_throttle_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                                  newline='\n')
    print('Wrote fleet_reinforce_throttle.bin; game was not launched')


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
    span = view_update(binary, text_rva, text)
    found = decode(binary, span)
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  fleet_reinforce_throttle=dict(grid_update=describe_routine(binary, found['grid_update']),
                                                site=hex(found['site']), routine=describe_span(binary, found['site']),
                                                flag_offset=found['flag_offset'], controller_offset=found['controller_offset'],
                                                flag_store=found['flag_store'], flag_reads=found['flag_reads'],
                                                flag_clear=found['flag_clear']))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'view update {span[0]:#x}, grid update {found["grid_update"]:#x} at {found["site"]:#x}, flag +{found["flag_offset"]}, '
          f'controller +{found["controller_offset"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
