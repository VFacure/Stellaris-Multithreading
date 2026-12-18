"""Discovery report and test fixture for the AI fixes built on mid-routine hooks (src/mid_hook.hpp): features
ai_colony_ships, ai_construction_ships and ai_boss_threat_floor. Static only; the game is never launched.

    python tools/ai_mid_fixes.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/ai_mid_fixes.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The first form finds every site and field by the rules below and writes a report to copy into the manifest's
`ai_mid_fixes` section; the second checks the manifest against the instructions and writes ai_mid_fixes.bin (each
routine's bytes, for tests that run them at their own RVAs).

The three fixes are adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`colonizer_idle_days`, `constructor_idle_days`, `boss_threat_floor`) and re-derived here on the executable:

- ai_colony_ships. CAIInteriorMinister::BuildColonizer walks the empire's colony fleets: for each one whose type byte is
  2 it adds its ship count to the colony-ship total (r12d) and, when no order of type 0x2d14 (colonize; 0x2d15 on
  4.6.2) is in its order list, to the idle total (r15d) with `mov eax,[rdi+SHIPS] ; add r15d,eax`. A ship for an
  order that never comes
  (no reachable target) stays idle for ever and stops every later colony ship. The 6-byte `mov` is the hook's run;
  the `add` after it is also reached from the "has an order" path with eax = 0, so it is not replaced.
- ai_construction_ships. BuildStation(minister, fleet, ...) asks two searches for a target, FindPlanetForStarbase and
  FindDepositHolderForOrbitalStation, which subtract CONSTRUCTION_SHIP_DISTANCE_PENALTY per jump; each loads the
  define with one 7-byte `mov r64,[rip+define]`, the two runs. BuildStation itself is hooked at its entry.
- ai_boss_threat_floor. CalcMilitaryPowerOfHostileFleet's boss branch writes the BOSS_MILITARY_POWER estimate
  (`mov [r14],rax ; jmp epilogue`, the 8-byte run); the fleet's cached military power is the field CFleet's power
  getter returns.

For every run the tool proves: it is whole instructions of the routine, none of them touches rsp, and no direct branch
of the routine lands strictly inside it.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import find_all, routine_of, text_section
from builds import defines_map
from extract_test_kernels import externals

# The defines map of the executable being read (tools/defines_map.py writes one per build); set in main.
ACTIVE_SHA = None


def define_name(address):
    rows = defines_map(ACTIVE_SHA)
    return {int(r['address'], 16): f'{r["category"]}::{r["name"]}' for r in rows}.get(address)


def routine_record(binary, rva):
    start, size = routine_of(binary, rva)
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


def hash_record(binary, rva):
    """A routine pinned by its hash only: one the decoder cannot walk whole (a switch with data among its code). The
    DLL only calls it, so its external references are not needed."""
    start, size = routine_of(binary, rva)
    if start != rva:
        raise SystemExit(f'{rva:#x} is not the start of its routine')
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(binary.read(start, size)).hexdigest(), externals=[])


def one(text_rva, text, what, hexpattern, maskstring=None):
    pattern = bytes.fromhex(hexpattern.replace(' ', ''))
    mask = None if maskstring is None else [c == 'x' for c in maskstring.replace(' ', '')]
    hits = find_all(text_rva, text, pattern, mask)
    if len(hits) != 1:
        raise SystemExit(f'{what}: found {len(hits)} times (expected 1)')
    return hits[0]


def prove_run(binary, site, length):
    """The run [site, site+length) is whole instructions, touches no rsp, and no branch of its routine lands inside."""
    start, size = routine_of(binary, site)
    instructions = list(binary.cs.disasm(binary.read(start, size), start))
    starts = {i.address for i in instructions}
    if site not in starts or site + length not in starts | {start + size}:
        raise SystemExit(f'{site:#x}: the run does not start and end on instruction boundaries')
    for ins in instructions:
        if site <= ins.address < site + length:
            regs_read, regs_written = ins.regs_access()
            if capstone.x86.X86_REG_RSP in regs_written or ins.mnemonic in ('push', 'pop', 'call', 'ret'):
                raise SystemExit(f'{ins.address:#x}: the run moves rsp')
        if (ins.mnemonic == 'call' or ins.mnemonic.startswith('j')) and ins.operands and \
                ins.operands[0].type == capstone.CS_OP_IMM:
            target = ins.operands[0].imm
            if site < target < site + length:
                raise SystemExit(f'{ins.address:#x}: a branch lands inside the run at {target:#x}')
    return start, size


def rip(binary, rva):
    ins = next(binary.cs.disasm(binary.read(rva, 16), rva))
    return ins, ins.address + ins.size + ins.disp


# The colonize order's type id per build: 0x2d14 on 4.6.0 and 4.6.1; 4.6.2 adds an order type below it, and every id
# from there on is one more (0x2d14 -> 0x2d15 at the same six compares, 0x2d18 -> 0x2d19 at the same seven).
COLONIZE_ORDERS = (0x2d14, 0x2d15)


def colony(binary, text_rva, text):
    # cmp byte [rdi+TYPE],2 ; jne ; add r12d,[rdi+SHIPS] ; mov rbx,[rdi+ORDERS] ; ... the order walk ...
    # mov eax,[rdi+SHIPS] ; add r15d,eax
    p = one(text_rva, text, 'BuildColonizer idle count',
            '80bf00000000 02 75 00 4403a7 00000000 488b9f 00000000 488b03 488bcb ff5038 84c0 74 00 6690'
            '817b18 00000000 0f84 00000000 488b5b08 488b03 488bcb ff5038 84c0 75 e2 8b87 00000000 4403f8',
            'xx????x x? xxx ???? xxx ???? xxx xxx xxx xx x? xx xxx ???? xx ???? xxxx xxx xxx xxx xx x x xx ???? xxx')
    ships = struct.unpack_from('<i', binary.read(p + 12, 4))[0]
    site = p + 68
    if struct.unpack_from('<i', binary.read(site + 2, 4))[0] != ships:
        raise SystemExit('ai_colony_ships: the idle count reads another field than the colony count')
    order_type = struct.unpack_from('<I', binary.read(p + 41, 4))[0]
    if order_type not in COLONIZE_ORDERS:
        raise SystemExit(f'ai_colony_ships: the walk looks for order type {order_type:#x}, not a reviewed colonize order')
    colonize_jump = p + 45 + 6 + struct.unpack_from('<i', binary.read(p + 47, 4))[0]
    # The "has a colonize order" path: mov eax,r13d (0 there) ; jmp to the add.
    tail = binary.read(colonize_jump, 8)
    if tail[:3] != bytes.fromhex('418bc5') or tail[3] != 0xe9 or \
            colonize_jump + 8 + struct.unpack_from('<i', tail, 4)[0] != site + 6:
        raise SystemExit('ai_colony_ships: the colonize-order path does not join at the add with eax = r13d')
    # The fleet id: the walk resolves rdi from the fleet registry and compares its full id at [rdi+ID].
    head = binary.read(p - 9, 9)
    if head[:3] != bytes.fromhex('44394f') or head[4:6] != b'\x74\x03':
        raise SystemExit('ai_colony_ships: the fleet lookup before the walk is not where expected')
    fleet_id = head[3]
    start, size = prove_run(binary, site, 6)
    return dict(routine=routine_record(binary, start), site=hex(site), original=binary.read(site, 6).hex(),
                ships_offset=hex(ships), fleet_id_offset=hex(fleet_id), colonize_order=hex(order_type),
                window=dict(begin=hex(p - 0x32), end=hex(site + 6 + 3 + 14 + 13)))


def construction(binary, text_rva, text):
    outpost = one(text_rva, text, 'FindPlanetForStarbase distance penalty',
                  '4863c8 4869d1a0860100 488b85 00000000 486300 4869c8a0860100 4c8b15 00000000 41bb33f304b5',
                  'xxx xxxxxxx xxx ???? xxx xxxxxxx xxx ???? xxxxxx') + 27
    station = one(text_rva, text, 'FindDepositHolderForOrbitalStation distance penalty',
                  '4863c8 4869d16079feff 4c8b05 00000000 b933f304b5', 'xxx xxxxxxx xxx ???? xxxxx') + 10
    _, define = rip(binary, outpost)
    _, define2 = rip(binary, station)
    if define != define2 or define_name(define) != 'NAI::CONSTRUCTION_SHIP_DISTANCE_PENALTY':
        raise SystemExit(f'ai_construction_ships: the loads read {define:#x} / {define2:#x} ({define_name(define)})')
    build = one(text_rva, text, 'BuildStation',
                '4c89442418 48894c2408 55 56 57 4154 4155 4156 4157 4881ec 00000000 488d6c24 00 48899d 00000000 410fb6f1 498bf8 4c8bea',
                'xxxxx xxxxx x x x xx xx xx xx xxx ???? xxxx ? xxx ???? xxxx xxx xxx')
    outpost_routine, _ = prove_run(binary, outpost, 7)
    station_routine, _ = prove_run(binary, station, 7)
    calls = [t for k, _, t in externals(binary, binary.read(build, routine_of(binary, build)[1]), build) if k == 'call']
    if outpost_routine not in calls or station_routine not in calls:
        raise SystemExit('ai_construction_ships: BuildStation does not call both searches')
    registers = {b'\x4c\x8b\x15': 'r10', b'\x4c\x8b\x05': 'r8'}
    return dict(build_station=routine_record(binary, build), define=hex(define),
                loads=[dict(routine=routine_record(binary, r), site=hex(s), original=binary.read(s, 7).hex(),
                            register=registers[binary.read(s, 3)])
                       for r, s in ((outpost_routine, outpost), (station_routine, station))])


def boss(binary, text_rva, text):
    p = one(text_rva, text, 'CalcMilitaryPowerOfHostileFleet boss branch',
            'f683 00000000 c0 74 5c 488b0d 00000000 49ba09e1d1c6116bf129',
            'xx ???? x x x xxx ???? xxxxxxxxxx')
    site = p + 0x5d
    raw = binary.read(site, 8)
    if raw[:4] != bytes.fromhex('498906e9'):
        raise SystemExit('ai_boss_threat_floor: the branch does not end with mov [r14],rax ; jmp')
    resume = site + 8 + struct.unpack_from('<i', raw, 4)[0]
    if binary.read(resume, 13) != bytes.fromhex('488b5c2440498bc6488b6c2450'):
        raise SystemExit('ai_boss_threat_floor: the jump does not reach the routine epilogue')
    _, define = rip(binary, p + 9)
    if define_name(define) != 'NAI::BOSS_MILITARY_POWER':
        raise SystemExit(f'ai_boss_threat_floor: the estimate reads {define:#x} ({define_name(define)})')
    getter = one(text_rva, text, "CFleet power getter's cached read",
                 '448b89 00000000 418bc1 d1e8 a801 7421 80b9 00000000 0a 7527 41c1e909 41f6c101 741d 488b81 00000000 488902 488bc2 c3',
                 'xxx ???? xxx xx xx xx xx ???? x xx xxxx xxxx xx xxx ???? xxx xxx x')
    cached = struct.unpack_from('<i', binary.read(getter + 0x26, 4))[0]
    flags = struct.unpack_from('<i', binary.read(p + 2, 4))[0]
    if cached <= 0 or cached % 8 or cached >= flags:
        raise SystemExit('ai_boss_threat_floor: the cached power field does not fit the fleet layout')
    start, _ = prove_run(binary, site, 8)
    # The getter is a leaf without unwind data: its extent is up to its last ret, followed by int3 padding.
    leaf = binary.read(getter, 0x4c)
    if leaf[0x4a] != 0xc3 or leaf[0x4b] != 0xcc:
        raise SystemExit("ai_boss_threat_floor: the power getter does not end where expected")
    getter_record = dict(rva=hex(getter), size=0x4b, sha256=hashlib.sha256(leaf[:0x4b]).hexdigest(),
                         externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, leaf[:0x4b], getter)])
    return dict(routine=routine_record(binary, start), getter=getter_record, site=hex(site),
                original=raw.hex(), resume=hex(resume), define=hex(define), cached_power_offset=hex(cached),
                boss_flags_offset=hex(flags), branch=hex(p))


def opportunist(binary, text_rva, text):
    """CCountryAI::IsReadyForWarWith's second pass. With the opportunist trait and a target at war, it adds to rdi half
    the power of one side of each of OUR wars (the side the target is on), which is nothing at peace, when war is
    planned. The run is the pass's first two instructions; the handler adds instead half the power of the target's
    enemies in each of THE TARGET's wars, us excepted, and continues at the join. rsi, r9, r10 and rbx already hold
    what the join reads; r11 (the target) is set as the run would."""
    p = one(text_rva, text, 'IsReadyForWarWith opportunist pass',
            '4c8b9d 00000000 4183bb 00000000 00 0f84 00000000 498b86 00000000 80b8 00000000 00 0f84 00000000 418b86 00000000 85c0 0f8e',
            'xxx ???? xxx ???? x xx ???? xxx ???? xx ???? x xx ???? xxx ???? xx xx')
    ins = list(binary.cs.disasm(binary.read(p, 0x200), p))
    by = {i.address: i for i in ins}
    disp = lambda i, n=0: i.operands[n].mem.disp
    i0, i1, i2, i3, i4, i5, i6 = ins[:7]
    target_slot, war_count = disp(i0, 1), disp(i1)
    join = i2.operands[0].imm
    personality, opportunist_flag = disp(i3, 1), disp(i4)
    if i5.operands[0].imm != join or disp(i6, 1) != war_count or ins[8].operands[0].imm != join:
        raise SystemExit('ai_opportunist: the pass leaves for different places')
    seq = [i for i in ins if i.address < join]
    text_of = [f'{i.mnemonic} {i.op_str}' for i in seq]
    def find(prefix):
        hits = [i for i in seq if f'{i.mnemonic} {i.op_str}'.startswith(prefix)]
        if not hits:
            raise SystemExit(f'ai_opportunist: no `{prefix}` in the pass')
        return hits
    country_id = disp(find('mov ecx, dword ptr [r11 + ')[0], 1)
    war_db_ins = find('mov rsi, qword ptr [rip + ')[0]
    war_db = war_db_ins.address + war_db_ins.size + war_db_ins.disp
    wars = disp(find('mov rax, qword ptr [r14 + ')[1], 1)
    if wars + 0xc != war_count:
        raise SystemExit('ai_opportunist: the war id array and its count do not agree')
    war_id = disp(find('cmp dword ptr [r11 + ')[1])
    attackers_count = disp(find('movsxd rax, dword ptr [r11 + ')[0], 1)
    attackers_data = disp(find('mov rax, qword ptr [r11 + ')[0], 1)
    member_id = find('add rax, ')[0].operands[1].imm
    stride = find('add rax, ')[1].operands[1].imm
    sides = [i.operands[1].imm for i in find('mov r15d, ')]
    k = next(n for n, t in enumerate(text_of) if t == 'shl rax, 0xf') - 1
    if not text_of[k].startswith('mov rax, qword ptr [rax + 0x'):
        raise SystemExit('ai_opportunist: the power read is not where expected')
    power = disp(seq[k], 1)
    null_war_ins = find('mov r10, qword ptr [rip + ')[0]
    null_war = null_war_ins.address + null_war_ins.size + null_war_ins.disp
    side_count = disp(find('mov eax, dword ptr [r11 + r15 + ')[0], 1)
    side_data = disp(find('mov rax, qword ptr [r11 + r15 + ')[0], 1)
    member_lookup_id = disp(find('mov r8d, dword ptr [r10 + rax + ')[0], 1)
    if sides != [0x80, 0x98] or attackers_count != sides[0] + side_count or attackers_data != sides[0] + side_data or \
            member_lookup_id != member_id or side_count != 0x14 or side_data != 8:
        raise SystemExit('ai_opportunist: the war sides do not agree')
    # The half-power rounding: shl rax,15 ; cqo ; movzx edx,dx ; add rax,rdx ; sar rax,16 ; add rdi,rax.
    if text_of[k + 1:k + 7] != ['shl rax, 0xf', 'cqo ', 'movzx edx, dx', 'add rax, rdx', 'sar rax, 0x10', 'add rdi, rax']:
        raise SystemExit('ai_opportunist: the pass does not add half the power to rdi')
    # The first pass, before this one, loads the country registry into r9, the null country into rbx and the null war
    # into r10; the member lookup of this pass reads r9.
    head = [i for i in binary.cs.disasm(binary.read(p - 0x157, 0x20), p - 0x157)][:4]
    if [f'{i.mnemonic} {i.op_str.split(",")[0]}' for i in head[1:4]] != ['mov r9', 'mov rbx', 'mov r10']:
        raise SystemExit('ai_opportunist: the first pass does not load the registries where expected')
    country_db = head[1].address + head[1].size + head[1].disp
    null_country = head[2].address + head[2].size + head[2].disp
    if head[3].address + head[3].size + head[3].disp != null_war:
        raise SystemExit('ai_opportunist: the two passes use different null wars')
    # The join reads rdi and rsi, then r9, rbx and r11 later; the pass's own end restores rsi and r11 first.
    restore = binary.read(join - 12, 12)
    if restore[:5] != bytes.fromhex('488b742468') or restore[5:8] != bytes.fromhex('4c8b9d') or \
            struct.unpack_from('<i', restore, 8)[0] != target_slot:
        raise SystemExit('ai_opportunist: the pass does not end by restoring rsi and the target before the join')
    start, _ = prove_run(binary, p, 15)
    return dict(routine=routine_record(binary, start), site=hex(p), original=binary.read(p, 15).hex(), join=hex(join),
                target_slot=hex(target_slot), war_count=hex(war_count), wars=hex(wars), personality=hex(personality),
                opportunist_flag=hex(opportunist_flag), country_id=hex(country_id), war_db=hex(war_db), war_id=hex(war_id),
                attackers=hex(sides[0]), defenders=hex(sides[1]), member_stride=hex(stride), member_id=hex(member_id),
                power=hex(power), country_db=hex(country_db), null_country=hex(null_country), null_war=hex(null_war))


def war_plan(binary, text_rva, text):
    """The war-plan check (stellaris-engine-fixes `war_plan_check`). CAIForeignMinister::CalcGoingToWarScoreAgainst
    (hooked at its entry) scores a war target for PrepareWar and for the weekly check that keeps a plan going; a
    positive score for a war the game's own rules forbid declaring becomes 0, judged by the declare-war diplomatic
    action's own IsPossible. CAIPrepareWarCommand::Execute toggles the AI's preparing bit; the run is that toggle, and
    when it clears the bit the handler also sets the AI's strategic-refresh bit, the one CAIUpdateStrategicWarData clears
    when it has rebuilt its targets."""
    score = one(text_rva, text, 'CalcGoingToWarScoreAgainst',
                '48895c2410 48894c2408 55 56 57 4154 4155 4156 4157 4881ec 00000000 4533f6 498bf1 41f680 00000000 01 498bd8 4c8bfa 4c8be1 74',
                'xxxxx xxxxx x x x xx xx xx xx xxx ???? xxx xxx xxx ???? x xxx xxx xxx x')
    lookup = score + 0x35
    raw = binary.read(lookup, 0x40)
    check_at = raw.find(bytes.fromhex('443947'))
    if raw[:3] != bytes.fromhex('488b15') or raw[12:15] != bytes.fromhex('458b40') or not 0x20 < check_at < 0x3c:
        raise SystemExit('ai_war_plan_check: the target lookup is not where expected')
    country_db = lookup + 7 + struct.unpack_from('<i', raw, 3)[0]
    relation_country, country_id = raw[15], raw[check_at + 3]
    # CreateEmptyAction(type): the declare-war case allocates 0x90 bytes, constructs the action with its type id and
    # stores its vtable; the declare_war script effect builds the same type with the same constructor.
    case = one(text_rva, text, 'CreateEmptyAction declare-war case',
               'b990000000 e8 00000000 488bf8 488945 00 ba 002d0000 488bc8 e8 00000000 488d05 00000000 488907 488d4f50 e8',
               'xxxxx x ???? xxx xxx ? x ?xxx xxx x ???? xxx ???? xxx xxxx x')
    action_type = struct.unpack_from('<I', binary.read(case + 18, 4))[0]
    constructor = case + 30 + struct.unpack_from('<i', binary.read(case + 26, 4))[0]
    vtable = case + 37 + struct.unpack_from('<i', binary.read(case + 33, 4))[0]
    factory, _ = routine_of(binary, case)
    effect = [r for r in binary.refs(r'^declare_war$') if r['function'] and int(r['function'][0], 16) > 0x1800000]
    if len(effect) != 1:
        raise SystemExit('ai_war_plan_check: the declare_war script effect was not found once')
    e_start, e_end = (int(v, 16) for v in effect[0]['function'])
    effect_code = binary.read(e_start, e_end - e_start)
    built = False
    for ins in binary.cs.disasm(effect_code, e_start):
        if ins.mnemonic == 'mov' and ins.op_str == f'edx, {action_type:#x}':
            following = list(binary.cs.disasm(binary.read(ins.address + ins.size, 16), ins.address + ins.size))[:3]
            built |= any(f.mnemonic == 'call' and f.operands[0].type == capstone.CS_OP_IMM and f.operands[0].imm == constructor
                         for f in following)
    if not built:
        raise SystemExit('ai_war_plan_check: the declare_war effect does not build the same action')
    head = list(binary.cs.disasm(binary.read(factory, 0x40), factory))
    if not any(i.mnemonic == 'cmp' and i.op_str.startswith('ecx, ') for i in head):
        raise SystemExit('ai_war_plan_check: the factory does not switch on its type argument')
    image_base = binary.pe.OPTIONAL_HEADER.ImageBase
    slot = lambda n: struct.unpack_from('<Q', binary.read(vtable + n, 8))[0] - image_base
    destroy, init, possible = slot(0), slot(0x38), slot(0x50)
    p_start, p_size = routine_of(binary, possible)
    code = binary.read(p_start, 0x100)
    rule = bytes.fromhex('4d8bce488b0d')
    hits = [i for i in range(len(code) - 21) if code[i:i + 6] == rule and code[i + 10] == 0xe8 and code[i + 15:i + 21] == bytes.fromhex('440fb6e084c0')]
    if p_start != possible or len(hits) != 1:
        raise SystemExit('ai_war_plan_check: the action vtable does not lead to the war rule')
    toggle = one(text_rva, text, "CAIPrepareWarCommand::Execute's preparation flag",
                 '0fb643 00 ba 0000 0000 488bbf 00000000 f7d8 3387 00000000 83e004 3187 00000000 488b05',
                 'xxx ? x ??xx xxx ???? xx xx ???? xxx xx ???? xxx')
    site = toggle + 18
    flags = struct.unpack_from('<i', binary.read(site + 2, 4))[0]
    if struct.unpack_from('<i', binary.read(site + 11, 4))[0] != flags:
        raise SystemExit('ai_war_plan_check: the toggle reads and writes different fields')
    clear = one(text_rva, text, "CAIUpdateStrategicWarData::Execute's refresh flag",
                '81a7 00000000 fffeffff 488b9f 00000000 4885db 74 00 e8 00000000 f6403801 74',
                'xx ???? xxxx xxx ???? xxx x ? x ???? xxxx x')
    if struct.unpack_from('<i', binary.read(clear + 2, 4))[0] != flags:
        raise SystemExit('ai_war_plan_check: the refresh bit lives in another field')
    # The flags the run leaves are dead: the next instructions up to a call neither read nor test them.
    for ins in binary.cs.disasm(binary.read(site + 15, 0x40), site + 15):
        if ins.mnemonic == 'call':
            break
        if ins.mnemonic not in ('mov', 'lea'):
            raise SystemExit(f'{ins.address:#x}: an instruction after the toggle could read its flags')
    start, _ = prove_run(binary, site, 15)
    return dict(score=routine_record(binary, score), relation_country=hex(relation_country), country_id=hex(country_id),
                country_db=hex(country_db), factory=hash_record(binary, factory), declare_war=hex(action_type),
                vtable=hex(vtable), destroy=routine_record(binary, destroy), init=routine_record(binary, init),
                possible=routine_record(binary, possible),
                refresh=dict(routine=routine_record(binary, start), site=hex(site), original=binary.read(site, 15).hex()),
                ai_flags=hex(flags), preparing='0x4', need_refresh='0x100')


def discover(binary):
    text_rva, text = text_section(binary)
    return dict(colony=colony(binary, text_rva, text), construction=construction(binary, text_rva, text),
                boss=boss(binary, text_rva, text), opportunist=opportunist(binary, text_rva, text),
                war_plan=war_plan(binary, text_rva, text))


def strip_notes(value):
    if isinstance(value, dict):
        return {k: strip_notes(v) for k, v in value.items() if k != 'note'}
    if isinstance(value, list):
        return [strip_notes(v) for v in value]
    return value


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path, help='reviewed manifest; check it and write the test fixture')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    expected = args.expected_sha256
    manifest = None
    if args.fixture:
        manifest = json.loads(args.fixture.read_text(encoding='utf-8'))
        expected = manifest['executable']['sha256']
    if not expected:
        parser.error('supply --expected-sha256 or --fixture')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
        global ACTIVE_SHA
        ACTIVE_SHA = binary.sha256
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary)
    if manifest:
        if strip_notes(manifest.get('ai_mid_fixes')) != found:
            raise SystemExit('ai_mid_fixes: the manifest differs from the instructions')
        routines = [found['colony']['routine'], found['construction']['build_station']] + \
                   [l['routine'] for l in found['construction']['loads']] + [found['boss']['routine'], found['boss']['getter'], found['opportunist']['routine']] + \
                   [found['war_plan'][k] for k in ('score', 'factory', 'destroy', 'init', 'possible')] + [found['war_plan']['refresh']['routine']]
        data = bytearray(b'SMTMID01' + struct.pack('<I', len(routines)))
        for record in routines:
            rva, size = int(record['rva'], 16), record['size']
            data += struct.pack('<II', rva, size) + binary.read(rva, size)
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / 'ai_mid_fixes.bin').write_bytes(bytes(data))
        (args.output / 'ai_mid_fixes_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='ai_mid_fixes.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(routines)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote ai_mid_fixes.bin with {len(routines)} routines; game was not launched')
        return
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest', **found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'5 fixes, 6 runs proven; wrote {args.output}')


if __name__ == '__main__':
    main()
