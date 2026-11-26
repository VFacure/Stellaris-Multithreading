"""Discovery report and test fixture for features ship_exp_idle and ai_ship_regen_weekly. Static only; the game is
never launched.

    python tools/ship_daily.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/ship_daily.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                               --output research/private/<id>

Fleet row 4 (research/Fleet Performance.md). Rules, checked on the executable:

- The update: the one direct call of task 101's kernel (the manifest's fleet_trace id 101), CShip's daily
  self-update. Its last instruction is a jump to the experience routine.
- The experience routine adds a fixed-point gain to the ship's experience. The gain is a define global loaded by
  `cmovne` after two tests on the ship's fleet: its combat record's participant count and its combat flag. The
  fleet comes from the engine's inlined registry lookup on the ship's fleet id, with a null-fleet global for a stale
  id. Those fields and globals are read from these instructions.
- The regen routine: the update's call that stores the results of three calls to one routine into three ship fields
  (the regen rates). Its return address is where the hook acts.
- The repair routine: the only other routine that loads all three rates. It reads hull, its maximum and its rate
  together; for armor and shields it loads the rate beside the current value after calling a maximum getter, whose
  first loads are the stored maximum and the cap ratio.
- The owner chain: the routine the experience routine calls first with the ship, a leaf that repeats the fleet lookup
  and then looks the fleet's owner id up in the weekly AI layout's country registry.

The fixture ship_daily.bin holds the four hash-checked routines and their external references, from the reviewed
manifest only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
import code_patches
from code_patches import external_records, text_section
from fleet_kernels import kernel_size

ROUTINES = ('update', 'experience', 'regen', 'owner')


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def body(binary, rva, size):
    return list(binary.cs.disasm(binary.read(rva, size), rva))


def rip(ins):
    """The RIP-relative target of the instruction's memory operand."""
    for op in ins.operands:
        if op.type == 3 and op.mem.base == 41:  # CS_OP_MEM, X86_REG_RIP
            return ins.address + ins.size + op.mem.disp
    raise SystemExit(f'{ins.address:#x}: expected a RIP-relative operand in {text(ins)}')


def disp(ins, index=None):
    ops = [op for op in ins.operands if op.type == 3]
    if len(ops) != 1:
        raise SystemExit(f'{ins.address:#x}: expected one memory operand in {text(ins)}')
    return ops[0].mem.disp


def routine_size(binary, rva):
    """The unwind span that starts at rva plus the contiguous spans whose unwind data chains back into it (a routine
    split by the compiler). A contiguous span with its own unwind data is the next routine."""
    entries = binary.pe.DIRECTORY_ENTRY_EXCEPTION
    index = binary.starts.index(rva) if rva in binary.starts else -1
    if index < 0:
        raise SystemExit(f'{rva:#x}: no unwind entry starts here')
    end = binary.functions[index][1]
    for entry in entries[index + 1:]:
        info = getattr(entry, 'unwindinfo', None)
        if entry.struct.BeginAddress != end or info is None or not info.Flags & 4:
            break
        end = entry.struct.EndAddress
    return end - rva


def leaf_size(binary, rva):
    """A leaf with no unwind entry: up to and including its first ret, with no stack adjustment."""
    for ins in binary.cs.disasm(binary.read(rva, 0x200), rva):
        if 'rsp' in ins.op_str or ins.mnemonic in ('push', 'pop'):
            raise SystemExit(f'{rva:#x}: not a frameless leaf ({text(ins)})')
        if ins.mnemonic == 'ret':
            return ins.address + ins.size - rva
    raise SystemExit(f'{rva:#x}: no ret within 0x200 bytes')


def routine_record(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in code_patches.externals(binary, code, rva)])


# The static C runtime sits at the end of .text on these builds; the kernel's other calls are the task-context
# getter (manifest routine) and runtime helpers.
CRT_START = 0x2000000


def find_update(binary, kernel, task_context):
    calls = [i for i in body(binary, kernel, kernel_size(binary, kernel)) if i.mnemonic == 'call' and i.op_str.startswith('0x')]
    targets = {int(i.op_str, 16) for i in calls}
    ship = [t for t in targets if binary.enclosing(t) and binary.enclosing(t)[0] == t and t != task_context and t < CRT_START]
    if len(ship) != 1:
        raise SystemExit(f'task 101 kernel {kernel:#x}: expected one per-ship call, found {sorted(hex(t) for t in ship)}')
    return ship[0]


def fleet_lookup(code, what):
    """The inlined fleet registry lookup: mov rdx,[rip+reg] ; ... mov r8d,[ship+id] ; ... cmp [obj+fid], r8d ; je ;
    mov rcx|rax,[rip+null]. Returns (first index, registry, ship fleet id, fleet id, null fleet)."""
    for i, ins in enumerate(code):
        if text(ins).startswith('mov rdx, qword ptr [rip + '):
            window = code[i:i + 20]
            ids = [w for w in window if text(w).startswith('mov r8d, dword ptr [') and 'rip' not in w.op_str]
            cmps = [w for w in window if w.mnemonic == 'cmp' and w.op_str.endswith(', r8d')]
            nulls = [w for w in window if w.mnemonic == 'mov' and 'qword ptr [rip + ' in w.op_str and w is not ins]
            if ids and cmps and nulls:
                checks = [text(w) for w in window]
                if not any(t == 'and eax, 0xffffff' for t in checks) or not any('[rax + rcx*8 + 8]' in t for t in checks):
                    continue
                return i, rip(ins), disp(ids[0]), disp(cmps[0]), rip(nulls[0])
    raise SystemExit(f'{what}: no inlined fleet registry lookup')


def experience_fields(binary, rva, size):
    code = body(binary, rva, size)
    start, registry, ship_fleet, fleet_id, null_fleet = fleet_lookup(code, 'experience')
    tail = code[start:start + 40]
    seq = [text(i) for i in tail]
    try:
        combat_i = next(k for k, t in enumerate(seq) if t.startswith('mov rax, qword ptr [rcx + '))
        count_i = next(k for k in range(combat_i, len(seq)) if seq[k].startswith('cmp dword ptr [rax + ') and seq[k].endswith(', ebx'))
        flag_i = next(k for k in range(count_i, len(seq)) if seq[k].startswith('cmp dword ptr [rcx + ') and seq[k].endswith(', ebx'))
        gain_i = next(k for k in range(flag_i, len(seq)) if seq[k].startswith('cmovne rbx, qword ptr [rip + '))
    except StopIteration:
        raise SystemExit('experience: the combat test before the gain is not where the rules expect it')
    if not any(t == 'xor ebx, ebx' for t in seq[:combat_i]) or seq[count_i + 1] != 'je ' + seq[count_i + 1].split(' ')[1] \
            or not seq[count_i + 1].startswith('je '):
        raise SystemExit('experience: the gain is not zero unless both combat tests pass')
    if not seq[flag_i + 1].startswith('cmovne rbx'):
        raise SystemExit('experience: the flag test does not select the gain')
    # The gain is multiplied in and added to the ship's experience, which is stored back.
    stores = [i for i in code if text(i).startswith('mov qword ptr [rsi + ') and text(i).endswith('], rcx')]
    if len(stores) != 1:
        raise SystemExit('experience: expected one store of the new experience')
    return dict(fleet_registry=hex(registry), null_fleet=hex(null_fleet), ship_fleet_id=hex(ship_fleet),
                fleet_id=hex(fleet_id), fleet_combat=hex(disp(tail[combat_i])), combat_count=hex(disp(tail[count_i])),
                fleet_combat_flag=hex(disp(tail[flag_i])), exp_gain=hex(rip(tail[gain_i])),
                experience_offset=hex(disp(stores[0])))


def owner_fields(binary, rva, size, weekly):
    code = body(binary, rva, size)
    start, registry, ship_fleet, fleet_id, null_fleet = fleet_lookup(code, 'owner')
    rest = code[start + 1:]
    country = [k for k, i in enumerate(rest) if text(i).startswith('mov rdx, qword ptr [rip + ')]
    if len(country) != 1 or rip(rest[country[0]]) != int(weekly['country_registry_global_rva'], 16):
        raise SystemExit("owner: the second lookup is not the weekly AI layout's country registry")
    after = rest[country[0]:]
    owner = [i for i in after if text(i).startswith('mov r8d, dword ptr [rax + ')]
    cmp = [i for i in after if i.mnemonic == 'cmp' and i.op_str.endswith(', r8d')]
    if len(owner) != 1 or len(cmp) != 1 or disp(cmp[0]) != int(weekly['country_id_offset'], 16):
        raise SystemExit('owner: the fleet owner id or the country id check is not where the rules expect it')
    return dict(fleet_registry=hex(registry), null_fleet=hex(null_fleet), ship_fleet_id=hex(ship_fleet),
                fleet_id=hex(fleet_id), fleet_owner_id=hex(disp(owner[0])))


def regen_fields(binary, update, update_size):
    code = body(binary, update, update_size)
    for k, ins in enumerate(code):
        if ins.mnemonic != 'call' or not ins.op_str.startswith('0x'):
            continue
        target = int(ins.op_str, 16)
        span = binary.enclosing(target)
        if not span or span[0] != target:
            continue
        inner = body(binary, target, routine_size(binary, target))
        calls = [j for j, i in enumerate(inner) if i.mnemonic == 'call' and i.op_str.startswith('0x')]
        if len(calls) != 3 or len({inner[j].op_str for j in calls}) != 1:
            continue
        rates, maxima = [], []
        for n, j in enumerate(calls):
            store = [i for i in inner[j + 1:j + 4] if text(i).startswith('mov qword ptr [rbx + ') and text(i).endswith('], rax')]
            begin = calls[n - 1] + 1 if n else 0
            reads = [i for i in inner[begin:j] if text(i).startswith('mov rax, qword ptr [r') and 'rip' not in i.op_str
                     and ('[rcx + ' in i.op_str or '[rbx + ' in i.op_str)]
            if not store or not reads:
                break
            rates.append(disp(store[0]))
            maxima.append(disp(reads[0]))
        if len(rates) == 3:
            return target, routine_size(binary, target), ins.address + ins.size, rates, maxima
    raise SystemExit('update: no call stores three results of one routine into the ship')


def repair_fields(binary, text_rva, code, regen, rates, maxima):
    """The one routine besides regen that loads all three rates and all three maxima; read hull, armor and shield
    from it."""
    found = {}
    wanted = set(rates) | set(maxima)
    for rate in wanted:
        pattern = struct.pack('<i', rate)
        at = code.find(pattern)
        while at >= 0:
            # Count only an instruction that loads the rate: mov r64, qword ptr [base + rate].
            for back in range(3, 8):
                ins = next(binary.cs.disasm(code[at - back:at - back + 15], text_rva + at - back), None)
                if ins and ins.size >= back + 4 and ins.mnemonic == 'mov' and                         text(ins).split(', ', 1)[-1] .startswith('qword ptr [r') and disp(ins) == rate and                         not ins.op_str.startswith('qword'):
                    span = binary.enclosing(text_rva + at)
                    if span:
                        found.setdefault(span[0], set()).add(rate)
                    break
            at = code.find(pattern, at + 1)
    # The repair routine is one unwind span chain; group spans by their chain start.
    users = [s for s, r in found.items() if r == wanted and s != regen]
    if len(users) != 1:
        raise SystemExit(f'repair: expected one routine that loads every rate and maximum, found {[hex(u) for u in users]}')
    begin = users[0]
    repair = body(binary, begin, routine_size(binary, begin))
    seq = [text(i) for i in repair]
    hull_rate, armor_rate, shield_rate = rates
    out = {}
    for k, t in enumerate(seq):
        if t.startswith('mov rax, qword ptr [r14 + ') and disp(repair[k]) == hull_rate:
            m, c = repair[k + 1], repair[k + 2]
            if text(m).startswith('mov rdx, qword ptr [r14 + ') and text(c).startswith('mov rcx, qword ptr [r14 + '):
                out['hull_max'], out['hull'] = disp(m), disp(c)
    for name, rate in (('armor', armor_rate), ('shield', shield_rate)):
        for k, t in enumerate(seq):
            if t.startswith('mov rbx, qword ptr [r14 + ') and disp(repair[k]) == rate:
                cur, load_max, getter = repair[k - 1], repair[k - 2], repair[k - 3]
                if not (text(cur).startswith('mov rdi, qword ptr [r14 + ') and text(load_max) == 'mov rcx, qword ptr [rax]'
                        and getter.mnemonic == 'call'):
                    continue
                g = body(binary, int(getter.op_str, 16), 0x20)
                if not (text(g[1]).startswith('mov r9, qword ptr [rcx + ') and text(g[3]).startswith('mov r10, qword ptr [rcx + ')
                        and text(g[2]) == 'mov r11, rdx'):
                    raise SystemExit(f'repair: {name} maximum getter is not max times ratio')
                out[name], out[f'{name}_max'], out[f'{name}_ratio'] = disp(cur), disp(g[1]), disp(g[3])
    need = ('hull', 'hull_max', 'armor', 'armor_max', 'armor_ratio', 'shield', 'shield_max', 'shield_ratio')
    if any(n not in out for n in need):
        raise SystemExit(f'repair: fields not found: {[n for n in need if n not in out]}')
    if [out['hull_max'], out['armor_max'], out['shield_max']] != maxima:
        raise SystemExit(f'repair and regen disagree on the maxima: {out} {maxima}')
    out.update(hull_rate=hull_rate, armor_rate=armor_rate, shield_rate=shield_rate)
    return begin, {k: hex(v) for k, v in out.items()}


def discover(binary, manifest):
    kernel = next(int(t['rva'], 16) for t in manifest['fleet_trace']['targets'] if t['id'] == 101)
    update = find_update(binary, kernel, int(manifest['routines']['task_context_getter']['rva'], 16))
    update_size = routine_size(binary, update)
    code = body(binary, update, update_size)
    last = code[-1]
    while last.mnemonic == 'int3':
        code.pop(); last = code[-1]
    jumps = [i for i in code if i.mnemonic == 'jmp' and i.op_str.startswith('0x') and not update <= int(i.op_str, 16) < update + update_size]
    if len(jumps) != 1:
        raise SystemExit(f'update {update:#x}: expected one tail jump out, found {len(jumps)}')
    experience = int(jumps[0].op_str, 16)
    experience_size = routine_size(binary, experience)
    exp = experience_fields(binary, experience, experience_size)
    owner_calls = [i for i in body(binary, experience, experience_size) if i.mnemonic == 'call' and i.op_str.startswith('0x')]
    owner = int(owner_calls[0].op_str, 16)
    owner_size = leaf_size(binary, owner)
    own = owner_fields(binary, owner, owner_size, manifest['weekly_ai'])
    for key in ('fleet_registry', 'null_fleet', 'ship_fleet_id', 'fleet_id'):
        if own[key] != exp[key]:
            raise SystemExit(f'owner and experience disagree on {key}')
    regen, regen_size, regen_return, rates, maxima = regen_fields(binary, update, update_size)
    text_rva, text_code = text_section(binary)
    repair, ship = repair_fields(binary, text_rva, text_code, regen, rates, maxima)
    weekly = manifest['weekly_ai']
    for key in ('registry_entries_offset', 'registry_count_offset'):
        if key not in weekly:
            raise SystemExit(f'weekly_ai.{key} missing')
    return dict(update=routine_record(binary, update, update_size),
                experience=routine_record(binary, experience, experience_size),
                regen=routine_record(binary, regen, regen_size),
                owner=routine_record(binary, owner, owner_size),
                regen_return=hex(regen_return), fleet_registry_global=exp['fleet_registry'], null_fleet_global=exp['null_fleet'],
                ship_fleet_id=exp['ship_fleet_id'], fleet_id=exp['fleet_id'], fleet_combat=exp['fleet_combat'],
                combat_count=exp['combat_count'], fleet_combat_flag=exp['fleet_combat_flag'], exp_gain_global=exp['exp_gain'],
                fleet_owner_id=own['fleet_owner_id'], **ship,
                evidence=dict(task_101_kernel=hex(kernel), experience_store=exp['experience_offset'], repair=hex(repair)))


def fixture(binary, manifest_path, output):
    """ship_daily.bin: b'SMTSHD01'; per routine in ROUTINES order: rva, size, bytes, external count, then per external
    kind (0 call, 1 jump, 2 rip, 3 gs), offset, displacement offset, target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    section = manifest['ship_daily']
    data = bytearray(b'SMTSHD01')
    for name in ROUTINES:
        r = section[name]
        rva, size = int(r['rva'], 16), r['size']
        code = binary.read(rva, size)
        if hashlib.sha256(code).hexdigest() != r['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        records = external_records(binary, code, rva)
        data += struct.pack('<QI', rva, size) + code + struct.pack('<I', len(records))
        for kind, offset, displacement, target in records:
            data += struct.pack('<IIIQ', kind, offset, displacement, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'ship_daily.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='ship_daily.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'ship_daily_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote ship_daily.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, help='reviewed manifest for the kernel and weekly AI fields (discovery)')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    source = args.fixture or args.manifest
    if not source:
        parser.error('supply --manifest or --fixture')
    manifest = json.loads(source.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    found = discover(binary, manifest)
    if 'ship_daily' in manifest:
        reviewed = {k: v for k, v in manifest['ship_daily'].items() if k not in ('evidence', 'note')}
        mine = {k: v for k, v in found.items() if k != 'evidence'}
        if reviewed != mine:
            diff = sorted(k for k in set(reviewed) | set(mine) if reviewed.get(k) != mine.get(k))
            raise SystemExit(f'the reviewed manifest differs from discovery in: {diff}')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  ship_daily=found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'update {found["update"]["rva"]}, experience {found["experience"]["rva"]}, regen {found["regen"]["rva"]} '
          f'(return {found["regen_return"]}), owner {found["owner"]["rva"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
