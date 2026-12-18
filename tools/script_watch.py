"""Discovery report and manifest check for the script watch (second mask word: Feature2::script_watch). Static only;
the game is never launched.

    python tools/script_watch.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/script_watch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]

What the engine does (4.6.0 and 4.6.1):

- An event's trigger is evaluated by one routine, (event, scope) -> bool. When the engine's own script profiler is on
  (a byte flag; off in normal play), it names its node "event." + the event's id + ".trigger", reading the id from the
  event's id. The id is the engine's own string type at event+HOLDER: a 4-byte kind, then an MSVC std::string at
  +STRING_IN_HOLDER (data or inline buffer, size at +0x10, capacity at +0x18 of that string). So the characters' string
  is at event+NAME. The trigger hands the holder to the profiler's name builder, which reads the string inside it.
- An event runs (its immediate effects, its options' effects through the same object, then its after effects) in one
  routine. Its `this` is the event's second table pointer, at event+RUN_THIS (the event's constructor stores that table
  there), so the same name string is at this-(RUN_THIS-NAME);
  the profiler names its nodes "event." + id + ".immediate" / ".after". It reads the scope in rdx and the scope's
  type id in r8d, nothing in r9 and nothing on the stack, and returns with a plain `ret`.

The feature times both routines per event (its runs and the time spent, other events it starts subtracted) and writes
the events that cost most per game day to stellaris_mt_script.log every 30 game days. It changes nothing in the game.
Each fact the hooks rely on is checked here: both routines are found from the profiler's strings (unique), their
argument registers, the absence of stack arguments, the name's offset and layout, and their plain returns.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
import numpy as np
from capstone import x86

from binary_query import Binary
from code_patches import routine_of, text_section
from extract_test_kernels import externals

HOLDER, STRING_IN_HOLDER, RUN_THIS = 0x10, 0x10, 0x78
NAME = HOLDER + STRING_IN_HOLDER   # 0x20: the MSVC string both hooks key on and read
# The sampled names: a scripted trigger call site keeps its name in an engine string at +0x40 (string at +0x50); an
# on_action keeps its id as an event does (string at +0x20).
TRIGGER_HOLDER, ON_ACTION_NAME = 0x40, 0x20


def fail(message):
    raise SystemExit(f'script_watch: {message}')


def routine_record(binary, start, size, lines):
    """The routine's hash over all its bytes (switch tables included), and the external references of its code (the
    instructions `decode` gave)."""
    code = binary.read(start, size)
    scanned = code[:lines[-1].address + lines[-1].size - start]
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, scanned, start)])


def switch_tables(lines, start, end):
    """The image-relative tables the instructions index inside the routine (`[base + index*scale + table]`):
    {table: scale}."""
    found = {}
    for i in lines:
        for op in i.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.index and op.mem.base != x86.X86_REG_RIP and \
                    start < op.mem.disp < end:
                found[op.mem.disp] = op.mem.scale
    return found


def decode(binary, start, size):
    """The routine's instructions. A routine may end in its switch's tables (the event run does: a table of 4-byte
    RVAs of its own code and a byte table of indices into it, both read through the image base). Then the code must
    decode exactly up to the first table, every table the code reads lies after it, each RVA lands in the code and each
    index in the RVA table."""
    end = start + size
    lines = list(binary.cs.disasm(binary.read(start, size), start))
    # The first table is the lowest one the instructions before it index (bytes past it may decode as anything).
    first = next((t for t in sorted(switch_tables(lines, start, end))
                  if t in switch_tables([i for i in lines if i.address < t], start, end)), None)
    if first is None:
        if sum(i.size for i in lines) < size - 16:
            fail(f'{start:#x}: incomplete decode')
        return lines
    lines = [i for i in lines if i.address < first]
    tables = switch_tables(lines, start, end)
    if not lines or lines[-1].address + lines[-1].size != first:
        fail(f'{start:#x}: the code does not decode exactly up to its switch table at {first:#x}')
    bounds = sorted(tables) + [end]
    targets = 0
    for k, table in enumerate(sorted(tables)):
        if tables[table] == 4:
            entries = struct.unpack('<%dI' % ((bounds[k + 1] - table) // 4), binary.read(table, bounds[k + 1] - table))
            if any(not start <= e < first for e in entries):
                fail(f'{start:#x}: the switch table at {table:#x} holds an RVA outside the routine\'s code')
            targets = max(targets, len(entries))
    for table, scale in tables.items():
        if scale == 1 and any(b >= targets for b in binary.read(table, bounds[bounds.index(table) + 1] - table)):
            fail(f'{start:#x}: the index table at {table:#x} names a case past the RVA table')
    return lines


def rip_targets(ins):
    out = []
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            out.append(ins.address + ins.size + op.mem.disp)
    return out


def routines_loading(binary, text_rva, text, target):
    """Routines with a RIP-relative operand that resolves to `target` (any instruction form), as (start, size)."""
    found = set()
    buf = np.frombuffer(text, dtype=np.uint8)
    candidates = []
    for k in range(4):
        n = (len(buf) - k) // 4
        disp = np.frombuffer(buf[k:k + 4 * n].tobytes(), dtype='<i4').astype(np.int64)
        at = np.arange(n, dtype=np.int64) * 4 + k
        # a displacement that ends its instruction: the operand resolves to rva+4+disp
        candidates.extend((text_rva + at[np.nonzero(text_rva + at + 4 + disp == target)[0]]).tolist())
    for rva in candidates:
        span = binary.enclosing(rva)
        if not span:
            continue
        start, size = routine_of(binary, rva)
        # A candidate routine may end in a jump table (4.6.2's 0x9fe6f0 does): its code decodes up to the table, and
        # the candidate must lie in the decoded part.
        lines = list(binary.cs.disasm(binary.read(start, size), start))
        if not lines or rva >= lines[-1].address + lines[-1].size:
            fail(f'{start:#x}: the candidate reference at {rva:#x} lies past the decoded code')
        for ins in lines:
            if ins.address <= rva < ins.address + ins.size and target in rip_targets(ins):
                found.add((start, size))
    return sorted(found)


def literal_rvas(binary, text):
    """Every RVA of the NUL-terminated string in the image's data sections (the engine packs short literals)."""
    raw, out = text.encode() + b'\0', []
    for section in binary.pe.sections:
        if section.Characteristics & 0x20000000:
            continue
        data = binary.data[section.PointerToRawData:section.PointerToRawData + section.SizeOfRawData]
        at = data.find(raw)
        while at >= 0:
            out.append(section.VirtualAddress + at)
            at = data.find(raw, at + 1)
    return out


def writes(ins, reg):
    _, written = ins.regs_access()
    return any(ins.reg_name(r) == reg for r in written)


def reads(ins, reg):
    read, _ = ins.regs_access()
    return any(ins.reg_name(r) == reg for r in read)


def frame(lines):
    """(pushes, rsp distance below entry after the prologue, rbp distance below entry or None) from the prologue."""
    pushes, sub, rbp = 0, 0, None
    for ins in lines[:16]:
        text = f'{ins.mnemonic} {ins.op_str}'
        if ins.mnemonic == 'push':
            pushes += 1
        elif text.startswith('sub rsp, '):
            sub = int(ins.op_str.split(', ')[1], 16)
        elif text.startswith('lea rbp, [rsp'):
            disp = ins.operands[1].mem.disp
            rbp = 8 * pushes - disp + (sub if sub else 0)
    return pushes, 8 * pushes + sub, rbp


def check_calling(lines, name):
    """No read of r9 before it is written, no stack argument, every return a plain ret."""
    pushes, below, rbp_below = frame(lines)
    r9_written = False
    for ins in lines:
        if not r9_written and reads(ins, 'r9'):
            fail(f'{name}: {ins.address:#x} reads r9 before writing it (a fourth argument)')
        if writes(ins, 'r9'):
            r9_written = True
        for op in ins.operands:
            if op.type != capstone.CS_OP_MEM:
                continue
            base = ins.reg_name(op.mem.base) if op.mem.base else ''
            if base == 'rsp' and op.mem.disp >= below + 0x28:
                fail(f'{name}: {ins.address:#x} reads the caller\'s stack (a stack argument)')
            if base == 'rbp' and rbp_below is not None and op.mem.disp >= rbp_below + 0x28 and op.access & capstone.CS_AC_READ:
                # spill slots of the caller's home area are below +0x28; anything above the home area is an argument
                fail(f'{name}: {ins.address:#x} reads the caller\'s stack through rbp (a stack argument)')
        if ins.mnemonic == 'ret' and ins.op_str:
            fail(f'{name}: {ins.address:#x} returns with `ret {ins.op_str}`')


def kept(lines, reg, until, saved_as=None):
    """`reg` (an argument register) is not written before the instruction at `until`."""
    for ins in lines:
        if ins.address >= until:
            return True
        if writes(ins, reg) and not (saved_as and ins.mnemonic == 'mov' and ins.op_str == f'{saved_as}, {reg}'):
            return False
    return False


def run_table_at(binary, text_rva, text, run):
    """True when the run routine sits in a table whose start (at most 8 slots before it) some code stores at
    [reg+RUN_THIS] right after loading it, and that code stored the event's first table at [reg] just before."""
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    slots, at = [], binary.data.find(struct.pack('<Q', base + run))
    while at != -1:
        slots.append(binary.pe.get_rva_from_offset(at))
        at = binary.data.find(struct.pack('<Q', base + run), at + 1)
    arr = np.frombuffer(text, dtype=np.uint8)
    for k in np.nonzero(arr[:-7] == 0x8d)[0]:
        if k < 1 or arr[k - 1] not in (0x48, 0x4c) or arr[k + 1] & 0xc7 != 0x05:
            continue
        target = text_rva + int(k) + 6 + struct.unpack_from('<i', text, int(k) + 2)[0]
        if not any(0 <= slot - target <= 8 * 8 for slot in slots):
            continue
        start = text_rva + int(k) - 1
        ins = list(binary.cs.disasm(binary.read(start - 0x10, 0x20), start - 0x10))
        mine = [n for n, i in enumerate(ins) if i.address == start]
        if not mine or mine[0] + 1 >= len(ins):
            continue
        store = ins[mine[0] + 1]
        loaded = ins[mine[0]].reg_name(ins[mine[0]].operands[0].reg)
        if store.mnemonic == 'mov' and store.op_str.endswith(f'+ {RUN_THIS:#x}], {loaded}'):
            event_reg = store.op_str.split('[')[1].split(' ')[0]
            if any(i.mnemonic == 'mov' and i.op_str == f'qword ptr [{event_reg}], {loaded}' for i in ins[:mine[0]]):
                return True
    return False


def sampled_names(binary, manifest):
    """The two offsets the sampled section reads, proven from the instructions of the routines the other features
    already review: the scripted trigger cache's vtable and the pulse spread's on_action runner."""
    if 'vtable' not in manifest.get('scripted_trigger_cache', {}) or 'runner' not in manifest.get('pulse_spread', {}):
        fail('the sampled names need the scripted_trigger_cache and pulse_spread sections: review those first')
    trigger_vtable = int(manifest['scripted_trigger_cache']['vtable'], 16)
    runner = manifest['pulse_spread']['runner']
    text_rva, text = text_section(binary)
    arr = np.frombuffer(text, dtype=np.uint8)
    factory = None
    for k in np.nonzero(arr[:-7] == 0x8d)[0]:
        k = int(k)
        if arr[k - 1] not in (0x48, 0x4c) or arr[k + 1] & 0xc7 != 0x05:
            continue
        if text_rva + k + 6 + struct.unpack_from('<i', text, k + 2)[0] != trigger_vtable:
            continue
        start = text_rva + k - 1
        after = list(binary.cs.disasm(binary.read(start, 0x40), start))
        # lea rax, [rip + vtable]; mov [rbx], rax; ...; lea rcx, [rbx + 0x40]; call <assign>
        if len(after) > 2 and after[1].op_str == 'qword ptr [rbx], rax':
            calls = [i for i in after if i.mnemonic == 'call']
            leas = [i for i in after if f'{i.mnemonic} {i.op_str}' == f'lea rcx, [rbx + {TRIGGER_HOLDER:#x}]']
            if calls and leas and leas[0].address < calls[0].address:
                factory = calls[0].operands[0].imm
                break
    if factory is None:
        fail('scripted trigger: no factory stores its vtable and assigns a name at +0x40')
    assign = [f'{i.mnemonic} {i.op_str}' for i in binary.cs.disasm(binary.read(factory, 0x40), factory)]
    if not any(a.startswith('mov') and a.endswith(f'qword ptr [rcx + {STRING_IN_HOLDER + 0x18:#x}]') for a in assign) or \
            f'lea rdi, [rcx + {STRING_IN_HOLDER:#x}]' not in assign:
        fail('scripted trigger: the name assignment does not write an MSVC string 0x10 into the holder')
    rva, size = int(runner['rva'], 16), runner['size']
    lines = [f'{i.mnemonic} {i.op_str}' for i in binary.cs.disasm(binary.read(rva, size), rva)]
    if 'mov rbp, rdx' not in lines or \
            f'cmp qword ptr [rbp + {ON_ACTION_NAME + 0x18:#x}], 0x10' not in lines or f'lea r9, [rbp + {ON_ACTION_NAME:#x}]' not in lines:
        fail('on_action runner: the on_action (rdx) is not read as an MSVC string at +0x20')
    return hex(TRIGGER_HOLDER + STRING_IN_HOLDER), hex(ON_ACTION_NAME)


def discover(binary, manifest=None):
    text_rva, text = text_section(binary)
    strings = {s: literal_rvas(binary, s) for s in ('event.', '.trigger', '.immediate', '.after')}
    for s, v in strings.items():
        if not v:
            fail(f'string {s!r} not found')

    def loading(s):
        return {r for target in strings[s] for r in routines_loading(binary, text_rva, text, target)}
    with_event = loading('event.')
    triggers = sorted(loading('.trigger') & with_event)
    runs = sorted(loading('.immediate') & loading('.after'))
    immediate = strings['.immediate']
    if len(triggers) != 1:
        fail(f'{len(triggers)} routines name an event trigger node (expected 1): {triggers}')
    if len(runs) != 1:
        fail(f'{len(runs)} routines name an event immediate and after node (expected 1): {runs}')
    (t_start, t_size), (r_start, r_size) = triggers[0], runs[0]

    # The trigger routine: the id's holder is handed over at rcx+HOLDER, rcx unchanged since entry, and the routine it
    # goes to reads an MSVC std::string at +STRING_IN_HOLDER inside it (capacity, then the size at +0x10 past that).
    lines = t_lines = decode(binary, t_start, t_size)
    name_reads = [i for i in lines if i.mnemonic == 'lea' and len(i.operands) == 2 and i.operands[1].type == capstone.CS_OP_MEM
                  and i.reg_name(i.operands[1].mem.base) == 'rcx' and i.operands[1].mem.disp == HOLDER]
    if not name_reads or not kept(lines, 'rcx', name_reads[0].address):
        fail('event trigger: the id holder is not taken at rcx+0x10 from the entry rcx')
    holder_reg = name_reads[0].reg_name(name_reads[0].operands[0].reg)
    after = [i for i in lines if i.address > name_reads[0].address]
    call = next((i for i in after[:6] if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM), None)
    if call is None:
        fail('event trigger: the id holder is not handed to a direct call')
    callee = [f'{i.mnemonic} {i.op_str}' for i in binary.cs.disasm(binary.read(call.operands[0].imm, 0x80), call.operands[0].imm)]
    inner = [c for c in callee if c.startswith(f'lea ') and f'[{holder_reg} + {STRING_IN_HOLDER:#x}]' in c]
    if not inner:
        fail('event trigger: the id holder\'s routine does not take the string at +0x10 inside it')
    string_reg = inner[0].split()[1].rstrip(',')
    if f'cmp qword ptr [{string_reg} + 0x18], 0x10' not in callee or \
            f'mov {holder_reg}, qword ptr [{holder_reg} + {STRING_IN_HOLDER + 0x10:#x}]' not in callee:
        fail('event trigger: the string inside the holder is not read as an MSVC std::string (capacity +0x18, size +0x10)')
    check_calling(lines, 'event trigger')
    t_code = binary.read(t_start, t_size)

    # The run routine: this (rcx) kept in r14; the name read at r14-(RUN_THIS-NAME) before the ".immediate" node.
    lines = r_lines = decode(binary, r_start, r_size)
    moves = [i for i in lines if writes(i, 'r14') and i.mnemonic != 'pop']   # the epilogue restores the caller's r14
    if not moves or f'{moves[0].mnemonic} {moves[0].op_str}' != 'mov r14, rcx' or len(moves) != 1 or not kept(lines, 'rcx', moves[0].address):
        fail('event run: `this` is not kept in r14 once, from the entry rcx')
    imm = [i for i in lines if set(immediate) & set(rip_targets(i))]
    names = [i for i in lines if i.mnemonic == 'lea' and len(i.operands) == 2 and i.operands[1].type == capstone.CS_OP_MEM
             and i.reg_name(i.operands[1].mem.base) == 'r14' and i.operands[1].mem.disp == NAME - RUN_THIS]
    if not imm or not names or not any(n.address < imm[0].address for n in names):
        fail('event run: the event name is not read at this-0x58 before the immediate node')
    # The run routine's `this` is event+RUN_THIS: the event's constructor stores the table holding it there.
    if not run_table_at(binary, text_rva, text, r_start):
        fail(f'event run: no constructor stores the run routine\'s table at +{RUN_THIS:#x} of the event')
    if not any(i.mnemonic == 'cmp' and 'r8d' in i.op_str for i in lines[:20]):
        fail('event run: the scope type in r8d is not read at entry')
    check_calling(lines, 'event run')

    # The name string: MSVC std::string (inline buffer below 16 bytes of capacity; capacity at +0x18).
    sso = [i for i in lines if f'{i.mnemonic} {i.op_str}'.startswith('cmp qword ptr [rdx + 0x18], 0x10')]
    if not sso:
        fail('event run: the name is not read as a std::string (capacity check at +0x18)')
    return dict(note='Checked by tools/script_watch.py (static); see research/Script Watch.md.',
                event_trigger=routine_record(binary, t_start, t_size, t_lines),
                event_run=routine_record(binary, r_start, r_size, r_lines),
                trigger_name_offset=hex(NAME), run_name_offset=f'-{RUN_THIS - NAME:#x}',
                **(dict(zip(('scripted_trigger_name_offset', 'on_action_name_offset'), sampled_names(binary, manifest)))
                   if manifest else {}),
                strings={k: [hex(v) for v in vs] for k, vs in strings.items()})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--write', action='store_true', help='write the discovered section into the manifest')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8')) if args.manifest else None
    expected = manifest['executable']['sha256'] if manifest else args.expected_sha256
    if not expected:
        parser.error('supply --expected-sha256 or --manifest')
    binary = Binary(args.exe, expected_sha256=expected)
    found = discover(binary, manifest)
    if args.output:
        args.output.write_text(json.dumps(found, indent=2) + '\n', encoding='utf-8', newline='\n')
    if manifest is not None:
        if args.write:
            manifest['script_watch'] = found
            args.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
            print(f'{args.manifest}: script_watch written')
        else:
            have = manifest.get('script_watch')
            same = have and all(have.get(k) == found.get(k) for k in ('event_trigger', 'event_run', 'trigger_name_offset',
                                                                      'run_name_offset', 'scripted_trigger_name_offset',
                                                                      'on_action_name_offset'))
            if not same:
                fail('the manifest differs from the executable (or has no script_watch section); review, then --write')
            print(f'{args.manifest}: script_watch matches')
    print(json.dumps({k: (v['rva'] if isinstance(v, dict) and 'rva' in v else v) for k, v in found.items() if k != 'note'}, indent=1))


if __name__ == '__main__':
    main()
