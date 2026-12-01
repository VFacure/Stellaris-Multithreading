"""The frame day batch's routines and fields (src/frame_day_batch.hpp). Static only; the game is never launched.

    python tools/frame_day_batch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]

Without --write it checks the manifest's `frame_day_batch` section against the instructions and exits 1 on a
difference; with --write it puts the derived section into the manifest. It needs the manifest's tick_batch section
(CheckTick, HandleTurnTick, the game state and the tick of the day), which tools/tick_batch.py proves.

What the engine does (4.6.0), each checked here by decoding instructions:

- The in-game idler's vtable (the reviewed `idler_vtable_rva`; an earlier change found it, and the owner's sitting of 2026-11-27
  sampled its per-frame slot on the main thread) holds at +0x110 the per-frame routine, which calls CheckTick directly
  exactly once, and at +0x58 the idler frame.
- The idler frame calls the tick runner once, as its first call, with `mov rcx, [rcx+S]` (S: the session pointer)
  right before it, and right after it `mov rax, [r14] ; mov rcx, r14 ; call [rax+A]` (A: the slot run after every
  batch). The tick runner has no other direct call, no jump to it, and no pointer to it in the image.
- CheckTick reads the session through the idler global's +S too (`mov rcx, [rcx+S]` after loading the app global).
- The in-game idler's activation slot (+0x90) stores the idler (`rcx`) into the global the hook reads.
- CheckTick computes the absolute tick as day * 10 + tick: `mov eax, [r10+D] ; lea ecx, [rax+rax*4] ; mov eax,
  [r10+T]`, T being tick_batch's tick of the day; HandleTurnTick resets T to zero at the day tick and then stores D.
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

from binary_query import Binary
from code_patches import text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size

FRAME_SLOT, PER_FRAME_SLOT, ACTIVATE_SLOT = 0x58, 0x110, 0x90
BUDGET_MS = 100  # render_cap's pace: ten GUI passes a second while the simulation runs


def record(binary, start, size):
    code = binary.read(start, size)
    try:
        found = [dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)]
    except SystemExit:
        found = []
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(), externals=found)


def decode(binary, start, size):
    return list(binary.cs.disasm(binary.read(start, size), start))


def slot(binary, vtable, offset):
    return struct.unpack('<Q', binary.read(vtable + offset, 8))[0] - binary.pe.OPTIONAL_HEADER.ImageBase


def direct_calls(text_rva, text, target, opcode):
    hits = []
    i = text.find(opcode)
    while i != -1:
        if i + 5 <= len(text) and text_rva + i + 5 + struct.unpack_from('<i', text, i + 1)[0] == target:
            hits.append(text_rva + i)
        i = text.find(opcode, i + 1)
    return hits


def pointer_refs(binary, target):
    raw = struct.pack('<Q', binary.pe.OPTIONAL_HEADER.ImageBase + target)
    found, at = [], binary.data.find(raw)
    while at != -1:
        found.append(at)
        at = binary.data.find(raw, at + 1)
    return found


def mem(ins):
    """(base register, displacement) of the instruction's memory operand, else None."""
    import capstone
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM:
            return ins.reg_name(op.mem.base), op.mem.disp
    return None


def derive(binary, manifest):
    problems = []
    tb = manifest.get('tick_batch')
    if not tb:
        return None, ['the manifest has no tick_batch section; frame_day_batch uses its CheckTick and globals']
    check_tick, turn_tick = int(tb['check_tick']['rva'], 16), int(tb['turn_tick']['rva'], 16)
    tick_offset = int(tb['state_tick_offset'], 16)
    held = manifest.get('frame_day_batch', {})
    vtable = int(held.get('idler_vtable_rva', '0x2588648'), 16)
    text_rva, text = text_section(binary)

    # The per-frame slot calls CheckTick once; the frame slot is the idler frame.
    per_frame = slot(binary, vtable, PER_FRAME_SLOT)
    pf_size = kernel_size(binary, per_frame)
    tick_calls = [i for i in decode(binary, per_frame, pf_size) if i.mnemonic == 'call' and i.op_str == hex(check_tick)]
    if len(tick_calls) != 1:
        problems.append(f'the per-frame slot {per_frame:#x} calls CheckTick {len(tick_calls)} times (expected 1)')
    frame = slot(binary, vtable, FRAME_SLOT)
    frame_size = kernel_size(binary, frame)
    ins = decode(binary, frame, frame_size)
    calls = [k for k, i in enumerate(ins) if i.mnemonic == 'call']
    runner = session = after = None
    if not calls:
        problems.append('the idler frame makes no call')
    else:
        k = calls[0]
        first = ins[k]
        if not first.op_str.startswith('0x'):
            problems.append('the idler frame\'s first call is not a direct call')
        else:
            runner = int(first.op_str, 16)
            before = mem(ins[k - 1]) if ins[k - 1].mnemonic == 'mov' and ins[k - 1].op_str.startswith('rcx, qword ptr [rcx') else None
            if not before:
                problems.append('the tick runner\'s call is not preceded by mov rcx, [rcx+session]')
            else:
                session = before[1]
            tail = ins[k + 1:k + 4]
            shape = [(i.mnemonic, i.op_str) for i in tail]
            if len(shape) == 3 and shape[0] == ('mov', 'rax, qword ptr [r14]') and shape[1] == ('mov', 'rcx, r14') and \
                    shape[2][0] == 'call' and shape[2][1].startswith('qword ptr [rax + '):
                after = int(shape[2][1].split('+ ')[1].rstrip(']'), 16)
            else:
                problems.append(f'the tick runner\'s call is not followed by the idler slot call: {shape}')
    if runner is not None:
        others = [c for c in direct_calls(text_rva, text, runner, b'\xe8') if c != ins[calls[0]].address]
        jumps = direct_calls(text_rva, text, runner, b'\xe9')
        if others or jumps or pointer_refs(binary, runner):
            problems.append(f'the tick runner {runner:#x} has other callers or references: {others} {jumps}')

    # CheckTick reads the session through the same offset of the app global's idler.
    if session is not None:
        tick_ins = decode(binary, check_tick, int(tb['check_tick']['size']))
        if not any(i.mnemonic == 'mov' and i.op_str == f'rcx, qword ptr [rcx + {session:#x}]' for i in tick_ins):
            problems.append('CheckTick does not read the session at the same offset')

    # The activation slot stores the idler into the global.
    activate = slot(binary, vtable, ACTIVATE_SLOT)
    globals_set = []
    for i in decode(binary, activate, 0x40):
        if i.mnemonic == 'mov' and i.op_str.startswith('qword ptr [rip + ') and i.op_str.endswith(', rcx'):
            globals_set.append(i.address + i.size + int(i.op_str.split('+ ')[1].split(']')[0], 16))
    idler_global = int(held.get('idler_global_rva', '0x3341140'), 16)
    if idler_global not in globals_set:
        problems.append(f'the activation slot {activate:#x} does not store the idler into {idler_global:#x}')

    # The day counter: CheckTick's day * 10 + tick, and HandleTurnTick's reset of the tick then store of the day.
    day = None
    tick_ins = decode(binary, check_tick, int(tb['check_tick']['size']))
    for a, b, c in zip(tick_ins, tick_ins[1:], tick_ins[2:]):
        if a.mnemonic == 'mov' and b.op_str == 'ecx, [rax + rax*4]' and c.mnemonic == 'mov' and mem(c) and \
                mem(c)[1] == tick_offset and mem(a) and mem(a)[0] == mem(c)[0]:
            day = mem(a)[1]
    if day is None:
        problems.append('CheckTick does not compute day * 10 + tick')
    else:
        turn = decode(binary, turn_tick, int(tb['turn_tick']['size']))
        resets = [k for k, i in enumerate(turn) if i.mnemonic == 'mov' and mem(i) and mem(i)[1] == tick_offset and
                  i.op_str.startswith('dword ptr [') and not i.op_str.endswith(']')]
        if not any(any(j.mnemonic == 'mov' and mem(j) and mem(j)[1] == day and j.op_str.startswith('dword ptr [')
                       for j in turn[k + 1:k + 12]) for k in resets):
            problems.append('HandleTurnTick does not store the day right after resetting the tick')

    if problems:
        return None, problems
    facts = dict(tick_runner=record(binary, runner, kernel_size(binary, runner)),
                 idler_frame=record(binary, frame, frame_size),
                 per_frame=record(binary, per_frame, pf_size),
                 after_run=record(binary, slot(binary, vtable, after), kernel_size(binary, slot(binary, vtable, after))),
                 idler_global_rva=hex(idler_global), idler_vtable_rva=hex(vtable),
                 frame_slot=hex(FRAME_SLOT), per_frame_slot=hex(PER_FRAME_SLOT), after_run_slot=hex(after),
                 session_offset=hex(session), state_day_offset=hex(day), budget_ms=BUDGET_MS,
                 evidence=dict(run_call_site=hex(ins[calls[0]].address), check_tick_call=hex(tick_calls[0].address),
                               activation_slot=hex(activate),
                               note='The other idler class that shares the idler frame (vtable 0x2582810, per-frame '
                                    'slot 0x9ca4c0, CheckTick at 0x9ca4fb) is not served: the hook acts only on this '
                                    'vtable.'))
    return facts, []


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('--exe', required=True)
    p.add_argument('--manifest', required=True)
    p.add_argument('--write', action='store_true')
    args = p.parse_args()
    manifest = json.loads(Path(args.manifest).read_text(encoding='utf-8'))
    binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    facts, problems = derive(binary, manifest)
    if not problems and args.write:
        manifest['frame_day_batch'] = facts
        Path(args.manifest).write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
    elif not problems:
        held = manifest.get('frame_day_batch', {})
        problems += [f'{key}: the manifest differs from the instructions' for key in facts if held.get(key) != facts[key]]
    for problem in problems:
        print('MISMATCH:', problem)
    if not problems:
        print(f'frame_day_batch: every fact matches (tick runner {facts["tick_runner"]["rva"]} called once from the idler '
              f'frame {facts["idler_frame"]["rva"]}, session +{facts["session_offset"]}, slot {facts["after_run_slot"]} '
              f'after each batch, CheckTick in {facts["per_frame"]["rva"]}, day counter +{facts["state_day_offset"]})')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
