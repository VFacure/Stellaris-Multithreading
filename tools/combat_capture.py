"""Discovery, manifest check and test fixture for the combat capture (feature combat_capture, a logging-only
diagnostic). Static only; the game is never launched.

    python tools/combat_capture.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]
                                   [--roots 0x...,0x...]

Battles on worker threads need every routine the combat step reaches, and about 220 of its calls are virtual: their
targets are only known at run time. The capture records them in a real battle. This tool gives it what it arms:

- the combat step: the per-fleet combat routine the micro update calls for a fleet with combat participants
  (combat_skip_empty's micro update, the call made after the fleet's participants test `[fleet + 0x810] + 0x32c`);
  its reviewed bytes are the start-up check;
- the sites: every indirect call (`call qword ptr [mem]`, `call reg`) and every indirect tail jump through memory with
  a base register and no index (`jmp qword ptr [reg + disp]`) in every routine the step reaches through direct calls
  and jumps (unwind-delimited routines of the executable, at most MAX_ROUTINES), plus any routines given with --roots
  (the targets an earlier capture saw, so a second run reaches further). For each site: its address, length, its
  first byte (the byte the capture replaces with int3) and the decoded operand the handler evaluates.

Jump tables (`jmp reg` after a table load, `jmp [base + index*scale]`) are left out: they stay inside their routine.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from extract_test_kernels import externals
from map_end_guard import extent, unwind_chunks

MAX_ROUTINES = 6000
REG = {'rax': 0, 'rcx': 1, 'rdx': 2, 'rbx': 3, 'rsp': 4, 'rbp': 5, 'rsi': 6, 'rdi': 7, 'r8': 8, 'r9': 9, 'r10': 10,
       'r11': 11, 'r12': 12, 'r13': 13, 'r14': 14, 'r15': 15}


def fail(message: str):
    raise SystemExit(f'combat_capture: {message}')


def primary_of(chunks, starts, rva):
    import bisect
    i = bisect.bisect_right(starts, rva) - 1
    if i < 0 or not chunks[i][0] <= rva < chunks[i][1]:
        return None
    while chunks[i][2]:
        i -= 1
    return chunks[i][0]


def combat_step(binary: Binary, manifest: dict) -> int:
    """The reviewed per-fleet combat step: the manifest's combat_skip_empty micro update calls it as the fleet loop's
    callee after the participants test. The 1.3 plan named it (4.6.0 0xbae870, 4.6.1 0xbb01b0)."""
    tick = int(manifest['combat_skip_empty']['micro_update']['rva'], 16)
    size = manifest['combat_skip_empty']['micro_update']['size']
    lines = list(binary.cs.disasm(binary.read(tick, size), tick))
    for k, ins in enumerate(lines):
        if ins.mnemonic == 'cmp' and '+ 0x32c], 0' in ins.op_str:
            for nxt in lines[k:k + 24]:
                if nxt.mnemonic == 'call' and nxt.op_str.startswith('0x'):
                    return int(nxt.op_str, 16)
    fail('no combat step call after the participants test in the micro update')


def operand(ins):
    """The decoded target operand of an indirect call or jump, or None for a form the capture does not take."""
    op = ins.operands[0]
    if op.type == x86.X86_OP_REG:
        return {'kind': 'reg', 'reg': REG[ins.reg_name(op.reg)]}
    if op.type != x86.X86_OP_MEM or op.size != 8:
        return None
    m = op.mem
    if m.segment != 0:
        return None
    if m.base == x86.X86_REG_RIP:
        return {'kind': 'rip', 'target': ins.address + ins.size + m.disp}
    base = REG.get(ins.reg_name(m.base)) if m.base else None
    index = REG.get(ins.reg_name(m.index)) if m.index else None
    if base is None:
        return None
    return {'kind': 'mem', 'base': base, 'index': -1 if index is None else index, 'scale': m.scale if index is not None else 1,
            'disp': m.disp}


def discover(binary: Binary, manifest: dict, roots: list[int]):
    binary.cs.detail = True
    chunks = unwind_chunks(binary)
    starts = [c[0] for c in chunks]
    step = combat_step(binary, manifest)
    seen, queue, sites = set(), [step] + roots, []
    while queue and len(seen) < MAX_ROUTINES:
        entry = primary_of(chunks, starts, queue.pop())
        if entry is None or entry in seen:
            continue
        seen.add(entry)
        size = extent(chunks, entry)
        for ins in binary.cs.disasm(binary.read(entry, size), entry):
            if ins.mnemonic in ('call', 'jmp') and ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
                target = ins.operands[0].imm
                if not entry <= target < entry + size:
                    queue.append(target)
                continue
            if ins.mnemonic == 'call' or (ins.mnemonic == 'jmp' and ins.operands and ins.operands[0].type == x86.X86_OP_MEM):
                if ins.mnemonic == 'jmp':
                    m = ins.operands[0].mem
                    if m.index or m.base in (0, x86.X86_REG_RIP):
                        continue                  # a jump table or an import thunk: not a virtual call
                decoded = operand(ins)
                if decoded is None:
                    continue
                sites.append(dict(site=hex(ins.address), length=ins.size, first=f'{ins.bytes[0]:02x}',
                                  call=ins.mnemonic == 'call', **{k: (hex(v) if k in ('target', 'disp') else v) for k, v in decoded.items()}))
    if queue and len(seen) >= MAX_ROUTINES:
        fail(f'more than {MAX_ROUTINES} routines reachable: raise the bound after review')
    code = binary.read(step, extent(chunks, step))
    sites.sort(key=lambda s: int(s['site'], 16))
    return {
        'step': {'rva': hex(step), 'size': len(code), 'sha256': hashlib.sha256(code).hexdigest(),
                 'externals': [dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, step)]},
        'routines': len(seen),
        'sites': sites,
        'note': ('Logging-only diagnostic: while the per-fleet combat step runs, each listed indirect call site gets a '
                 'one-byte int3; the handler records (site, target) and performs the call. Writes to the executable\'s '
                 'writable pages during the step are recorded too. Discovery: tools/combat_capture.py.'),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--roots', default='')
    parser.add_argument('--summary', action='store_true')
    args = parser.parse_args()
    raw = args.manifest.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    # Roots: call targets a capture resolved (combat_capture.jsonl), kept in the section so each check repeats them.
    kept = [int(r, 16) for r in (manifest.get('combat_capture') or {}).get('roots', [])]
    roots = sorted(set(kept) | {int(r, 16) for r in args.roots.split(',') if r})
    found = discover(binary, manifest, roots)
    if roots:
        found['roots'] = [hex(r) for r in roots]
    if args.summary:
        kinds = {}
        for s in found['sites']:
            kinds[(s['kind'], s['call'])] = kinds.get((s['kind'], s['call']), 0) + 1
        print(f'step {found["step"]["rva"]} ({found["step"]["size"]} bytes), {found["routines"]} routines, '
              f'{len(found["sites"])} sites: {kinds}')
        return
    if args.write:
        manifest['combat_capture'] = found
        text = json.dumps(manifest, indent=2) + '\n'
        if '\r\n' in raw:
            text = text.replace('\n', '\r\n')
        args.manifest.write_bytes(text.encode('utf-8'))
        print(f'{args.manifest}: combat_capture written ({len(found["sites"])} sites in {found["routines"]} routines)')
        return
    if manifest.get('combat_capture') != found:
        raise SystemExit(f'{args.manifest}: combat_capture differs from what the executable shows')
    print(f'{args.manifest}: combat_capture matches')


if __name__ == '__main__':
    main()
