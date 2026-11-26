"""Discovery report and test fixture for feature tooltip_cache. Static only; the game is never launched.

    python tools/tooltip_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/tooltip_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                  --output research/private/<id>

The idea is stellaris-perf's (Yidhar, MIT: tooltip_cache): CTooltipManager::Update resets its static tooltip every
frame and asks a provider to fill it again, shown or not. The cache keeps what a provider wrote. Rules, checked on the
executable:

- Update: the one routine that reads the globals of all three defines TOOLTIP_TIME, TOOLTIP_DELAYED_TIME and
  TOOLTIP_TIMER_LOCK_TIME. Each global is found in its registration thunk, the routine that loads the define's key.
- The tip: the static object Update resets (`lea rcx, [rip+tip] ; call reset`) right before it asks the providers.
  The reset routine shows the layout: four engine strings 0x30 apart, each an MSVC string at +0x10 (size +0x20,
  capacity +0x28), then the state at +0xc0 (a cleared qword and a word set to 1) up to +0xd0.
- The handler site: `mov rax, [r15] ; mov rcx, r15 ; call [rax+slot]` (the hovered object's tooltip handler), then
  `mov rcx, rax`, and further on `lea r8, [rip+tip] ; mov rdx, r15 ; call [rax]` (the handler's GetToolTip).
- The idler site: `mov rcx, [rip+idler] ; mov rax, [rcx] ; lea r8, [rip+tip] ; mov rdx, r15 ; call [rax+slot]`
  (the idler's BuildToolTip).
- The mouse: `mov rax, [rip+idler] ; mov rcx, [rax+input] ; mov rax, [rcx] ; lea rdx, [...] ; call [rax+slot]`, the
  position Update reads first.
- The assign: the routine Update calls with `mov rdx, rax ; lea rcx, [rip+N]` after a strlen loop; its own
  instructions set the string size at +0x20 after a capacity test at +0x28.

The fixture tooltip_cache.bin holds the assign routine with its external references (the test runs it), the reset
routine (the test runs it), and the Update bytes (fingerprint only), from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import external_records, string_rva, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size
from fleet_power_cache import describe_routine, rip_target

DEFINES = ('TOOLTIP_TIME', 'TOOLTIP_DELAYED_TIME', 'TOOLTIP_TIMER_LOCK_TIME')
STRINGS = 4
STRING_SIZE = 0x30
TEXT_OFFSET = 0x10
STATE_OFFSET = 0xc0
STATE_SIZE = 0x10
INDIRECT_CALL = b'\xff\x90'      # call qword ptr [rax + disp32]


def section_of(binary, rva):
    for section in binary.pe.sections:
        if section.VirtualAddress <= rva < section.VirtualAddress + max(section.Misc_VirtualSize, section.SizeOfRawData):
            return section.Name.rstrip(b'\0').decode()
    return None


def instructions(binary, begin, end):
    return list(binary.cs.disasm(binary.read(begin, end - begin), begin))


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def rip_of(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return rip_target(ins, op)
    return None


def define_global(binary, text_rva, code, name):
    """The global a define's registration thunk hands its reader. A thunk is a 29-byte leaf with no unwind entry:
    `mov rcx, rdx ; lea r9, [rip+global] ; lea rdx, [rip+section] ; lea r8, [rip+key] ; jmp reader`."""
    key = string_rva(binary, name)
    found = set()
    for i in range(len(code) - 7):
        if code[i] != 0x4c or code[i + 1] != 0x8d or code[i + 2] != 0x05:       # lea r8, [rip + disp32]
            continue
        at = text_rva + i
        if at + 7 + struct.unpack_from('<i', code, i + 3)[0] != key:
            continue
        begin = at - 17
        body = list(binary.cs.disasm(binary.read(begin, 29), begin))
        shape = [i.mnemonic for i in body]
        if shape[:5] != ['mov', 'lea', 'lea', 'lea', 'jmp'] or text(body[0]) != 'mov rcx, rdx' or \
                not text(body[1]).startswith('lea r9, [rip + '):
            continue
        found.add(rip_of(body[1]))
    if len(found) != 1:
        raise SystemExit(f'{name}: {len(found)} registration thunks name it (expected 1)')
    return found.pop()


def tooltip_update(binary, text_rva, code):
    globals_ = {define_global(binary, text_rva, code, name) for name in DEFINES}
    readers = []
    for begin, end in binary.functions:
        if not text_rva <= begin < text_rva + len(code):
            continue
        seen = {rip_of(i) for i in instructions(binary, begin, end)} & globals_
        if seen == globals_:
            readers.append(begin)
    if len(readers) != 1:
        raise SystemExit(f'CTooltipManager::Update: {len(readers)} routines read all three tooltip timers (expected 1)')
    start = readers[0]
    # The span that reads them may be a chained entry; the routine starts where the run of entries starts.
    while True:
        previous = binary.enclosing(start - 1)
        if not previous or previous[1] != start:
            break
        start = previous[0]
    return start, kernel_size(binary, start)


def leaf_size(binary, rva):
    for ins in binary.cs.disasm(binary.read(rva, 0x400), rva):
        if ins.mnemonic == 'ret':
            return ins.address + ins.size - rva
        if ins.mnemonic in ('call', 'jmp'):
            raise SystemExit(f'{rva:#x}: the reset routine is expected to be a leaf')
    raise SystemExit(f'{rva:#x}: no ret within 0x400 bytes')


def check_reset(binary, reset):
    """The tip layout, read off the reset routine: four strings, then the state."""
    body = [text(i) for i in binary.cs.disasm(binary.read(reset, leaf_size(binary, reset)), reset)]
    for i in range(STRINGS):
        size = i * STRING_SIZE + TEXT_OFFSET + 0x10
        if not any(t in body for t in (f'mov qword ptr [rcx + {hex(size)}], rdx',)):
            raise SystemExit(f'reset: string {i} size at +{size:#x} is not cleared')
    if f'mov qword ptr [rcx + {hex(STATE_OFFSET)}], rdx' not in body or \
            f'mov word ptr [rcx + {hex(STATE_OFFSET + 8)}], 1' not in body:
        raise SystemExit('reset: the state after the strings is not the expected qword and word')
    return leaf_size(binary, reset)


def providers(binary, update, size):
    body = instructions(binary, update, update + size)
    tip = reset = None
    for a, b in zip(body, body[1:]):
        if text(a).startswith('lea rcx, [rip + ') and b.mnemonic == 'call' and b.operands[0].type == capstone.CS_OP_IMM:
            target = rip_of(a)
            if section_of(binary, target) == '.data' and b.operands[0].imm != update:
                try:
                    check_reset(binary, b.operands[0].imm)
                except SystemExit:
                    continue
                if tip is not None and tip != target:
                    raise SystemExit('Update resets more than one tip')
                tip, reset = target, b.operands[0].imm
    if tip is None:
        raise SystemExit('Update: no call resets a tip with the expected layout')
    handler = idler = mouse = None
    idler_global = input_offset = None
    for i, ins in enumerate(body):
        raw = bytes(ins.bytes)
        if ins.mnemonic != 'call' or raw[:2] != INDIRECT_CALL or len(raw) != 6:
            continue
        slot = struct.unpack_from('<I', raw, 2)[0]
        before = [text(x) for x in body[max(0, i - 4):i]]
        after = body[i + 1:i + 16]
        if before[-2:] == ['mov rax, qword ptr [r15]', 'mov rcx, r15'] and text(after[0]) == 'mov rcx, rax':
            get = next((k for k, x in enumerate(after) if text(x) == 'call qword ptr [rax]'), None)
            if get is None or text(after[get - 1]) != 'mov rdx, r15' or rip_of(after[get - 2]) != tip:
                raise SystemExit(f'{ins.address:#x}: the handler is not asked for the tip right after the getter')
            if handler:
                raise SystemExit('two handler getter sites')
            handler = (ins.address, slot)
        elif before[-1:] == ['mov rdx, r15'] and rip_of(body[i - 2]) == tip and text(body[i - 3]) == 'mov rax, qword ptr [rcx]' \
                and text(body[i - 4]).startswith('mov rcx, qword ptr [rip + '):
            if idler:
                raise SystemExit('two idler BuildToolTip sites')
            idler = (ins.address, slot, rip_of(body[i - 4]))
        elif text(body[i - 1]).startswith('lea rdx, [') and text(body[i - 2]) == 'mov rax, qword ptr [rcx]' and \
                text(body[i - 3]).startswith('mov rcx, qword ptr [rax + ') and text(body[i - 4]).startswith('mov rax, qword ptr [rip + '):
            if mouse:
                raise SystemExit('two mouse position reads')
            mouse = (ins.address, slot)
            idler_global = rip_of(body[i - 4])
            input_offset = body[i - 3].operands[1].mem.disp
    if not (handler and idler and mouse):
        raise SystemExit(f'Update: handler {handler}, idler {idler}, mouse {mouse}: one is missing')
    if idler[2] != idler_global:
        raise SystemExit('the idler BuildToolTip is asked of and the mouse read from different globals')
    if not handler[0] < idler[0]:
        raise SystemExit('the handler is expected to be asked before the idler')
    return dict(tip=tip, reset=reset, handler=handler, idler=idler, mouse=mouse, idler_global=idler_global,
                input_offset=input_offset)


def string_assign(binary, update, size):
    body = instructions(binary, update, update + size)
    found = set()
    for i, ins in enumerate(body):
        if ins.mnemonic == 'call' and ins.operands[0].type == capstone.CS_OP_IMM and i >= 2 and \
                text(body[i - 2]) == 'mov rdx, rax' and text(body[i - 1]).startswith('lea rcx, [rip + ') and \
                text(body[i - 3]).startswith('jne ') and text(body[i - 4]) == 'cmp byte ptr [rax + r8], 0':
            found.add(ins.operands[0].imm)
    if len(found) != 1:
        raise SystemExit(f'assign: {len(found)} routines take a counted string after a strlen loop (expected 1)')
    target = found.pop()
    body = [text(i) for i in binary.cs.disasm(binary.read(target, kernel_size(binary, target)), target)]
    if 'mov qword ptr [rcx + 0x20], rsi' not in body or 'cmp qword ptr [rcx + 0x28], 0x10' not in body or \
            'lea rdi, [rcx + 0x10]' not in body:
        raise SystemExit('assign: not the expected engine string assign (size at +0x20, capacity test at +0x28)')
    return target


def fixture(binary, manifest_path, output):
    """tooltip_cache.bin: b'SMTTIP01'; the assign routine (size, external count, bytes, then (kind, offset,
    displacement offset, target) per external); the reset routine (size, bytes); the update routine (size, bytes)."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    cache = manifest['tooltip_cache']
    data = bytearray(b'SMTTIP01')
    for name in ('assign', 'reset', 'update'):
        routine = cache[name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        # Update is a fingerprint only (a span); the two routines the test runs carry their external references.
        if name != 'update' and externals(binary, code, rva) != \
                [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            raise SystemExit(f'{name}: external references differ from the manifest')
        if name == 'assign':
            records = external_records(binary, code, rva)
            data += struct.pack('<II', size, len(records)) + code
            for kind, offset, disp, target in records:
                data += struct.pack('<IIIQ', kind, offset, disp, target)
        else:
            data += struct.pack('<I', size) + code
    output.mkdir(parents=True, exist_ok=True)
    (output / 'tooltip_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='tooltip_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'tooltip_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote tooltip_cache.bin; game was not launched')


def describe_leaf(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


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
    update, size = tooltip_update(binary, text_rva, code)
    found = providers(binary, update, size)
    assign = string_assign(binary, update, size)
    reset_size = check_reset(binary, found['reset'])
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  tooltip_cache=dict(
                      update=describe_routine(binary, update), assign=describe_routine(binary, assign),
                      reset=describe_leaf(binary, found['reset'], reset_size),
                      tip=hex(found['tip']), handler_site=hex(found['handler'][0]), handler_slot_offset=hex(found['handler'][1]),
                      idler_site=hex(found['idler'][0]), build_slot_offset=hex(found['idler'][1]),
                      idler_global=hex(found['idler_global']), input_offset=hex(found['input_offset']),
                      mouse_site=hex(found['mouse'][0]), mouse_slot_offset=hex(found['mouse'][1]),
                      strings=STRINGS, string_size=hex(STRING_SIZE), text_offset=hex(TEXT_OFFSET),
                      state_offset=hex(STATE_OFFSET), state_size=hex(STATE_SIZE)))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Update {update:#x} ({size} bytes), tip {found["tip"]:#x}, handler site {found["handler"][0]:#x} '
          f'(slot +{found["handler"][1]:#x}), idler site {found["idler"][0]:#x} (slot +{found["idler"][1]:#x}), '
          f'assign {assign:#x}; wrote {args.output}')


if __name__ == '__main__':
    main()
