"""Discovery report for feature modifier_coalesce (Melchior, C4): where each of the cascade gate's held sites finds its
node inside its country. Static only; the game is never launched.

    python tools/modifier_coalesce.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                      --output <report.json>

For every held site in the manifest's `modifier_cascade_gate.sites`, the site routine (checked against its reviewed
hash) is disassembled from its start. The site must be `call cascade` right after `mov rcx, rbx`, and the last
instruction before it that writes rbx must be `lea rbx, [rcx + X]` (rcx still the routine's first argument, the
country) or `add rbx, X` after rbx was loaded with a country. X is the node's offset in its country. The DLL reads the
same offset from the same reviewed bytes at start-up (src/modifier_coalesce.cpp); this tool is the independent check.
"""
import argparse
import hashlib
import json
from pathlib import Path

import capstone

from binary_query import Binary

WRITES_RBX = ('mov', 'lea', 'add', 'sub', 'pop', 'xor', 'xchg', 'movzx', 'cmov')


def site_offset(binary, site, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if hashlib.sha256(code).hexdigest() != routine['sha256']:
        raise SystemExit(f'{site:#x}: the site routine differs from the reviewed one')
    instructions = list(binary.cs.disasm(code, rva))
    index = next((i for i, ins in enumerate(instructions) if ins.address == site), None)
    if index is None or instructions[index].mnemonic != 'call' or index == 0:
        raise SystemExit(f'{site:#x}: not a call instruction of its routine')
    if (instructions[index - 1].mnemonic, instructions[index - 1].op_str) != ('mov', 'rcx, rbx'):
        raise SystemExit(f'{site:#x}: the call is not preceded by mov rcx, rbx')
    for ins in reversed(instructions[:index - 1]):
        operands = ins.op_str.split(', ')
        if not operands or operands[0] != 'rbx' or not ins.mnemonic.startswith(WRITES_RBX):
            continue
        if ins.mnemonic == 'lea' and ins.op_str.startswith('rbx, [rcx + '):
            return int(ins.op_str[len('rbx, [rcx + '):-1], 16), f'{ins.address:#x}: {ins.mnemonic} {ins.op_str}'
        if ins.mnemonic == 'add' and len(operands) == 2 and operands[1].startswith('0x'):
            return int(operands[1], 16), f'{ins.address:#x}: {ins.mnemonic} {ins.op_str}'
        raise SystemExit(f'{site:#x}: rbx last set by {ins.mnemonic} {ins.op_str}, not lea/add of an offset')
    raise SystemExit(f'{site:#x}: rbx is not set in the routine before the call')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    binary.cs.detail = False
    rows = []
    for entry in manifest['modifier_cascade_gate']['sites']:
        site = int(entry['site'], 16)
        offset, evidence = site_offset(binary, site, entry['routine'])
        rows.append(dict(site=hex(site), routine=entry['routine']['rva'], node_offset=hex(offset), set_by=evidence))
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  sites=rows)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    for row in rows:
        print(f'{row["site"]}: node at country + {row["node_offset"]} ({row["set_by"]})')


if __name__ == '__main__':
    main()
