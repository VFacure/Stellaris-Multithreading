"""Discovery report for the fleet and ship worker kernels of one executable (feature fleet_trace). Static only.

    python tools/fleet_kernels.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/fleet_kernels.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                  --output research/private/<id>

The second form writes the private test fixture fleet_kernels.bin from the reviewed manifest (never from this
tool's own list): each kernel must match its reviewed hash and external references exactly.

Each kernel is located by its RTTI-named parallel-for callable (tools/map_parallel_tasks.py lists them) and is given
here by address. The tool decodes each one completely, measures it, hashes it, lists its external references in the
form the build manifest uses, and checks the two properties the fleet-trace observer relies on:

- one-argument ABI: rdx, r8 and r9 are written before they are read on the straight-line entry path;
- a hookable entry: the first instructions up to 5 bytes relocate (no RIP-relative operand or branch among them).

The report is evidence for review. It never approves an address: the tester copies entries into the manifest.
The empty-workset contract (claim one range, find nothing, return before any game state) is proven by
tests/fleet_trace_test.cpp on the extracted bytes, not here.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from builds import manifest_path
from extract_test_kernels import externals

# SFleetAuraUpdater (0xeae8b0) is not listed: its switch keeps a jump table inside the routine, so it does not decode
# as one block of code and the standalone harness cannot check it.
# (task id, name, kernel rva, abi, owning callable type). abi 'state': rcx is the work state itself;
# 'callable': rcx is the parallel-for callable and the state is the pointer at +8.
KERNELS_4_6_0 = [
    (101, 'ship_daily_self', 0x3a1a60, 'state', 'TFunctorWithRandomValues<CShip, DailyUpdateSelfDontReadOthers>'),
    (102, 'ship_daily_modifier_check', 0x3a1cb0, 'state', 'CGameState::DailyUpdate lambda_44 over CShip'),
    (103, 'ship_update_parallel', 0x39e490, 'callable', 'CShipUpdateParallelFunc'),
    (104, 'ship_monthly_self', 0x3a0170, 'state', 'TParalellForFunctor<CShip, MonthlyUpdateSelfDontReadOthers>'),
    (105, 'fleet_order_pathfinding', 0x3a17e0, 'state', 'TFunctorWithRandomValues<CFleet, DailyUpdateHandleOrderPathfinding>'),
    (106, 'ship_precalc_modifiers', 0x3a3fb0, 'state', 'CGameState::PostClearPreCalcModifiers lambda_6 over CShip'),
    (107, 'fleet_precalc_modifiers', 0x3a6a80, 'state', 'PostClearPreCalculateModifiers<CFleet> lambda_1'),
    (108, 'ship_move_update', 0xf5bd00, 'state', 'SShipMoveUpdateFunc'),
    (109, 'fleet_move_update', 0xf5b7e0, 'callable', 'CFleetMoveUpdateFunc'),
    (110, 'fleet_only_update', 0xf5bf80, 'state', 'CFleetOnlyUpdateOnlyChangeSelfPrivateFunc'),
    (111, 'ship_move_finalize', 0xf5ba40, 'state', 'SShipMoveFinalizeFunc'),
    (112, 'ship_aura_update', 0xeae670, 'state', 'SShipAuraUpdater'),
    (113, 'ship_upkeep', 0x1843c20, 'state', 'SCalcShipsUpkeepParallel'),
    (114, 'fleet_upkeep_state', 0x1843ec0, 'state', 'CEconomicUnitManager::CreateGraph lambda over CFleet'),
]
ARGUMENT_REGISTERS = {
    capstone.x86.X86_REG_RDX: 'rdx', capstone.x86.X86_REG_EDX: 'rdx', capstone.x86.X86_REG_DX: 'rdx',
    capstone.x86.X86_REG_DL: 'rdx', capstone.x86.X86_REG_DH: 'rdx',
    capstone.x86.X86_REG_R8: 'r8', capstone.x86.X86_REG_R8D: 'r8', capstone.x86.X86_REG_R8W: 'r8',
    capstone.x86.X86_REG_R8B: 'r8',
    capstone.x86.X86_REG_R9: 'r9', capstone.x86.X86_REG_R9D: 'r9', capstone.x86.X86_REG_R9W: 'r9',
    capstone.x86.X86_REG_R9B: 'r9',
}


def kernel_size(binary, rva, trim_tables=False):
    """The routine is the run of unwind-table entries that starts at rva and continues without a gap. With trim_tables,
    a run that does not decode whole is cut at the first switch table its instructions index (for tools that need
    every external reference of the code)."""
    spans = sorted(f for f in binary.functions if f[0] >= rva)
    if not spans or spans[0][0] != rva:
        raise SystemExit(f'{rva:#x}: no unwind entry starts here')
    end = spans[0][1]
    for start, stop in spans[1:]:
        if start != end:
            break
        end = stop
    size = end - rva
    if not trim_tables:
        return size
    # A routine that ends in switch tables: when the whole run does not decode as instructions, the routine is its code,
    # up to the first table its own instructions index (image-relative `[base + index*4 + table]`). A run whose table
    # bytes happen to decode is cut the same way when one of its own branches lands inside an instruction (4.6.2: a
    # routine whose next unwind entry follows its tables with no padding, so the run takes in the next routine too).
    # A run that decodes whole with every branch on an instruction is kept as it is, so earlier builds' sizes do not
    # change.
    listing = list(binary.cs.disasm(binary.read(rva, size), rva))
    decoded = sum(ins.size for ins in listing)
    starts = {ins.address for ins in listing}
    misaligned = any((ins.mnemonic == 'call' or ins.mnemonic.startswith('j')) and ins.operands and
                     ins.operands[0].type == capstone.CS_OP_IMM and rva <= ins.operands[0].imm < end and
                     ins.operands[0].imm not in starts for ins in listing)
    if decoded != size or misaligned:
        tables = sorted({t for t in switch_tables(binary, rva, size) if rva < t < end})
        if tables:
            size = tables[0] - rva
    return size


def switch_tables(binary, rva, size):
    """Image-relative table addresses that the routine's instructions index (non-RIP 32-bit displacements inside it)."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True
    for ins in md.disasm(binary.read(rva, size), rva):
        if ins.id == 0:
            continue
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base != capstone.x86.X86_REG_RIP and rva < op.mem.disp < rva + size:
                yield op.mem.disp


def argument_reads(binary, code, rva):
    """Argument registers read before any write on the straight-line path from the entry."""
    written, read = set(), set()
    for ins in binary.cs.disasm(code, rva):
        regs_read, regs_written = ins.regs_access()
        for reg in regs_read:
            name = ARGUMENT_REGISTERS.get(reg)
            if name and name not in written:
                read.add(name)
        for reg in regs_written:
            if reg in ARGUMENT_REGISTERS:
                written.add(ARGUMENT_REGISTERS[reg])
        if ins.mnemonic.startswith('j') or ins.mnemonic in ('ret', 'call'):
            break
    return sorted(read)


def hookable_prefix(binary, code, rva):
    """True when the instructions covering the first 5 bytes are plain moves/pushes MinHook can relocate."""
    covered = 0
    for ins in binary.cs.disasm(code, rva):
        if ins.mnemonic.startswith('j') or ins.mnemonic in ('call', 'ret') or any(
                op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP for op in ins.operands):
            return False
        covered += ins.size
        if covered >= 5:
            return True
    return False


def fixture(binary, manifest_path, output):
    """fleet_kernels.bin: b'SMTFLT01', count, then per kernel id, abi (0 state, 1 callable), size and its bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    if manifest['features']['fleet_trace']['state'] == 'disabled':
        raise SystemExit('fleet_trace is disabled for this build')
    targets = manifest['fleet_trace']['targets']
    data = bytearray(b'SMTFLT01' + struct.pack('<I', len(targets)))
    for target in targets:
        rva, size = int(target['rva'], 16), target['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != target['sha256']:
            raise SystemExit(f'{target["name"]}: bytes differ from the reviewed manifest')
        reviewed = [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in target['externals']]
        if externals(binary, code, rva) != reviewed:
            raise SystemExit(f'{target["name"]}: external references differ from the manifest')
        data += struct.pack('<III', target['id'], ('state', 'callable').index(target['abi']), size) + code
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_kernels.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_kernels.bin', sha256=hashlib.sha256(data).hexdigest(), kernels=len(targets))
    (output / 'fleet_kernels_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Wrote fleet_kernels.bin with {len(targets)} kernels; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path, help='reviewed manifest; write the test fixture instead of a report')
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
    targets, problems = [], []
    # The kernels of this executable: its reviewed manifest's list when one names it (a later build, whose addresses the
    # port translated), else the 4.6.0 list above. Everything else is re-derived from the code.
    kernels = KERNELS_4_6_0
    try:
        listed = json.loads(manifest_path(binary.sha256).read_text(encoding='utf-8'))['fleet_trace']['targets']
        kernels = [(t['id'], t['name'], int(t['rva'], 16), t['abi'], t['owner']) for t in listed]
    except (SystemExit, KeyError):
        pass
    for task, name, rva, abi, owner in kernels:
        size = kernel_size(binary, rva)
        code = binary.read(rva, size)
        found = externals(binary, code, rva)
        reads = argument_reads(binary, code, rva)
        if reads:
            problems.append(f'{name}: reads {reads} before writing them')
        if not hookable_prefix(binary, code, rva):
            problems.append(f'{name}: entry is not relocatable by MinHook')
        targets.append(dict(id=task, name=name, abi=abi, owner=owner, rva=hex(rva), size=size,
                            sha256=hashlib.sha256(code).hexdigest(),
                            externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in found]))
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  problems=problems, targets=targets)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'{len(targets)} kernels, {len(problems)} problems; wrote {args.output}')
    for problem in problems:
        print('PROBLEM', problem)


if __name__ == '__main__':
    main()
