"""Discovery report, manifest check and test fixture for the scripted trigger cache (second mask word:
Feature2::scripted_trigger_cache, backlog C7). Static only; the game is never launched.

    python tools/scripted_trigger_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/scripted_trigger_cache.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/scripted_trigger_cache.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

What the engine does (4.6.0):

- A scripted trigger used in script (`my_trigger = yes`, or with parameters) is one trigger object per call site. When
  the script loads, the class resolves the named template and builds the call site's own instance of its trigger,
  parameters substituted, at this+INSTANCE (`operator new` and a constructor, in the routine its read slot reaches).
- The class's own work (trigger slot 3, the slot nearly every trigger class overrides; tools/map_script_classes.py)
  is the evaluation (this, scope) -> bool. It reads the instance, asks the instance's evaluation with the same scope
  through the instance's virtual table, and compares the answer with the call site's yes/no (or a value). It writes
  nothing but its own stack and reads no global, so its answer is a function of the call site, the scope and what the
  instance's triggers read: the game state.
- Nothing calls it directly: the class's virtual table is its only reference, and every trigger is evaluated through
  the base class's evaluate wrapper (scope check, then slot 3).

The feature keeps the answer per (call site, scope key) only while one country's AI update runs on a thread: the
window, scope key and update numbering of the AI weight cache (src/ai_weight_cache.hpp). The AI only queues its actions
during that update, so a repeat is answered with the engine's own answer.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import external_records, find_all, routine_of, string_rva, text_section
from extract_test_kernels import externals

# The read slot (12) holds the routine that names the error below; the own-work slot (3) is the evaluation.
READ_SLOT, OWN_WORK_SLOT = 12, 3
RESOLVE_ERROR = '[%s]: Error in scripted trigger, cannot find: %s\n'
# The routines of the AI weight cache the test also runs, in fixture order after the evaluation.
WINDOW_ROUTINES = ('country_update', 'scope_constructor')


def fail(message):
    raise SystemExit(f'scripted_trigger_cache: {message}')


def routine_record(binary, rva):
    start, size = routine_of(binary, rva)
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


def rel32(binary, at):
    return at + 4 + struct.unpack('<i', binary.read(at, 4))[0]


def pointer_refs(binary, rva):
    """Every 8-byte absolute pointer to `rva` in the image (virtual tables), as RVAs."""
    pattern = struct.pack('<Q', binary.pe.OPTIONAL_HEADER.ImageBase + rva)
    found, at = [], binary.data.find(pattern)
    while at >= 0:
        found.append(binary.pe.get_rva_from_offset(at))
        at = binary.data.find(pattern, at + 1)
    return found


def slot(binary, vtable, index):
    return struct.unpack('<Q', binary.read(vtable + 8 * index, 8))[0] - binary.pe.OPTIONAL_HEADER.ImageBase


def written_register(ins, names):
    regs_read, regs_written = ins.regs_access()
    return any(ins.reg_name(r) in names for r in regs_written)


def check_evaluation(binary, start, size):
    """The facts of the own-work routine; returns the instance offset."""
    code = binary.read(start, size)
    lines = list(binary.cs.disasm(code, start))
    if sum(i.size for i in lines) != size:
        fail(f'evaluation {start:#x}: incomplete decode')
    head = [f'{i.mnemonic} {i.op_str}' for i in lines[:6]]
    if head[:3] != ['push rbx', 'sub rsp, 0x20', 'mov rbx, rcx'] or not head[3].startswith('mov rcx, qword ptr [rcx + '):
        fail('evaluation: the prologue does not keep `this` and load the instance from it')
    instance = lines[3].operands[1].mem.disp
    if head[4] != 'test rcx, rcx' or lines[5].mnemonic != 'jne' or [f'{i.mnemonic} {i.op_str}' for i in lines[6:7]] != ['xor al, al']:
        fail('evaluation: a missing instance does not answer false')
    throws = set()
    for at, ins in enumerate(lines):
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM:
                if op.mem.base == x86.X86_REG_RIP or op.mem.segment != x86.X86_REG_INVALID:
                    fail(f'evaluation: {ins.address:#x} reads a global or thread block')
                if op.access & capstone.CS_AC_WRITE and op.mem.base != x86.X86_REG_RSP:
                    fail(f'evaluation: {ins.address:#x} writes memory outside its own stack')
        if ins.mnemonic in ('call', 'jmp') and ins.operands[0].type == capstone.CS_OP_MEM:
            if ins.operands[0].mem.base in (x86.X86_REG_RSP, x86.X86_REG_RIP, x86.X86_REG_INVALID):
                fail(f'evaluation: {ins.address:#x} calls through something other than an object\'s virtual table')
        elif ins.mnemonic == 'call':
            target = ins.operands[0].imm
            if at + 1 >= len(lines) or lines[at + 1].mnemonic != 'int3':
                fail(f'evaluation: {ins.address:#x} calls {target:#x} and returns')
            throws.add(target)
        elif ins.mnemonic == 'jmp' and ins.operands[0].type == capstone.CS_OP_IMM and not start <= ins.operands[0].imm < start + size:
            fail(f'evaluation: {ins.address:#x} jumps out of the routine')
    if len(throws) != 1:
        fail('evaluation: expected one routine that does not return (the bad variant access)')
    return instance, throws.pop()


def discover(binary):
    text_rva, text = text_section(binary)
    error = string_rva(binary, RESOLVE_ERROR)
    loads = [h for h in find_all(text_rva, text, bytes.fromhex('488d1500000000'), [True] * 3 + [False] * 4) if rel32(binary, h + 3) == error]
    if len(loads) != 1:
        fail(f'{len(loads)} loads of the resolve error (expected 1)')
    resolve, _ = routine_of(binary, loads[0])
    # Each virtual table holding the read routine in its read slot; the scripted trigger class is the one whose own
    # work is a routine of its own. The other (a class that forwards straight to the instance's own work) is noted.
    tables = [r - 8 * READ_SLOT for r in pointer_refs(binary, resolve)]
    own = [(t, slot(binary, t, OWN_WORK_SLOT)) for t in tables]
    classes = [(t, w) for t, w in own if binary.enclosing(w) and binary.enclosing(w)[0] == w]
    if len(classes) != 1:
        fail(f'{len(classes)} virtual tables with the read routine and an own-work routine (expected 1)')
    vtable, evaluation = classes[0]
    start, size = routine_of(binary, evaluation)
    instance, throw = check_evaluation(binary, start, size)
    forwarders = []
    for t, w in own:
        if t == vtable:
            continue
        forward = [f'{i.mnemonic} {i.op_str}' for i in binary.cs.disasm(binary.read(w, 0x16), w)]
        if forward[:2] != [f'mov rcx, qword ptr [rcx + {instance:#x}]', 'test rcx, rcx'] or \
                f'jmp qword ptr [rax + {8 * OWN_WORK_SLOT:#x}]' not in forward:
            fail(f'virtual table {t:#x}: its own work {w:#x} is neither the evaluation nor a forwarder to the instance')
        forwarders.append(dict(vtable=hex(t), own_work=hex(w)))
    # Nothing calls or jumps to the evaluation; the virtual table is its only reference.
    branches = [h for op in (b'\xe8', b'\xe9') for h in find_all(text_rva, text, op + b'\0' * 4, [True] + [False] * 4)
                if rel32(binary, h + 1) == evaluation]
    if branches or pointer_refs(binary, evaluation) != [vtable + 8 * OWN_WORK_SLOT]:
        fail('evaluation: reached otherwise than through the class\'s virtual table')
    return dict(evaluate=routine_record(binary, evaluation), vtable=hex(vtable), resolve=hex(resolve),
                instance_offset=hex(instance), bad_variant_access=hex(throw), forwarders=forwarders)


def strip_notes(value):
    if isinstance(value, dict):
        return {k: strip_notes(v) for k, v in value.items() if k != 'note'}
    if isinstance(value, list):
        return [strip_notes(v) for v in value]
    return value


def load_routine(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        fail(f'{name}: bytes differ from the reviewed manifest')
    return rva, code


def fixture(binary, manifest, output):
    """scripted_trigger_cache.bin: b'SMTSTC01', a routine count, then per routine: rva, size, external count, the bytes,
    and (kind, offset, displacement offset, target) per external. The evaluation, then WINDOW_ROUTINES."""
    routines = [manifest['scripted_trigger_cache']['evaluate']] + [manifest['ai_weight_cache'][name] for name in WINDOW_ROUTINES]
    data = bytearray(b'SMTSTC01' + struct.pack('<I', len(routines)))
    for index, routine in enumerate(routines):
        rva, code = load_routine(binary, f'routine {index}', routine)
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'scripted_trigger_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='scripted_trigger_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'scripted_trigger_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote scripted_trigger_cache.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8')) if args.manifest else None
    expected = manifest['executable']['sha256'] if manifest else args.expected_sha256
    if not expected:
        parser.error('supply --expected-sha256 or --manifest')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary)
    if manifest:
        if strip_notes(manifest.get('scripted_trigger_cache')) != found:
            fail('the manifest differs from the instructions')
        if args.fixture:
            fixture(binary, manifest, args.fixture)
            return
        print(f'scripted_trigger_cache: the manifest matches the instructions of {manifest["build_id"]}; game was not launched')
        return
    if not args.output:
        parser.error('a discovery run needs --output')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest', **found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'scripted_trigger_cache: evaluation {found["evaluate"]["rva"]} (virtual table {found["vtable"]}, instance at '
          f'+{found["instance_offset"]}), {len(found["forwarders"])} forwarder; wrote {args.output}')


if __name__ == '__main__':
    main()
