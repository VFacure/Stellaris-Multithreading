"""The resource table memo's engine facts, derived from the executable. Static only; the game is never started.

    python tools/resource_table_memo.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                        [--write --passes <upkeep pass rva>,<second pass rva>]
    python tools/resource_table_memo.py --exe <stellaris.exe> --manifest <manifest> --fixture <folder>

Without --write it checks the manifest's `resource_table_memo` section against the instructions and exits 1 on a
difference. --write derives the section from the two table passes (from the manifest when it has the section already)
and puts it there. --fixture writes resource_table_memo.bin: every routine the test runs, with its external references.

What the memo relies on, and where each fact comes from (4.6.0 addresses; research/Resource Table Memo.md):
- The two per-ship table passes: the upkeep pass `0x17ede00` (called per ship from `0x17ccb70`, economy task 113) and
  the second pass on the workers `0x1810540`. For each entry of the ship's economic table they evaluate the table's
  script (`0x1846ff0`) into a resource vector, then call the category's modifier step on it: `0x460060` (upkeep) and
  `0x45fd40` (the second pass), at return addresses `0x17ee683` and `0x1810dc3`. Their seventh argument, a scratch
  vector, is a local of the pass that nothing reads after the call; their eighth, the tooltip breakdown, is null.
- The steps and every routine they reach outside the script profiler: their callees `0x461c30`, `0x461e90`,
  `0x462530` (`0x460c00`, `0x460e60`, `0x461500` for the second step), `0x463e20`, and below them `0x463170`,
  `0x463ac0`, `0x463800`, the modifier lookup `0x2d3750` and the breakdown recorders `0x18457d0`, `0x18454f0`,
  `0x1845610` (which return at once with a null breakdown).
- Every routine is checked by its masked instruction shape against the reviewed one: equal shapes mean the same
  instructions with the same field offsets, so the layout below holds on every build this tool accepts. The globals the
  reviewed routines read are found at their reviewed instructions: the resource database, the modifier definitions, a
  lower bound the steps clamp to, the all-categories object (breakdown only) and the script profiler flag.
- The proof of exactness (from the reviewed instructions): with a null breakdown and the profiler flag clear, a step
  reads its category (fields fixed after the game's database loads), the resource database, the modifier definitions,
  the clamp, its multiplier (fifth argument), the input vector (sixth) and the ship's modifier list (fourth: ids at
  `+0x10`, count `+0x1c`, values in 16-byte slots at `+0x38`). It writes the input vector and the scratch vector. Its
  only other read is its third argument, the script scope, and only through a category rule's trigger, which runs only
  when that rule's modifier id is in the ship's list. This tool checks the reviewed facts below on every build.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

import capstone
from capstone import x86

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_map import Image  # noqa: E402

MAGIC = b'SMTRTM01'

# Each routine by its masked shape (sha256 of the instruction list with direct branch targets outside the routine and
# rip-relative operands masked), and its reviewed 4.6.0 address. Order is the fixture's.
ROUTINES = (
    ('upkeep_pass', 0x17ede00),
    ('second_pass', 0x1810540),
    ('upkeep_step', 0x460060),
    ('second_step', 0x45fd40),
    ('upkeep_rule_pass', 0x461c30),
    ('upkeep_parent_pass', 0x461e90),
    ('upkeep_add_pass', 0x462530),
    ('second_rule_pass', 0x460c00),
    ('second_parent_pass', 0x460e60),
    ('second_add_pass', 0x461500),
    ('apply', 0x463e20),
    ('category_lookup', 0x463170),
    ('rule_lookup', 0x463ac0),
    ('rule_id_lookup', 0x463800),
    ('modifier_lookup', 0x2d3750),
    ('record_value', 0x18457d0),
    ('record_add', 0x18454f0),
    ('record_parent', 0x1845610),
)
# The reviewed call sites' return addresses, as offsets inside their pass.
STEP_CALL_RETURN = {'upkeep_pass': 0x883, 'second_pass': 0x883}
# The pass's scratch vector descriptor: its offset from rbp and the instruction that hands it to the step.
SCRATCH_RBP = 0xc0
# The globals the DLL reads, named by the reviewed instruction that reads each (REVIEWED_GLOBALS).
GLOBALS = ('resource_db', 'modifier_definitions', 'clamp', 'all_categories', 'profiler_flag')
# Layout facts: the DLL's eligibility check reads these fields of the engine's objects. Each is an operand of the
# reviewed instructions (the shapes above): the upkeep step's rule routines read the rule list of kind 2 (`+0x140`), the
# second step's of kind 1 (`+0x128`); a rule's trigger runs only after its id (`+0x134`, or the per-resource pair at
# `+0x48`) is found in the ship's list.
LAYOUT = dict(
    category_parent=0xc8, rule_lists=0x110, rule_list_stride=0x18, rule_list_count=0xc, upkeep_kind=2, second_kind=1,
    rule_stride=0x138, rule_ids=0x48, rule_id=0x134, rule_trigger=0x58,
    list_ids=0x10, list_count=0x1c, list_values=0x38, list_value_stride=0x10,
    vector_count=0xc, resource_db_list=0x58, resource_index=0x8, valid_slot=0x8, no_modifier=0x25f,
    category_name=0x20,  # the category's name, an std::string the rule routines hand to the script profiler
)


class Problem(Exception):
    pass


MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
MD.detail = True


def instructions(image: Image, rva: int, size: int | None = None):
    size = image.extent(rva) if size is None else size
    return list(MD.disasm(image.read(rva, size), rva))


def rip_target(ins):
    for op in ins.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def shape(image: Image, rva: int):
    """The routine's masked instruction list, its external direct calls in order, and its rip targets in order."""
    size = image.extent(rva)
    lines, calls, rips = [], [], []
    for ins in instructions(image, rva, size):
        text = ins.op_str
        if ins.mnemonic == 'call' or ins.mnemonic.startswith('j'):
            op = ins.operands[0] if ins.operands else None
            if op is not None and op.type == x86.X86_OP_IMM:
                if rva <= op.imm < rva + size:
                    text = f'+{op.imm - rva:#x}'
                else:
                    text = 'EXT'
                    calls.append(op.imm)
        target = rip_target(ins)
        if target is not None:
            text = text.split('[rip')[0] + '[RIP]'
            rips.append((ins.address - rva, target))
        lines.append(f'{ins.mnemonic} {text}')
    digest = hashlib.sha256('\n'.join(lines).encode()).hexdigest()
    return digest, size, calls, rips


def routine_record(image: Image, rva: int) -> dict:
    size = image.extent(rva)
    return dict(rva=f'{rva:#x}', size=size, sha256=hashlib.sha256(image.read(rva, size)).hexdigest())


def derive(image: Image, passes: tuple[int, int]) -> dict:
    found = {'upkeep_pass': passes[0], 'second_pass': passes[1]}
    shapes = {}
    for name, rva in list(found.items()):
        shapes[name] = shape(image, rva)
    for caller, index, callee in REVIEWED_EDGES:
        if caller not in shapes:
            raise Problem(f'{caller} is not derived before {callee}')
        calls = shapes[caller][2]
        if index >= len(calls):
            raise Problem(f'{caller} has no external call {index}')
        target = calls[index]
        if callee in found and found[callee] != target:
            raise Problem(f'{callee} is reached at {found[callee]:#x} and {target:#x}')
        found[callee] = target
        shapes.setdefault(callee, shape(image, target))
    for name, _ in ROUTINES:
        if name not in found:
            raise Problem(f'{name} not reached')
        if shapes[name][0] not in (REVIEWED_SHAPES[name], *SECOND_REVIEWED_SHAPES.get(name, ())):
            raise Problem(f'{name} at {found[name]:#x}: the instructions differ from the reviewed ones')
    # The globals, at their reviewed instructions.
    globals_ = {}
    for gname, (routine, offset) in REVIEWED_GLOBALS.items():
        rips = dict(shapes[routine][3])
        if offset not in rips:
            raise Problem(f'{gname}: no rip operand at {routine}+{offset:#x}')
        globals_[gname] = rips[offset]
    # Every global any core routine reads is one of these, or a constant string of the profiler's names.
    for name, (_, _, _, rips) in shapes.items():
        if name.endswith('_pass') and name in ('upkeep_pass', 'second_pass'):
            continue
        for offset, target in rips:
            section = image.section_of(target)
            if target in globals_.values() or (section and section['name'] == '.rdata'):
                continue
            raise Problem(f'{name}+{offset:#x} reads a writable global {target:#x} the review does not name')
    # The step call sites: the return address, a null breakdown, and the scratch vector unread after the call.
    returns = {}
    for pass_name, step_name in (('upkeep_pass', 'upkeep_step'), ('second_pass', 'second_step')):
        base = found[pass_name]
        ret = base + STEP_CALL_RETURN[pass_name]
        listing = instructions(image, base)
        at = next((i for i, ins in enumerate(listing) if ins.address + ins.size == ret), None)
        if at is None or listing[at].mnemonic != 'call' or listing[at].operands[0].imm != found[step_name]:
            raise Problem(f'{pass_name}: the step call does not return at {ret:#x}')
        window = [f'{i.mnemonic} {i.op_str}' for i in listing[at - 12:at]]
        if not any(w.startswith('mov qword ptr [rsp + 0x38], r') for w in window):
            raise Problem(f'{pass_name}: the breakdown argument is not set before the step call')
        if f'lea rax, [rbp + {SCRATCH_RBP:#x}]' not in window:
            raise Problem(f'{pass_name}: the scratch vector is not the reviewed local')
        for ins in listing[at + 1:]:
            for op in ins.operands:
                if (op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RBP and
                        SCRATCH_RBP <= op.mem.disp < SCRATCH_RBP + 0x18):
                    raise Problem(f'{pass_name}: the scratch vector is used after the step call at {ins.address:#x}')
        returns[pass_name] = ret
    section = {name: routine_record(image, found[name]) for name, _ in ROUTINES}
    section['upkeep_return'] = f'{returns["upkeep_pass"]:#x}'
    section['second_return'] = f'{returns["second_pass"]:#x}'
    for gname in GLOBALS:
        section[gname] = f'{globals_[gname]:#x}'
    section['layout'] = {k: f'{v:#x}' for k, v in LAYOUT.items()}
    return section


def reviewed(image: Image) -> None:
    """Prints the frozen tables for the reviewed build (development aid: 4.6.0 only)."""
    found = {name: rva for name, rva in ROUTINES}
    by_rva = {rva: name for name, rva in found.items()}
    edges, shapes = [], {}
    for name, rva in found.items():
        shapes[name] = shape(image, rva)
    order = ['upkeep_pass', 'second_pass']
    seen = set(order)
    while order:
        caller = order.pop(0)
        for index, target in enumerate(shapes[caller][2]):
            callee = by_rva.get(target)
            if callee:
                edges.append((caller, index, callee))
                if callee not in seen:
                    seen.add(callee)
                    order.append(callee)
    print('REVIEWED_EDGES =', edges)
    print('REVIEWED_SHAPES =', {name: s[0] for name, s in shapes.items()})


# Frozen from the reviewed build (4.6.0) with reviewed(); see research/Resource Table Memo.md.
REVIEWED_EDGES = (
    ('upkeep_pass', 25, 'upkeep_step'),
    ('second_pass', 25, 'second_step'),
    ('upkeep_step', 0, 'upkeep_rule_pass'),
    ('upkeep_step', 1, 'upkeep_parent_pass'),
    ('upkeep_step', 2, 'upkeep_add_pass'),
    ('upkeep_step', 3, 'apply'),
    ('second_step', 0, 'second_rule_pass'),
    ('second_step', 1, 'second_parent_pass'),
    ('second_step', 2, 'second_add_pass'),
    ('second_step', 3, 'apply'),
    ('upkeep_rule_pass', 0, 'category_lookup'),
    ('upkeep_rule_pass', 1, 'rule_lookup'),
    ('upkeep_rule_pass', 2, 'record_value'),
    ('upkeep_parent_pass', 0, 'modifier_lookup'),
    ('upkeep_parent_pass', 1, 'record_parent'),
    ('upkeep_parent_pass', 2, 'record_parent'),
    ('upkeep_parent_pass', 3, 'rule_id_lookup'),
    ('upkeep_parent_pass', 4, 'record_parent'),
    ('upkeep_parent_pass', 5, 'record_parent'),
    ('upkeep_parent_pass', 6, 'record_parent'),
    ('upkeep_parent_pass', 7, 'record_parent'),
    ('upkeep_parent_pass', 19, 'modifier_lookup'),
    ('upkeep_parent_pass', 20, 'record_parent'),
    ('upkeep_parent_pass', 21, 'record_parent'),
    ('upkeep_add_pass', 0, 'modifier_lookup'),
    ('upkeep_add_pass', 1, 'record_add'),
    ('upkeep_add_pass', 2, 'record_add'),
    ('upkeep_add_pass', 3, 'rule_lookup'),
    ('upkeep_add_pass', 4, 'record_add'),
    ('upkeep_add_pass', 5, 'record_add'),
    ('upkeep_add_pass', 6, 'record_add'),
    ('upkeep_add_pass', 7, 'record_add'),
    ('upkeep_add_pass', 19, 'modifier_lookup'),
    ('upkeep_add_pass', 20, 'record_add'),
    ('upkeep_add_pass', 21, 'record_add'),
    ('second_rule_pass', 0, 'category_lookup'),
    ('second_rule_pass', 1, 'rule_lookup'),
    ('second_rule_pass', 2, 'record_value'),
    ('second_parent_pass', 0, 'modifier_lookup'),
    ('second_parent_pass', 1, 'record_parent'),
    ('second_parent_pass', 2, 'record_parent'),
    ('second_parent_pass', 3, 'rule_id_lookup'),
    ('second_parent_pass', 4, 'record_parent'),
    ('second_parent_pass', 5, 'record_parent'),
    ('second_parent_pass', 6, 'record_parent'),
    ('second_parent_pass', 7, 'record_parent'),
    ('second_parent_pass', 19, 'modifier_lookup'),
    ('second_parent_pass', 20, 'record_parent'),
    ('second_parent_pass', 21, 'record_parent'),
    ('second_add_pass', 0, 'modifier_lookup'),
    ('second_add_pass', 1, 'record_add'),
    ('second_add_pass', 2, 'record_add'),
    ('second_add_pass', 3, 'rule_lookup'),
    ('second_add_pass', 4, 'record_add'),
    ('second_add_pass', 5, 'record_add'),
    ('second_add_pass', 6, 'record_add'),
    ('second_add_pass', 7, 'record_add'),
    ('second_add_pass', 19, 'modifier_lookup'),
    ('second_add_pass', 20, 'record_add'),
    ('second_add_pass', 21, 'record_add'),
    ('category_lookup', 0, 'modifier_lookup'),
    ('category_lookup', 1, 'record_value'),
)
REVIEWED_SHAPES = {
    'upkeep_pass': '7997c2b6cd753fdb2547f8a4b03e0df364c56c3245b99a9cd62b1c388a915c0e',
    'second_pass': 'a3eaee1e7acabaeb893313e61723f7532e4bab4da2269e33fe629c1fb8c6700d',
    'upkeep_step': '15a52422ffa4035a7b4228f70168b86d26c219b78b811576c51060b2741dbbc5',
    'second_step': 'cf101122aeb5b19bb662df769cdbc755f8aa34604f5f1cf7c5990658ff49ec0a',
    'upkeep_rule_pass': '979cc642e194fe84d29458b9c7db525232e7a9bfcd3ff311f4c88f554ee5cbbb',
    'upkeep_parent_pass': '9c3c8ffdcef40bb631e655fffb5df1a4c39d009b0f64ad2be934ad47e5b35b16',
    'upkeep_add_pass': '8d659ab1fee84ba369566494fe2832b17bb8da6af411576117b4146d6fcd32f7',
    'second_rule_pass': 'e4279491d938c1bbe05acb21ecd0eb0f853b51fb538a7aa87dcb8f58defb5879',
    'second_parent_pass': 'e2f5ac29015911fb7f65d4d77f9dde448bf04b273ede84e3f08fa3ddb8560824',
    'second_add_pass': 'e1ed1309f5d9c261180eb9931f7a84dd6d79c07080a4e92409788a51e8c76f71',
    'apply': '37695a152e959ba57c229c720da3b588dcb82f18c25c7d9239e7b46d20af0785',
    'category_lookup': 'a3b854826d72827eb9f54c10209ffe92fc6000af2e2134018b005f258c23dfff',
    'rule_lookup': '451b69330c350d2539a42c5fb6ccfb06588097184e35ac173255aa2f37e941c5',
    'rule_id_lookup': 'acfe819a2ace5a23d147407a6baf7a0bc0301f06a0560b8031c2f0d1a01b35c3',
    'modifier_lookup': '5efef81dd4d0ad9a6ffcd80a2089fc58f77becb3d7e3b1722450359470f868ff',
    'record_value': '87bca63b328469d748ac2da8dd6556054df9c1f56198dba2e9d18f58bb768480',
    'record_add': 'fcb9b751052d24c5ece29b2c0831f300bd2ad99dc443edb3072c94bb3bac582b',
    'record_parent': 'd1432b4a576e0721332e200def606811811a57ae9338405bec9cd293269e28e4',
}
# Other reviewed shapes of a routine. 4.6.2's two passes differ in one instruction: the ship's scope getter, a virtual of
# the ship's +0x40 part called before the step, is slot 0x340 where 4.6.0 and 4.6.1 call 0x350 (the game objects' vtable
# lost two slots below it: every virtual call the reviewed routines make at slot 0x1c0 or above moved by -0x10). The
# step call, its arguments and every routine below it are unchanged.
SECOND_REVIEWED_SHAPES = {
    'upkeep_pass': ('03ad8b511a2948e114ab6ed6b0418df6bc54220a7dfbbe23f75083d6867ada39',),
    'second_pass': ('4bdbe161cac0d806841273b21fcefb0930a75bf8d140453ae3af6653405b91cf',),
}
REVIEWED_GLOBALS = {'resource_db': ('upkeep_step', 0xcb), 'modifier_definitions': ('modifier_lookup', 0x4e),
                    'clamp': ('upkeep_step', 0x2b0), 'all_categories': ('upkeep_parent_pass', 0x63),
                    'profiler_flag': ('rule_lookup', 0xcf)}


def fixture(image: Image, section: dict, folder: Path) -> None:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from extract_test_kernels import externals  # noqa: E402
    from binary_query import Binary  # noqa: E402

    binary = Binary(image.path, expected_sha256=image.sha256)
    data = bytearray(MAGIC) + struct.pack('<I', len(ROUTINES))
    for name, _ in ROUTINES:
        r = section[name]
        rva, size = int(r['rva'], 16), r['size']
        code = image.read(rva, size)
        if hashlib.sha256(code).hexdigest() != r['sha256']:
            raise SystemExit(f'{name}: the bytes differ from the manifest')
        found = externals(binary, code, rva)
        kinds = {'call': 0, 'jump': 1, 'rip': 2, 'gs': 3}
        data += struct.pack('<QII', rva, size, len(found)) + code
        for kind, offset, target in found:
            # The displacement is the instruction's last four bytes for every reference these routines make, except a
            # rip operand followed by an immediate; the test locates it from the target.
            ins = next(i for i in MD.disasm(code[offset:offset + 16], rva + offset))
            if kind in ('call', 'jump'):
                disp = offset + ins.size - 4
            else:
                imm = sum(op.size for op in ins.operands if op.type == x86.X86_OP_IMM)
                disp = offset + ins.size - 4 - imm
            data += struct.pack('<IIIQ', kinds[kind], offset, disp, target)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'resource_table_memo.bin').write_bytes(bytes(data))
    record = dict(executable_sha256=image.sha256, game_launched=False, fixture='resource_table_memo.bin',
                  sha256=hashlib.sha256(data).hexdigest())
    (folder / 'resource_table_memo_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                             newline='\n')
    print(f'Wrote resource_table_memo.bin ({len(ROUTINES)} routines); game was not launched')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--passes', help='upkeep pass and second pass RVAs, comma separated (with --write)')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--print', action='store_true')
    parser.add_argument('--reviewed', action='store_true', help=argparse.SUPPRESS)
    args = parser.parse_args()
    image = Image(Path(args.exe))
    if args.reviewed:
        reviewed(image)
        return 0
    raw = args.manifest.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if image.sha256 != manifest['executable']['sha256']:
        raise SystemExit('The manifest names another executable')
    if args.fixture:
        fixture(image, manifest['resource_table_memo'], args.fixture)
        return 0
    old = manifest.get('resource_table_memo')
    if args.passes:
        passes = tuple(int(x, 16) for x in args.passes.split(','))
    elif old:
        passes = (int(old['upkeep_pass']['rva'], 16), int(old['second_pass']['rva'], 16))
    else:
        raise SystemExit('No section yet: name the passes with --passes')
    try:
        section = derive(image, passes)
    except Problem as e:
        print('MISMATCH:', e)
        return 1
    if args.print:
        print(json.dumps(section, indent=2))
    if args.write:
        manifest['resource_table_memo'] = section
        nl = '\r\n' if '\r\n' in raw else '\n'
        args.manifest.write_bytes((json.dumps(manifest, indent=2) + '\n').replace('\n', nl).encode('utf-8'))
    elif old != section:
        print('MISMATCH: the manifest resource_table_memo section differs from the instructions')
        return 1
    print(f"resource_table_memo: steps {section['upkeep_step']['rva']} and {section['second_step']['rva']}, "
          f"called from {section['upkeep_return']} and {section['second_return']}; {len(ROUTINES)} routines match")
    return 0


if __name__ == '__main__':
    sys.exit(main())
