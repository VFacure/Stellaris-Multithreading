"""The fleet ceiling's engine facts, derived from the executable. Static only; the game is never started.

    python tools/fleet_ceiling.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]
    python tools/fleet_ceiling.py --exe <stellaris.exe> --manifest <manifest> --fixture <folder>

Without --write it checks the manifest's `fleet_ceiling` section against the instructions and exits 1 on a difference;
with --write it puts the derived section there. --fixture writes fleet_ceiling.bin: the routines the test runs or reads.

What the DLL needs, and where each fact comes from (4.6.0 addresses):
- The hooked routine: the execute of the command that adds a buildable to a construction queue, `0xbd4af0`, found by
  its log line "CAddBuildableToQueueCommand id %u adding %s". Both the player's shipyard and the AI queue ships through
  this command; the queue add it calls (`0x8992c0`) pays the cost, so a command refused before it pays nothing. From its
  instructions: the buildable it owns (`[cmd+0x20]`), the slot that names the buildable's type (`call [rax+0x80]`), the
  country id (`[cmd+0x28]`), the country registry it looks the id up in, the id's offset in a country (`+0x20`) and
  the registry's fallback country.
- The military buildable types: the token ids the type slot returns, read from the token registration routine by
  name (buildable_ship, buildable_federation_ship, buildable_ship_reinforcement,
  buildable_federation_ship_reinforcement, buildable_galactic_community_ship and its reinforcement). The colony ship,
  upgrades, platforms, armies and buildings are other types.
- The country's used naval capacity: an int64 in fixed point (100000 = 1) at `country+0x33e8`, the value the AI's
  over-cap penalty (`0x819960`) compares with the maximum the max-capacity routine (`0x80d4c0`, "NAVY_SIZE_MAX")
  returns.
- Whether a buildable_ship uses naval capacity (science and construction ships do not): its design is the result of
  slot `+0x18` of the object at `buildable+8`, the growth stage index is at `+0x52c` of that object, the design's stages
  are at `+0x20` (count `+0x2c`, `0x110` bytes each), and a stage's ship size is at `+8` (the ship buildable's queue hook
  `0xde8df0`). A ship size's base naval capacity usage is the int64 at `+0x6a8` (the design stat
  "SHIP_STAT_NAVAL_CAP", `0xe876b0`).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

import capstone

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_map import Image  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MAGIC = b'SMTFCL01'
BASE = 0x140000000
MILITARY = ('buildable_ship', 'buildable_federation_ship', 'buildable_ship_reinforcement',
            'buildable_federation_ship_reinforcement', 'buildable_galactic_community_ship',
            'buildable_galactic_community_ship_reinforcement')
LOG_LINE = b'CAddBuildableToQueueCommand id %u adding %s'


class Problem(Exception):
    pass


def disasm(image: Image, start: int, size: int):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    return list(md.disasm(image.read(start, size), start))


def text(image: Image):
    t = next(s for s in image.sections if s['code'])
    return t['va'], image.data[t['raw']:t['raw'] + t['raw_size']]


def string_rva(image: Image, s: bytes) -> int:
    hits = [m.start() for m in re.finditer(re.escape(s + b'\0'), image.data) if m.start() == 0 or image.data[m.start() - 1] == 0]
    if len(hits) != 1:
        raise Problem(f'{s!r}: {len(hits)} copies')
    off = hits[0]
    for sec in image.sections:
        if sec['raw'] <= off < sec['raw'] + sec['raw_size']:
            return sec['va'] + off - sec['raw']
    raise Problem(f'{s!r}: not in a section')


def rip_refs(image: Image, target: int) -> list[int]:
    """Addresses of `lea r64, [rip+disp]` instructions that load target."""
    base, blob = text(image)
    out = []
    for m in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]', blob):
        rel = struct.unpack('<i', blob[m.start() + 3:m.start() + 7])[0]
        if base + m.start() + 7 + rel == target:
            out.append(base + m.start())
    return out


def routine_of(image: Image, rva: int) -> tuple[int, int]:
    import bisect
    i = bisect.bisect_right([r[0] for r in image.ranges], rva) - 1
    begin, end = image.ranges[i]
    if not begin <= rva < end:
        raise Problem(f'{rva:#x} is not in an unwind-described routine')
    root = image.root(begin)
    return root, image.extent(root)


def routine_record(image: Image, rva: int) -> dict:
    root, size = routine_of(image, rva)
    return dict(rva=hex(root), size=size, sha256=hashlib.sha256(image.read(root, size)).hexdigest())


def mem(op):
    return op.type == capstone.CS_OP_MEM


def derive(image: Image) -> dict:
    # 1. The command's execute.
    line = string_rva(image, LOG_LINE)
    refs = rip_refs(image, line)
    if len(refs) != 1:
        raise Problem(f'the command log line is referenced {len(refs)} times')
    execute, size = routine_of(image, refs[0])
    ins = disasm(image, execute, size)
    buildable_offset = type_slot = country_id_offset = registry = id_in_country = fallback = None
    for k, i in enumerate(ins):
        if i.mnemonic == 'call' and mem(i.operands[0]) and i.operands[0].mem.disp == 0x80 and k >= 2 and buildable_offset is None:
            # mov rcx, [rbx+X]; mov rax, [rcx]; call [rax+0x80]
            load = ins[k - 2]
            if load.mnemonic == 'mov' and mem(load.operands[1]):
                buildable_offset, type_slot = load.operands[1].mem.disp, i.operands[0].mem.disp
        if i.mnemonic == 'mov' and i.op_str.startswith('r9d, dword ptr [rbx + ') and country_id_offset is None and k >= 4:
            # the country lookup: mov rdx, [rip+registry]; ...; mov r9d, [rbx+X]; ...; cmp [r8+Y], r9d; ...; mov r8, [rip+fallback]
            prev = [p for p in ins[max(0, k - 4):k] if p.mnemonic == 'mov' and 'rip' in p.op_str and p.op_str.startswith('rdx,')]
            if not prev:
                continue
            country_id_offset = i.operands[1].mem.disp
            registry = prev[-1].address + prev[-1].size + prev[-1].operands[1].mem.disp
            for j in ins[k:k + 16]:
                if j.mnemonic == 'cmp' and j.op_str.endswith('r9d') and mem(j.operands[0]):
                    id_in_country = j.operands[0].mem.disp
                if j.mnemonic == 'mov' and j.op_str.startswith('r8, qword ptr [rip'):
                    fallback = j.address + j.size + j.operands[1].mem.disp
                    break
    calls_add = [i for i in ins if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]
    if None in (buildable_offset, type_slot, country_id_offset, registry, id_in_country, fallback) or not calls_add:
        raise Problem('the command execute does not hold the expected loads')
    queue_add = calls_add[-1].operands[0].imm

    # 1b. The construction items, from the queue add: the item registry (`mov r8, [rip+X]` before `cmp [rbx+8], edx`),
    # the buildable an item holds (`mov rcx, [rbx+0x18]` right after the payment call) and, in the payment routine, the
    # paying country's id the item keeps (`mov eax, [r13+0x20]; mov [r12+X], eax`).
    qsize = routine_of(image, queue_add)[1]
    qins = disasm(image, queue_add, qsize)
    item_registry = item_id_in_item = item_buildable = pay_routine = None
    for k, i in enumerate(qins):
        if i.mnemonic == 'mov' and i.op_str.startswith('r8, qword ptr [rip') and item_registry is None:
            for j in qins[k:k + 24]:
                if j.mnemonic == 'cmp' and j.op_str.endswith(', edx') and mem(j.operands[0]):
                    item_registry = i.address + i.size + i.operands[1].mem.disp
                    item_id_in_item = j.operands[0].mem.disp
                    break
        if item_registry is not None and pay_routine is None and i.mnemonic == 'call' and \
                i.operands[0].type == capstone.CS_OP_IMM and k + 1 < len(qins):
            nxt = qins[k + 1]
            if nxt.mnemonic == 'mov' and nxt.op_str.startswith('rcx, qword ptr [rbx + '):
                pay_routine, item_buildable = i.operands[0].imm, nxt.operands[1].mem.disp
    if None in (item_registry, item_id_in_item, item_buildable, pay_routine):
        raise Problem('the queue add does not hold the item registry and the item layout')
    # The queue add takes the buildable out of the slot r9 points at (`mov rax, [r14]; mov [r14], 0` with r14 = r9) and
    # deletes a leftover through its slot 0 unless it is the engine's null object (`cmp rcx, [rip+X]`).
    takes = any(a.mnemonic == 'mov' and a.op_str == 'r14, r9' for a in qins[:12]) and \
        any(a.mnemonic == 'mov' and a.op_str == 'rax, qword ptr [r14]' for a in qins) and \
        any(a.mnemonic == 'mov' and a.op_str == 'qword ptr [r14], r8' for a in qins)
    nulls = [a.address + a.size + a.operands[1].mem.disp for a in qins
             if a.mnemonic == 'cmp' and a.op_str.startswith('rcx, qword ptr [rip')]
    if not takes or len(set(nulls)) != 1:
        raise Problem('the queue add does not take the buildable from r9 the reviewed way')
    null_buildable = nulls[0]
    item_country = None
    pins = disasm(image, pay_routine, routine_of(image, pay_routine)[1])
    for k, i in enumerate(pins[:-1]):
        if i.mnemonic == 'mov' and i.op_str == 'eax, dword ptr [r13 + 0x20]':
            j = pins[k + 1]
            if j.mnemonic == 'mov' and j.op_str.endswith(', eax') and mem(j.operands[0]) and \
                    j.operands[0].mem.base == capstone.x86.X86_REG_R12:
                item_country = j.operands[0].mem.disp
    if item_country is None:
        raise Problem('the payment routine does not keep the paying country in the item')

    # 2. The military types' token ids.
    first = string_rva(image, b'buildable_ship')
    reg_refs = rip_refs(image, first)
    if not reg_refs:
        raise Problem('buildable_ship is not registered')
    registration, rsize = routine_of(image, reg_refs[0])
    tokens = {}
    for name in MILITARY + ('buildable_colony_ship',):
        s = string_rva(image, name.encode())
        at = [r for r in rip_refs(image, s) if registration <= r < registration + rsize]
        if len(at) != 1:
            raise Problem(f'{name}: {len(at)} registrations')
        nxt = disasm(image, at[0], 16)
        if len(nxt) < 2 or nxt[1].mnemonic != 'mov' or not nxt[1].op_str.startswith('edx, '):
            raise Problem(f'{name}: no token id after its registration')
        tokens[name] = nxt[1].operands[1].imm

    # The registry lookup the DLL repeats: count at +0x20, entries at +0x18, 16 bytes each with the object at +8.
    code = image.read(execute, size)
    for needle, what in ((b'\x3b\x42\x20', 'cmp eax, [rdx+0x20]'), (b'\x48\x8b\x42\x18', 'mov rax, [rdx+0x18]'),
                         (b'\x48\x03\xc9', 'add rcx, rcx'), (b'\x4c\x8b\x44\xc8\x08', 'mov r8, [rax+rcx*8+8]')):
        if needle not in code:
            raise Problem(f'the command execute lacks `{what}` of the registry lookup')

    # 3. Used naval capacity: the caller of the max-capacity routine that compares its own load with the result.
    navy = string_rva(image, b'NAVY_SIZE_MAX')
    candidates = {routine_of(image, r)[0] for r in rip_refs(image, navy)}
    if not candidates:
        raise Problem('NAVY_SIZE_MAX is not referenced')
    base, blob = text(image)
    used_offsets, used_sites, callees = set(), [], set()
    for m in re.finditer(rb'\x48\x8b\xb9(....)', blob, re.S):   # mov rdi, [rcx+disp32]
        at = base + m.start()
        window = disasm(image, at, 0x40)
        for j in window[:12]:
            if j.mnemonic == 'call' and j.operands[0].type == capstone.CS_OP_IMM and j.operands[0].imm in candidates:
                after = disasm(image, j.address + j.size, 0x20)
                if any(a.mnemonic == 'cmp' and a.op_str.startswith('rdi, ') for a in after[:4]):
                    used_offsets.add(struct.unpack('<i', m.group(1))[0])
                    used_sites.append(at)
                    callees.add(j.operands[0].imm)
                break
    if len(callees) != 1:
        raise Problem(f'the max-capacity routine: {len(callees)} candidates')
    max_cap = callees.pop()
    if len(used_offsets) != 1:
        raise Problem(f'used naval capacity: {sorted(used_offsets)} candidate offsets')
    used_offset = used_offsets.pop()

    # 4. The ship buildable's design path, from the routine its queue slot jumps to.
    ship_token = tokens['buildable_ship']
    pat = b'\xb8' + struct.pack('<I', ship_token) + b'\xc3'
    type_fn = [base + m.start() for m in re.finditer(re.escape(pat), blob)]
    if len(type_fn) != 1:
        raise Problem('buildable_ship: its type function is not unique')
    concrete = []
    needle = struct.pack('<Q', BASE + type_fn[0])
    for sec in image.sections:
        if sec['code']:
            continue
        data = image.data[sec['raw']:sec['raw'] + sec['raw_size']]
        for m in re.finditer(re.escape(needle), data):
            vt = sec['va'] + m.start() - type_slot
            slot30 = struct.unpack('<Q', image.read(vt + 0x30, 8))[0] - BASE
            code = disasm(image, slot30, 12)
            if len(code) >= 2 and code[0].mnemonic == 'add' and code[0].op_str.startswith('rcx, ') and code[1].mnemonic == 'jmp':
                concrete.append((vt, code[0].operands[1].imm, code[1].operands[0].imm))
    if len({(c[1], c[2]) for c in concrete}) != 1:
        raise Problem(f'buildable_ship: {len(concrete)} vtables with differing queue slots')
    _, embedded, hook_fn = concrete[0]
    hsize = routine_of(image, hook_fn)[1]
    hins = disasm(image, hook_fn, min(hsize, 0x200))
    design_slot = stage_index = stages = stage_count = stride = stage_size = None
    for k, i in enumerate(hins):
        if design_slot is None and i.mnemonic == "call" and mem(i.operands[0]) and k < 24:
            design_slot = i.operands[0].mem.disp
        if i.mnemonic == 'movsxd' and mem(i.operands[1]) and stage_index is None:
            stage_index = i.operands[1].mem.disp
        if i.mnemonic == 'cmp' and mem(i.operands[1]) and stage_index is not None and stage_count is None:
            stage_count = i.operands[1].mem.disp
        if i.mnemonic == 'imul' and len(i.operands) == 3 and stride is None:
            stride = i.operands[2].imm
        if i.mnemonic == 'add' and mem(i.operands[1]) and stride is not None and stages is None:
            stages = i.operands[1].mem.disp
        if i.mnemonic == 'mov' and stages is not None and stage_size is None and mem(i.operands[1]) and \
                i.operands[1].mem.base == i.operands[0].reg - 0 and False:
            pass
    # the stage's ship size: the first `mov r, [r12+disp]` after the stage pointer is kept
    for i in hins:
        if i.mnemonic == 'mov' and mem(i.operands[1]) and capstone.x86.X86_REG_R12 == i.operands[1].mem.base and \
                i.operands[1].mem.index == 0 and i.operands[0].type == capstone.CS_OP_REG and \
                i.operands[0].reg != capstone.x86.X86_REG_R12:
            stage_size = i.operands[1].mem.disp
            break
    if None in (design_slot, stage_index, stage_count, stride, stages, stage_size):
        raise Problem('the ship buildable queue hook does not hold the design path')

    # 5. A ship size's base naval capacity usage.
    stat = string_rva(image, b'SHIP_STAT_NAVAL_CAP')
    stat_refs = rip_refs(image, stat)
    if len(stat_refs) != 1:
        raise Problem('SHIP_STAT_NAVAL_CAP is referenced more than once')
    stat_fn, ssize = routine_of(image, stat_refs[0])
    sins = disasm(image, stat_fn, 0x80)
    size_usage = None
    for k, i in enumerate(sins):
        if i.mnemonic == 'lea' and mem(i.operands[1]) and k + 6 < len(sins) and \
                any(j.mnemonic == 'mov' and j.op_str.endswith(', 0x186a0') for j in sins[k:k + 8]):
            size_usage = i.operands[1].mem.disp
            break
    if size_usage is None:
        raise Problem('the naval capacity stat does not read the ship size usage')

    return dict(
        execute=routine_record(image, execute), queue_add=hex(queue_add), queue_add_routine=routine_record(image, queue_add),
        item_payment=routine_record(image, pay_routine), item_registry_rva=hex(item_registry),
        item_id_in_item=hex(item_id_in_item), item_buildable_offset=hex(item_buildable),
        item_country_offset=hex(item_country), null_buildable_rva=hex(null_buildable),
        buildable_offset=hex(buildable_offset),
        type_slot=hex(type_slot), country_id_offset=hex(country_id_offset), country_registry_rva=hex(registry),
        country_id_in_country=hex(id_in_country), fallback_country_rva=hex(fallback),
        tokens={k: hex(v) for k, v in tokens.items()}, used_naval_offset=hex(used_offset),
        used_naval_proof=routine_record(image, used_sites[0]), max_capacity=routine_record(image, max_cap),
        ship_vtables=[hex(c[0]) for c in concrete], ship_queue_hook=routine_record(image, hook_fn),
        embedded_offset=hex(embedded), design_slot=hex(design_slot), stage_index_offset=hex(stage_index),
        stages_offset=hex(stages), stage_count_offset=hex(stage_count), stage_stride=hex(stride),
        stage_size_offset=hex(stage_size), naval_stat=routine_record(image, stat_fn), size_usage_offset=hex(size_usage),
        registry_count_offset='0x20', registry_entries_offset='0x18', registry_entry_stride=16,
        registry_entry_object='0x8', fixed_point_one=100000)


def fixture(image: Image, section: dict, folder: Path) -> None:
    """The routines the test runs: the command execute, and each military type's type function."""
    data = bytearray(MAGIC)
    routines = [section['execute']]
    blobs = []
    for r in routines:
        rva, size = int(r['rva'], 16), r['size']
        code = image.read(rva, size)
        if hashlib.sha256(code).hexdigest() != r['sha256']:
            raise SystemExit('the execute routine differs from the reviewed one')
        blobs.append((rva, code))
    base, blob = text(image)
    for name, token in section['tokens'].items():
        pat = b'\xb8' + struct.pack('<I', int(token, 16)) + b'\xc3'
        hits = [base + m.start() for m in re.finditer(re.escape(pat), blob)]
        blobs.append((hits[0], image.read(hits[0], 6)))
    data += struct.pack('<I', len(blobs))
    for rva, code in blobs:
        data += struct.pack('<II', rva, len(code)) + code
    # What the test stubs: the execute's direct call targets, and the data globals it reads through rip.
    ex = int(section['execute']['rva'], 16)
    calls, globals_ = [], []
    for i in disasm(image, ex, section['execute']['size']):
        if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM:
            calls.append(i.operands[0].imm)
        for op in i.operands:
            if mem(op) and op.mem.base == capstone.x86.X86_REG_RIP and i.mnemonic != 'lea':
                globals_.append(i.address + i.size + op.mem.disp)
    calls, globals_ = sorted(set(calls)), sorted(set(globals_))
    data += struct.pack('<I', len(calls)) + b''.join(struct.pack('<I', c) for c in calls)
    data += struct.pack('<I', len(globals_)) + b''.join(struct.pack('<I', g) for g in globals_)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'fleet_ceiling.bin').write_bytes(bytes(data))
    record = dict(build_id=None, calls=[hex(c) for c in calls], globals=[hex(g) for g in globals_], executable_sha256=image.sha256, game_launched=False, fixture='fleet_ceiling.bin',
                  sha256=hashlib.sha256(data).hexdigest())
    (folder / 'fleet_ceiling_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Wrote fleet_ceiling.bin ({len(blobs)} routines); game was not launched')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--print', action='store_true', help='print the derived facts')
    args = parser.parse_args()
    raw = args.manifest.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    image = Image(Path(args.exe))
    if image.sha256 != manifest['executable']['sha256']:
        raise SystemExit('The manifest names another executable')
    if args.fixture:
        fixture(image, manifest['fleet_ceiling'], args.fixture)
        return 0
    try:
        section = derive(image)
    except Problem as e:
        print('MISMATCH:', e)
        return 1
    if args.print:
        print(json.dumps(section, indent=2))
    if args.write:
        manifest['fleet_ceiling'] = section
        nl = '\r\n' if '\r\n' in raw else '\n'
        args.manifest.write_bytes((json.dumps(manifest, indent=2) + '\n').replace('\n', nl).encode('utf-8'))
    elif manifest.get('fleet_ceiling') != section:
        print('MISMATCH: the manifest fleet_ceiling section differs from the instructions')
        return 1
    print(f"fleet_ceiling: execute {section['execute']['rva']}, used naval capacity at +{section['used_naval_offset']}, "
          f"ship size usage at +{section['size_usage_offset']}, {len(section['tokens'])} types")
    return 0


if __name__ == '__main__':
    sys.exit(main())
