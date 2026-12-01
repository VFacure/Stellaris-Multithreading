"""The save's sections, for the save watch (Feature2::country_write_watch, choice `save`) and the save split
(Feature2::save_split). Static only; the game is never launched.

    python tools/save_sections.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]
                                  [--output research/private/<id>/save_sections_verification.json]

Without --write it checks the manifest's `save_sections` section against the instructions and exits 1 with every
difference. With --write it puts the derived section into the manifest, keeping each section's reviewed `parallel`
flag (a decision the sitting's save watch makes; false for a section the manifest did not hold).

What the engine does (4.6.0):

- The gamestate writer is a virtual of the game state (its slot holds it). Its second argument is the writer: the
  prologue copies rdx into rdi and spills it, and the routine reloads rdi from that spill where it reuses rdi.
- It writes the header itself, then each section as a key token followed by a virtual call `call [rax+8]` (slot 1,
  Write) on one object, with the writer in rdx. Every such call passes the writer by `mov rdx, rdi` right before it.
  The routine's other slot-1 calls do not: two are predicates (`test al, al` follows) and one is a date written
  through a nested object. Those are not sections.
- A section's run is `mov rdx, rdi`, then at most one more `mov`/`lea` that sets rcx or rax, then the call: 6 to 13
  bytes, whole instructions, and no branch of the routine lands after its first byte. The DLL replaces each run with a
  jump (src/mid_hook.hpp); its handler replays the run's register moves from `ops` and makes the call itself.
- The routine has no indirect jump, so the branches checked are all of its branches.

The clone sizes (save_split.hpp): a memory file is used up to +0x9c by the reviewed memory-file routines (the overflow
flag of a fixed-buffer file), so a private file copies 0xa0 bytes; a blob is {vtable, data +8, capacity +0x10,
size +0x14}, 0x18 bytes, which the blob grow check reads and writes; a writer holds its depth, file and binary flag
below 0x20 (SaveWriterLayout). The allocation routine is the one the grow check calls, and the release is the blob's
own slot 3, as in the grow check.
"""
import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

import capstone
from binary_query import Binary
from code_patches import routine_of
from extract_test_kernels import externals

ROOT = Path(__file__).resolve().parents[1]
MIN_KEYS = 30
REGISTERS = dict(rax=0, rcx=1, rdx=2, rbx=3, rsp=4, rbp=5, rsi=6, rdi=7, r8=8, r9=9, r10=10, r11=11, r12=12,
                 r13=13, r14=14, r15=15)
# Op kinds, in save_split.hpp's SaveSectionOp order.
OP_MOVE, OP_ADDRESS, OP_LOAD = 1, 2, 3
MAX_OPS = 2
MAX_RUN = 16
FILE_CLONE, BLOB_CLONE, WRITER_CLONE = 0xA0, 0x18, 0x20


def decode(binary, start, end):
    code = binary.read(start, end - start)
    out = list(binary.cs.disasm(code, start))
    if sum(i.size for i in out) != len(code):
        raise SystemExit(f'save_sections: incomplete decode of {start:#x}')
    return out


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def writer_anchors(binary, writer):
    """The gamestate writer's vtable slot (the one aligned data word holding its address) and the routine it writes
    each section key with (its most frequent direct call right after `mov edx, <key>`). On 4.6.0: 0x2522c20 and
    0x1d61de0."""
    from collections import Counter
    word = struct.pack('<Q', binary.pe.OPTIONAL_HEADER.ImageBase + writer)
    slots = []
    for section in binary.pe.sections:
        if section.Characteristics & 0x20000000:
            continue
        data = section.get_data()
        at = data.find(word)
        while at >= 0:
            if at % 8 == 0:
                slots.append(section.VirtualAddress + at)
            at = data.find(word, at + 1)
    if len(slots) != 1:
        raise SystemExit(f'the writer {writer:#x} is held by {len(slots)} data words (expected 1)')
    start, size = routine_of(binary, writer)
    ins = list(binary.cs.disasm(binary.read(start, size), start))
    calls = Counter()
    for k, i in enumerate(ins):
        if i.mnemonic == 'call' and i.op_str.startswith('0x') and any(
                x.mnemonic == 'mov' and x.op_str.startswith('edx, 0x') for x in ins[max(0, k - 4):k]):
            calls[int(i.op_str, 16)] += 1
    write_key, uses = calls.most_common(1)[0]
    if uses < MIN_KEYS:
        raise SystemExit(f'the writer writes only {uses} keys through {write_key:#x}')
    return slots[0], write_key


def token_register_of(binary, registry):
    """The routine the token registry registers each token with: its most frequent direct call."""
    from collections import Counter
    start, size = routine_of(binary, registry)
    calls = Counter(i.operands[0].imm for i in binary.cs.disasm(binary.read(start, size), start)
                    if i.mnemonic == 'call' and i.operands and i.operands[0].type == capstone.CS_OP_IMM)
    return calls.most_common(1)[0][0]


def token_names(binary, registry):
    """Token id -> name, from the registry's (lea r8, name; mov edx, id; ...; call register) runs."""
    TOKEN_REGISTER = token_register_of(binary, registry)
    start, size = routine_of(binary, registry)
    names, name, ident = {}, None, None
    for ins in decode(binary, start, start + size):
        if ins.mnemonic == 'lea' and ins.op_str.startswith('r8,'):
            target = rip_target(ins)
            raw = binary.read(target, 96) if target else None
            name = raw.split(b'\0')[0].decode('latin-1') if raw else None
        elif ins.mnemonic == 'mov' and re.fullmatch(r'edx, (0x[0-9a-f]+|\d+)', ins.op_str):
            ident = int(ins.op_str.split(', ')[1], 0)
        elif ins.mnemonic == 'call' and ins.operands[0].type == capstone.CS_OP_IMM and ins.operands[0].imm == TOKEN_REGISTER:
            if ident is not None:
                names[ident] = name
            name = ident = None
    return names


def op_of(ins):
    """A run's register move as (kind, target, source, displacement), or None when it is not one the DLL replays."""
    m = re.fullmatch(r'(r\w+), (r\w+)', ins.op_str) if ins.mnemonic == 'mov' else None
    if m and m.group(1) in REGISTERS and m.group(2) in REGISTERS:
        return OP_MOVE, REGISTERS[m.group(1)], REGISTERS[m.group(2)], 0
    m = re.fullmatch(r'(r\w+), (?:qword ptr )?\[(r\w+)(?: ([+-]) (0x[0-9a-f]+|\d+))?\]', ins.op_str)
    if m and ins.mnemonic in ('lea', 'mov') and m.group(1) in REGISTERS and m.group(2) in REGISTERS and m.group(2) != 'rsp':
        if ins.mnemonic == 'mov' and 'qword ptr' not in ins.op_str:
            return None
        disp = int(m.group(4), 0) * (-1 if m.group(3) == '-' else 1) if m.group(4) else 0
        return (OP_ADDRESS if ins.mnemonic == 'lea' else OP_LOAD), REGISTERS[m.group(1)], REGISTERS[m.group(2)], disp
    return None


def derive(binary, manifest):
    facts, problems = {}, []
    held = manifest['save_sections']
    WRITER = int(held['writer']['rva'], 16)
    registry = int(held['evidence']['token_registry'], 16)
    WRITER_SLOT, WRITE_KEY = writer_anchors(binary, WRITER)
    slot = binary.read(WRITER_SLOT, 8)
    if not slot or struct.unpack('<Q', slot)[0] - binary.pe.OPTIONAL_HEADER.ImageBase != WRITER:
        problems.append('the game state slot does not hold the gamestate writer')
    start, size = routine_of(binary, WRITER)
    if start != WRITER:
        problems.append(f'{WRITER:#x} is not the start of its routine')
    code = binary.read(start, size)
    facts['writer'] = dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                           externals=[dict(kind=k, offset=hex(o), target=hex(x)) for k, o, x in externals(binary, code, start)])
    ins = decode(binary, start, start + size)
    if not any(i.mnemonic == 'mov' and i.op_str == 'rdi, rdx' for i in ins[:24]):
        problems.append('the prologue does not keep the writer in rdi')
    targets = set()
    for i in ins:
        if (i.mnemonic == 'call' or i.mnemonic.startswith('j')) and i.operands and i.operands[0].type == capstone.CS_OP_IMM:
            if start <= i.operands[0].imm < start + size and i.mnemonic != 'call':
                targets.add(i.operands[0].imm)
        elif i.mnemonic.startswith('j'):
            problems.append(f'{i.address:#x}: an indirect jump, whose targets this check cannot see')
    names = token_names(binary, registry)
    if len(names) < 100:
        problems.append(f'the token registry {registry:#x} names only {len(names)} tokens')
    sections, key = [], None
    for k, i in enumerate(ins):
        if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM and i.operands[0].imm == WRITE_KEY:
            ident = next((int(x.op_str.split(', ')[1], 0) for x in reversed(ins[max(0, k - 4):k])
                          if x.mnemonic == 'mov' and x.op_str.startswith('edx, 0x')), None)
            key = names.get(ident, hex(ident) if ident is not None else None)
        if not (i.mnemonic == 'call' and i.op_str == 'qword ptr [rax + 8]'):
            continue
        # The run: back from the call to `mov rdx, rdi`, through replayable moves only.
        run, j = [i], k - 1
        while j >= 0 and len(run) <= MAX_OPS and op_of(ins[j]):
            run.insert(0, ins[j])
            if ins[j].op_str == 'rdx, rdi' and ins[j].mnemonic == 'mov':
                break
            j -= 1
        if run[0].mnemonic != 'mov' or run[0].op_str != 'rdx, rdi':
            continue  # not a section: the writer is not passed here
        length = sum(x.size for x in run)
        if not 5 <= length <= MAX_RUN:
            problems.append(f'{i.address:#x}: a run of {length} bytes')
            continue
        inside = [hex(x.address) for x in run[1:] if x.address in targets]
        if inside:
            problems.append(f'{i.address:#x}: a branch lands inside the run at {", ".join(inside)}')
            continue
        ops = [op_of(x) for x in run[:-1]]
        sections.append(dict(key=key, site=hex(run[0].address), call=hex(i.address), length=length,
                             original=binary.read(run[0].address, length).hex(),
                             ops=[dict(kind=o[0], target=o[1], source=o[2], displacement=o[3]) for o in ops]))
    facts['sections'] = sections
    facts['writer_clone_size'] = hex(WRITER_CLONE)
    facts['file_clone_size'] = hex(FILE_CLONE)
    facts['blob_clone_size'] = hex(BLOB_CLONE)
    facts['evidence'] = dict(token_registry=hex(registry), writer_slot=hex(WRITER_SLOT), write_key=hex(WRITE_KEY))
    return facts, problems


def compare(facts, section):
    problems = []
    for key in ('writer', 'writer_clone_size', 'file_clone_size', 'blob_clone_size'):
        if section.get(key) != facts[key]:
            problems.append(f'{key}: the manifest says {section.get(key)!r}, the instructions give {facts[key]!r}')
    held = section.get('sections', [])
    if len(held) != len(facts['sections']):
        problems.append(f'sections: the manifest holds {len(held)}, the instructions give {len(facts["sections"])}')
    for mine, theirs in zip(held, facts['sections']):
        for key, value in theirs.items():
            if mine.get(key) != value:
                problems.append(f'section {theirs["site"]}: {key} is {mine.get(key)!r}, the instructions give {value!r}')
        if not isinstance(mine.get('parallel'), bool):
            problems.append(f'section {theirs["site"]}: `parallel` must be true or false')
    return problems


def check_layout(manifest):
    """Facts of other sections this one relies on."""
    problems = []
    writer = manifest.get('save_writer', {})
    for field in ('writer_depth', 'writer_file', 'writer_binary'):
        if int(writer.get(field, '0x100'), 16) >= WRITER_CLONE:
            problems.append(f'save_writer.{field} lies outside the writer clone')
    for field in ('blob_data', 'blob_capacity', 'blob_size'):
        if int(writer.get(field, '0x100'), 16) + 4 > BLOB_CLONE:
            problems.append(f'save_writer.{field} lies outside the blob clone')
    for field in ('file_blob', 'file_position'):
        if int(writer.get(field, '0x100'), 16) + 4 > FILE_CLONE:
            problems.append(f'save_writer.{field} lies outside the file clone')
    return problems


def run(exe, manifest_path, write=False):
    manifest = json.loads(Path(manifest_path).read_text(encoding='utf-8'))
    binary = Binary(exe, expected_sha256=manifest['executable']['sha256'])
    facts, problems = derive(binary, manifest)
    problems += check_layout(manifest)
    if write and not problems:
        kept = {s['site']: s.get('parallel', False) for s in manifest.get('save_sections', {}).get('sections', [])}
        for s in facts['sections']:
            s['parallel'] = kept.get(s['site'], False)
        manifest['save_sections'] = facts
        Path(manifest_path).write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
    else:
        problems += compare(facts, manifest.get('save_sections', {}))
    return facts, problems


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('--exe', required=True)
    p.add_argument('--manifest', required=True)
    p.add_argument('--write', action='store_true')
    p.add_argument('--output', type=Path)
    args = p.parse_args()
    facts, problems = run(args.exe, args.manifest, args.write)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(dict(problems=problems, facts=facts), indent=1), encoding='utf-8')
    for problem in problems:
        print('MISMATCH:', problem)
    if not problems:
        print(f'save_sections: {len(facts["sections"])} sections, every fact matches')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
