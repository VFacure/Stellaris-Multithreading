"""Discovery report and test fixture for the AI build plan pair (features ai_build_plan_keep 2^62 and
ai_build_plan_skip 2^63). Static only; the game is never launched.

    python tools/ai_build_plan.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/ai_build_plan.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The first form finds every routine, run and field by the rules below and writes a report a reviewer copies into the
manifest's `ai_build_plan` section; the second checks the manifest against the instructions and writes
ai_build_plan.bin (each routine's bytes, for the test that runs them at their own RVAs).

Both fixes are adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`build_plan_keep` and `build_plan_skip_unaffordable`) and re-derived here on the executable.

CAIInteriorMinister::BuildAndUpgradeDistrictsAndBuildings (the walk; the AI's weekly update calls it) walks the build
plan that CAIEconomicStrategy::CreateBuildPlan makes in the AI's monthly update. The plan is an array of 16-byte items
{CBuildableBase*, weight} at strategy + PLAN (data +8, count +0x14), the strategy at minister + STRATEGY. For each item
the walk calls the item check (its colony usable, nothing queued there, affordable, ...); at the first failing item it
jumps to the end, where `mov rcx,[rsp+SLOT] ; call Clear` deletes every item left. An ordered item is moved out (its
slot set to null); after an ordered item whose kind does not let the walk go on, it also jumps to that end.

- ai_build_plan_keep. The walk's entry is hooked: before it runs, items whose colony is unusable or already builds
  something (the item check's own first two tests, made with the engine's routines) go to the end of the plan, in
  their order. The 10-byte `mov rcx,[rsp+SLOT] ; call Clear` is a mid-routine run whose handler, instead of deleting
  the rest, drops what the walk ordered (the null slots) and the null buildable, and keeps the rest for next week.
  CreateBuildPlan clears the plan first thing (`add rcx,PLAN ; call Clear`), so nothing outlives the AI's month.
- ai_build_plan_skip. The 6-byte `je end` taken when the item check fails is a mid-routine run with two
  continuations: the next instruction when the check passed, the loop's continue (which reloads the registers the
  check call clobbered) when it failed. The walk passes over the item and goes on.

For each run the tool proves it is whole instructions of the walk, touches no rsp (the run's one `call` is the Clear
the handler replaces), and that no branch of the walk lands strictly inside it.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import find_all, routine_of, text_section
from extract_test_kernels import externals


def routine_record(binary, rva):
    start, size = routine_of(binary, rva)
    if start != rva:
        raise SystemExit(f'{rva:#x} is not the start of its routine')
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


def hash_record(binary, rva):
    """A routine pinned by its hash only: the DLL calls it or checks it, so its external references are not needed."""
    start, size = routine_of(binary, rva)
    if start != rva:
        raise SystemExit(f'{rva:#x} is not the start of its routine')
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(binary.read(start, size)).hexdigest(), externals=[])


def one(text_rva, text, what, hexpattern, maskstring):
    pattern = bytes.fromhex(hexpattern.replace(' ', ''))
    mask = [c == 'x' for c in maskstring.replace(' ', '')]
    if len(mask) != len(pattern):
        raise SystemExit(f'{what}: pattern and mask lengths differ')
    hits = find_all(text_rva, text, pattern, mask)
    if len(hits) != 1:
        raise SystemExit(f'{what}: found {len(hits)} times (expected 1)')
    return hits[0]


def rel32(binary, at, end):
    return end + struct.unpack_from('<i', binary.read(at, 4))[0]


def prove_run(binary, routine, site, length, allowed_call=None):
    """The run [site, site+length) is whole instructions of `routine`, touches no rsp except one direct call of
    `allowed_call` (whose work the handler does), and no branch of the routine lands strictly inside it."""
    start, size = routine
    instructions = list(binary.cs.disasm(binary.read(start, size), start))
    if sum(i.size for i in instructions) != size:
        raise SystemExit(f'{start:#x}: the routine does not decode whole')
    starts = {i.address for i in instructions}
    if site not in starts or site + length not in starts | {start + size}:
        raise SystemExit(f'{site:#x}: the run does not start and end on instruction boundaries')
    for ins in instructions:
        if site <= ins.address < site + length:
            is_allowed = (ins.mnemonic == 'call' and allowed_call is not None and ins.operands[0].type == capstone.CS_OP_IMM
                          and ins.operands[0].imm == allowed_call)
            _, written = ins.regs_access()
            if not is_allowed and (capstone.x86.X86_REG_RSP in written or ins.mnemonic in ('push', 'pop', 'call', 'ret')):
                raise SystemExit(f'{ins.address:#x}: the run moves rsp')
        if (ins.mnemonic == 'call' or ins.mnemonic.startswith('j')) and ins.operands and \
                ins.operands[0].type == capstone.CS_OP_IMM:
            if site < ins.operands[0].imm < site + length:
                raise SystemExit(f'{ins.address:#x}: a branch lands inside the run at {ins.operands[0].imm:#x}')
    return instructions


def discover(binary):
    text_rva, text = text_section(binary)

    # Clear(array): movsxd rdi,[rcx+COUNT] ; mov rsi,rcx ; test rdi,rdi ; jle ; mov [rsp+30h],rbx ; xor ebx,ebx ; nop ;
    # mov rax,[rsi+DATA] ; mov rcx,[rbx+rax] ; cmp rcx,[rip+NULL] ; je ; test rcx,rcx ; je ; mov rax,[rcx] ;
    # mov edx,1 ; call [rax] ; add rbx,ITEM ; sub rdi,1 ; jne ; ... mov [rsi+COUNT],edi
    body = one(text_rva, text, 'the build plan Clear',
               '48637914 488bf1 4885ff 7e00 48895c2430 33db 0f1f00 488b4608 488b0c03 483b0d00000000 7400 4885c9 7400 '
               '488b01 ba01000000 ff10 4883c310 4883ef01 75d6 488b5c2430 897e14',
               'xxxx xxx xxx x? xxxxx xx xxx xxxx xxxx xxx???? x? xxx x? xxx xxxxx xx xxxx xxxx xx xxxxx xxx')
    clear = body - 10
    if binary.read(clear, 10) != bytes.fromhex('4889742410574883ec20'):
        raise SystemExit('the build plan Clear: the prologue is not where expected')
    count_offset, data_offset = binary.read(body + 3, 1)[0], binary.read(body + 25, 1)[0]
    null_buildable = rel32(binary, body + 33, body + 37)
    item_size = binary.read(body + 57, 1)[0]
    if (count_offset, data_offset, item_size) != (0x14, 8, 0x10):
        raise SystemExit('the build plan Clear: the array layout is not {data +8, count +0x14} of 16-byte items')

    # The walk: the one routine whose end is `mov rcx,[rsp+SLOT] ; call Clear ; add rsp,FRAME ; pop r15 ... pop rbp ;
    # ret`, reached when the item check fails.
    callers = [i for i in find_all(text_rva, text, b'\xe8\x00\x00\x00\x00', [True, False, False, False, False])
               if i + 5 + struct.unpack_from('<i', binary.read(i + 1, 4))[0] == clear]
    ends = [c for c in callers if binary.read(c - 5, 4) == bytes.fromhex('488b4c24') and
            binary.read(c + 5, 3) == bytes.fromhex('4881c4') and
            binary.read(c + 12, 13) == bytes.fromhex('415f415e415d415c5f5e5b5dc3')]
    if len(ends) != 1:
        raise SystemExit(f'the build plan walk: {len(ends)} routines end with the Clear call (expected 1)')
    call = ends[0]
    keep_site = call - 5
    slot = binary.read(keep_site + 4, 1)[0]
    walk_start, walk_size = routine_of(binary, keep_site)
    walk = (walk_start, walk_size)
    if binary.read(walk_start, 13) != bytes.fromhex('40555356574154415541564157') or \
            binary.read(walk_start + 13, 4) != bytes.fromhex('488dac24') or binary.read(walk_start + 21, 3) != bytes.fromhex('4881ec'):
        raise SystemExit('the build plan walk: its prologue is not the eight pushes, lea rbp and sub rsp')
    code = binary.read(walk_start, walk_size)

    # The minister is kept in r15: `mov r15,rcx`; the plan: mov rcx,[r15+STRATEGY] ; add rcx,PLAN ; mov [rsp+SLOT],rcx ;
    # xor r12d,r12d ; movsxd rax,[rcx+COUNT] ; mov [rbp+COUNTSLOT],rax.
    if binary.read(walk_start + 28, 3) != bytes.fromhex('4c8bf9'):
        raise SystemExit('the build plan walk: the minister is not kept in r15')
    plan_at = [i for i in range(len(code) - 30) if code[i:i + 3] == bytes.fromhex('498b4f') and code[i + 4:i + 7] == bytes.fromhex('4883c1')
               and code[i + 8:i + 12] == bytes.fromhex('48894c24') and code[i + 13:i + 23] == bytes.fromhex('4533e448634114488985')]
    if len(plan_at) != 1:
        raise SystemExit('the build plan walk: the plan is not read once where expected')
    p = plan_at[0]
    strategy, plan, slot2 = code[p + 3], code[p + 7], code[p + 12]
    count_slot = struct.unpack_from('<i', code, p + 23)[0]
    if slot2 != slot:
        raise SystemExit('the build plan walk: the Clear call does not reload the plan from the slot it was kept in')
    # The early-out reads the same strategy and the plan's count: mov rax,[r15+STRATEGY] ; cmp [rax+PLAN+COUNT],esi.
    guard = code.find(bytes.fromhex('498b47') + bytes([strategy]) + bytes.fromhex('397044'))
    if guard < 0 or code[guard + 6] != plan + count_offset:
        raise SystemExit("the build plan walk: its early-out does not read the plan's count")

    # The loop: mov r14,[rcx+DATA] ; add r14,r13 ; cmp qword [r14],0 ; je NEXT ; mov rdx,r14 ; lea rcx,[rbp+X] ;
    # call CHECK ; test al,al ; je END.
    loop = one(text_rva, text, 'the build plan walk loop',
               '4c8b71 08 4d03f5 49833e00 0f84 00000000 498bd6 488d4d 00 e8 00000000 84c0 0f84 00000000',
               'xxx x xxx xxxx xx ???? xxx xxx ? x ???? xx xx ????')
    if not walk_start <= loop < walk_start + walk_size:
        raise SystemExit('the build plan walk loop is not in the walk')
    check_routine = rel32(binary, loop + 25, loop + 29)
    skip_site = loop + 31
    if rel32(binary, skip_site + 2, skip_site + 6) != keep_site:
        raise SystemExit('the build plan walk: a failed item check does not go to the Clear')
    null_next = rel32(binary, loop + 13, loop + 17)
    # The continue: mov rcx,[rsp+SLOT] ; mov rdx,[rbp+COUNTSLOT] ; then NEXT: inc r12d ; ... add r13,ITEM ; cmp rax,rdx ;
    # jge END ; jmp LOOP. A null item jumps to NEXT with rcx and rdx still loaded.
    cont = null_next - 12
    if binary.read(cont, 5) != bytes.fromhex('488b4c24') + bytes([slot]) or binary.read(cont + 5, 3) != bytes.fromhex('488b95') or \
            struct.unpack_from('<i', binary.read(cont + 8, 4))[0] != count_slot:
        raise SystemExit('the build plan walk: the loop continue does not reload the plan and its count')
    tail = binary.read(null_next, 0x1d)
    if tail[:3] != bytes.fromhex('41ffc4') or tail[14:18] != bytes.fromhex('4983c5') + bytes([item_size]) or \
            tail[18:21] != bytes.fromhex('483bc2') or tail[21] != 0x7d or tail[23] != 0xe9 or \
            null_next + 0x1c + struct.unpack_from('<i', tail, 24)[0] != loop or \
            null_next + 23 + struct.unpack_from('<b', tail, 22)[0] != keep_site:
        raise SystemExit('the build plan walk: the loop does not step one item and go back, or end at the Clear')

    # The item check (CHECK(captures, item)): ResolveColony(item->buildable), the colony's usable test (a virtual of a
    # sub-object), then HasQueuedBuildingOrDistrictConstruction(colony); either failing fails the item.
    c = binary.read(check_routine, 0x60)
    at = c.find(bytes.fromhex('4c8bf24c8be1488b0ae8'))
    if at < 0 or c[at + 14:at + 17] != bytes.fromhex('4c8bf8') or c[at + 17:at + 20] != bytes.fromhex('488d48') or \
            c[at + 21:at + 27] != bytes.fromhex('4c8b0141ff50') or c[at + 28:at + 32] != bytes.fromhex('84c00f84') or \
            c[at + 36:at + 40] != bytes.fromhex('498bcfe8') or c[at + 44:at + 48] != bytes.fromhex('84c00f85'):
        raise SystemExit('the build plan item check: ResolveColony, the usable test and HasQueued are not where expected')
    base = check_routine + at
    resolve = rel32(binary, base + 10, base + 14)
    sub_object, sub_slot = c[at + 20], c[at + 27]
    has_queued = rel32(binary, base + 40, base + 44)
    fail1, fail2 = rel32(binary, base + 32, base + 36), rel32(binary, base + 48, base + 52)
    if fail1 != fail2:
        raise SystemExit('the build plan item check: its two tests fail to different places')
    # The walk calls the same ResolveColony on the item it orders.
    if not any(k == 'call' and t == resolve for k, _, t in externals(binary, code, walk_start)):
        raise SystemExit('the build plan walk does not call the ResolveColony of its item check')

    # CreateBuildPlan(strategy) clears the plan first: mov r12,rcx ; ... add rcx,PLAN ; call Clear. It is the one other
    # Clear caller that starts so, and the AI's monthly update calls it.
    makers = [c - 4 for c in callers if binary.read(c - 4, 4) == bytes.fromhex('4883c1') + bytes([plan])]
    makers = [m for m in makers if routine_of(binary, m)[0] != walk_start and m - routine_of(binary, m)[0] < 0x50]
    if len(makers) != 1:
        raise SystemExit(f'CreateBuildPlan: {len(makers)} routines clear the plan at their start (expected 1)')
    create_plan = routine_of(binary, makers[0])[0]

    prove_run(binary, walk, keep_site, 10, allowed_call=clear)
    prove_run(binary, walk, skip_site, 6)
    if binary.read(skip_site + 6, 3) != bytes.fromhex('498b0e'):
        raise SystemExit('the build plan walk: the passed check is not followed by the ordering path')
    return dict(walk=routine_record(binary, walk_start), clear=routine_record(binary, clear),
                check=hash_record(binary, check_routine), resolve_colony=hash_record(binary, resolve),
                has_queued=hash_record(binary, has_queued), create_plan=hash_record(binary, create_plan),
                keep=dict(site=hex(keep_site), original=binary.read(keep_site, 10).hex(), resume=hex(keep_site + 10)),
                skip=dict(site=hex(skip_site), original=binary.read(skip_site, 6).hex(), passed=hex(skip_site + 6),
                          failed=hex(cont)),
                strategy=hex(strategy), plan=hex(plan), array_data=hex(data_offset), array_count=hex(count_offset),
                item_size=hex(item_size), frame_slot=hex(slot), null_buildable=hex(null_buildable),
                colony_check_object=hex(sub_object), colony_check_slot=hex(sub_slot))


def strip_notes(value):
    if isinstance(value, dict):
        return {k: strip_notes(v) for k, v in value.items() if k != 'note'}
    if isinstance(value, list):
        return [strip_notes(v) for v in value]
    return value


FIXTURE_ROUTINES = ('walk', 'clear', 'check', 'resolve_colony', 'has_queued', 'create_plan')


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
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary)
    if manifest:
        if strip_notes(manifest.get('ai_build_plan')) != found:
            raise SystemExit('ai_build_plan: the manifest differs from the instructions')
        data = bytearray(b'SMTBPL01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
        for key in FIXTURE_ROUTINES:
            rva, size = int(found[key]['rva'], 16), found[key]['size']
            data += struct.pack('<II', rva, size) + binary.read(rva, size)
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / 'ai_build_plan.bin').write_bytes(bytes(data))
        (args.output / 'ai_build_plan_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='ai_build_plan.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(FIXTURE_ROUTINES)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote ai_build_plan.bin with {len(FIXTURE_ROUTINES)} routines; game was not launched')
        return
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest', **found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'build plan walk {found["walk"]["rva"]}: 2 runs proven; wrote {args.output}')


if __name__ == '__main__':
    main()
