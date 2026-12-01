"""Create private standalone test fixtures for one reviewed build; does not launch or load the game.

    python tools/extract_test_kernels.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                         --output research/private/<id>

The executable must match the manifest's SHA-256 and PE identity. Only routines that a qualified feature
needs are extracted. Each must match its reviewed hash, decode completely, branch only to its own
instruction starts, and have exactly the external references the manifest lists, which in turn must be
the ones the standalone harness replaces. Never redistribute generated fixtures; obtain them from a
matching local install. Writes <output>/fixtures.json with the fixture hashes.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from generate_build_adapters import NEEDS, QUALIFIED

# External references each standalone harness patches, by routine and fixture size: (kind, offset) in
# instruction order. A routine whose builds compiled differently has one harness variant per size; the C++
# test selects the same variant by the reviewed routine hash.
HARNESS = {
    'byte_compare': {0xc7: []},
    'string_equal': {0x44: [('call', 0x2d)]},
    # 4.6.1 adds the live-id check: its count and table are the two RIP loads before the callback.
    'economic_container_pass': {0xc9: [('call', 0x94)], 0xe8: [('rip', 0x81), ('rip', 0x8c), ('call', 0xaf)]},
    'resource_scale': {297: []},
    'task_context_getter': {0xb6: [('gs', 0x0f), ('call', 0x4f), ('rip', 0x54), ('call', 0x9b)]},
    'modifier_scratch_getter': {
        503: [('gs', 0x15), ('call', 0x4f), ('rip', 0x78), ('call', 0x7f), ('call', 0xb3), ('rip', 0xbd), ('rip', 0xd7),
              ('call', 0x117), ('call', 0x160), ('call', 0x19e), ('call', 0x1f1)],
        548: [('gs', 0x13), ('call', 0x49), ('rip', 0x78), ('call', 0x7f), ('call', 0xb7), ('call', 0xc4), ('rip', 0xdc),
              ('call', 0x100), ('call', 0x120), ('call', 0x13f), ('call', 0x188), ('call', 0x1c6), ('call', 0x21f)],
    },
}
# Each trace entry, with any forwarded body, must fit one executable slot of task_trace_test.
TRACE_SLOT = 0x4000


def externals(binary, code, rva):
    """External references in decode order, and the set of instruction starts."""
    found, starts, internal = [], set(), []
    decoded = 0
    for ins in binary.cs.disasm(code, rva):
        starts.add(ins.address)
        decoded += ins.size
        offset = ins.address - rva
        if (ins.mnemonic == 'call' or ins.mnemonic.startswith('j')) and ins.operands[0].type == capstone.CS_OP_IMM:
            target = ins.operands[0].imm
            if rva <= target < rva + len(code):
                internal.append(target)
            else:
                found.append(('call' if ins.mnemonic == 'call' else 'jump', offset, target))
        # Indirect calls go through data the harness controls; they are not patched.
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                found.append(('rip', offset, ins.address + ins.size + op.mem.disp))
            if op.type == capstone.CS_OP_MEM and op.mem.segment == capstone.x86.X86_REG_GS:
                found.append(('gs', offset, op.mem.disp))
    if decoded != len(code):
        raise SystemExit(f'Incomplete decode at {rva:#x}')
    if any(t not in starts for t in internal):
        raise SystemExit(f'Internal branch into the middle of an instruction at {rva:#x}')
    return found


def extract(binary, name, routine, harness=None):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
    actual = externals(binary, code, rva)
    reviewed = [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]
    if actual != reviewed:
        raise SystemExit(f'{name}: external references differ from the manifest: {actual}')
    if harness is not None and [(k, o) for k, o, _ in actual] != harness:
        raise SystemExit(f'{name}: external references are not the ones the standalone harness replaces')
    return code


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    identity = manifest['executable']
    try:
        binary = Binary(args.exe, expected_sha256=identity['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    header = binary.pe.FILE_HEADER
    if (binary.pe.OPTIONAL_HEADER.SizeOfImage, header.TimeDateStamp, hex(header.Machine)) != \
            (identity['image_size'], identity['timestamp'], identity['machine']):
        raise SystemExit('PE identity differs from the manifest')
    qualified = {f for f, entry in manifest['features'].items() if entry['state'] in QUALIFIED}
    routines = manifest['routines']
    needed = sorted({r for f in qualified for r in NEEDS[f]})
    code = {}
    for name in needed:
        harness = HARNESS[name].get(routines[name]['size'])
        if harness is None:
            raise SystemExit(f'{name}: no standalone harness for a {routines[name]["size"]}-byte routine')
        code[name] = extract(binary, name, routines[name], harness)
    args.output.mkdir(parents=True, exist_ok=True)
    written = {}

    def write(filename, data):
        (args.output / filename).write_bytes(data)
        written[filename] = hashlib.sha256(data).hexdigest()

    if {'byte_compare', 'string_equal'} & qualified:
        if not {'byte_compare', 'string_equal'} <= qualified:
            raise SystemExit('The byte/string fixture needs both the comparator and equality qualified')
        if routines['string_equal']['externals'][0]['target'] != routines['byte_compare']['rva']:
            raise SystemExit('Equality does not call the reviewed comparator')
        compare, equality = code['byte_compare'], code['string_equal']
        write('kernels.bin', b'SMTFIX01' + struct.pack('<II', len(compare), len(equality)) + compare + equality)
    if 'economic_batch' in qualified:
        economic = routines['economic_container_pass']
        if [e['target'] for e in economic['externals'] if e['kind'] == 'call'] != [economic['callback_rva']]:
            raise SystemExit('Economic wrapper does not call the reviewed callback')
        write('economic_kernel.bin', b'SMTECO01' + code['economic_container_pass'])
    if 'resource_scale' in qualified:
        write('resource_scale_kernel.bin', b'SMTRSC01' + code['resource_scale'])
    if 'task_context' in qualified:
        write('task_context_kernel.bin', b'SMTTLS01' + code['task_context_getter'])
    if 'modifier_scratch' in qualified:
        write('modifier_scratch_kernel.bin', b'SMTSCR01' + code['modifier_scratch_getter'])
    if 'task_trace' in qualified:
        trace = manifest['trace']
        bodies = {d['rva']: d for d in trace['dependencies']}
        for body in trace['dependencies']:
            extract(binary, body['name'], body)
        fixture = bytearray(b'SMTTRC01' + struct.pack('<I', len(trace['targets'])))
        for target in trace['targets']:
            extract(binary, target['name'], target)
            size = target['size']
            if any(e['kind'] == 'jump' for e in target['externals']):
                # A forwarding entry keeps its body at the same relative offset so the jump stays valid.
                jumps = [e['target'] for e in target['externals']]
                if len(jumps) != 1 or jumps[0] not in bodies or int(jumps[0], 16) <= int(target['rva'], 16):
                    raise SystemExit(f'{target["name"]}: forwards somewhere other than a reviewed body after it')
                body = bodies[jumps[0]]
                size = int(body['rva'], 16) - int(target['rva'], 16) + body['size']
            if size > TRACE_SLOT:
                raise SystemExit(f'{target["name"]}: {size} bytes do not fit the {TRACE_SLOT}-byte test slot')
            fixture += struct.pack('<I', size) + binary.read(int(target['rva'], 16), size)
        write('trace_entries.bin', bytes(fixture))
    record = dict(build_id=manifest['build_id'], executable_sha256=identity['sha256'], game_launched=False,
                  qualified_features=sorted(qualified), fixtures=written)
    (args.output / 'fixtures.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Extracted {len(written)} fixtures for {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
