"""Discovery report and test fixture for feature galaxy_offscreen_skip. Static only; the game is never launched.

    python tools/galaxy_offscreen.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/galaxy_offscreen.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                     --output research/private/<id>

Every frame in the galaxy view, the map icon manager's update calls each system entry's prepare virtual for every
system it holds an entry for. The prepare builds the system's whole icon state (owner, intel, fleets, names) when the
entry is due: its refresh byte is set, or the system's id plus the GUI frame counter is a multiple of four. The entry's
second stage, its update virtual, applies that state to the icons on the same rule. Only afterwards does the manager
project each entry to the screen, and it tests only that the system lies in front of the camera, so systems far off
the screen are prepared and updated all the same.

Rules, checked on the executable:

- The state builder: the one routine that reads the define GALAXY_SHOW_STARNAME_ZOOM (its global, from the defines map).
- The prepare: the routine one direct call of the state builder sits in. It starts with the refresh byte test
  `cmp byte [rcx+F], 0`, then reads the GUI frame object `[[rip+G]+K]`, adds the frame counter byte `[obj+C]` to the
  system id byte `[rcx+I]`, tests `al, 3` and returns when it is not zero. Its pointer sits in one vtable, and the next
  slot of that vtable is the update.
- The update: the same refresh byte test on rsi, the same frame object and counter (`mov eax,[rsi+I] ; add rax,[rcx+C] ;
  test al,3 ; jne SKIP`), then it clears the refresh byte. The run replaced by the mid-routine hook is
  `add rax,[rcx+C] ; test al,3 ; jne SKIP`: whole instructions, no branch of the update lands inside it, it does not move
  rsp, and SKIP is the update's epilogue.
- The creator: the one routine that stores 1 into the refresh byte (an entry given to another system). The manager is
  the one routine that calls it, and the reviewed site is the manager's one `call [rax+P]`, P being the prepare's slot.
- The manager's own on-screen routine: the routine the manager calls for an entry whose `+0x8c` byte is set. In it,
  the camera comes from the view object `[rip+V]` through its virtual at `+E`, the camera's direction from a direct
  call D, its position from three floats at `+X`; the entry's world position is at `+W`, and the projection is a
  direct call J with the renderer `[rip+R]`. In J, the viewport is the int pair at `[[renderer+Q]+S]`.

The fixture galaxy_offscreen.bin holds the prepare, the update, the manager, the direction and the projection routines.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import rip_users, text_section
from builds import defines_map
from extract_test_kernels import externals
from fleet_kernels import kernel_size

IMAGE_BASE = 0x140000000
STARNAME_DEFINE = 'GALAXY_SHOW_STARNAME_ZOOM'
# The defines map of the executable being read (tools/defines_map.py writes one per build); set in main.
ACTIVE_SHA = None
RUN_LENGTH = 15


def decode(binary, begin, size):
    return list(binary.cs.disasm(binary.read(begin, size), begin))


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def mem(ins, k):
    return ins.operands[k].mem if len(ins.operands) > k and ins.operands[k].type == capstone.CS_OP_MEM else None


def direct_calls(ins):
    return [i for i in ins if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]


def routine_end(binary, rva):
    """The end of a routine decoded straight from its entry: the first `ret` past every forward branch seen so far
    (the prepare's unwind data is split into chunks, so the unwind table does not bound it)."""
    furthest = rva
    for ins in binary.cs.disasm(binary.read(rva, 0x400), rva):
        if (ins.mnemonic.startswith('j') or ins.mnemonic == 'call') and ins.operands[0].type == capstone.CS_OP_IMM:
            if ins.mnemonic != 'call' and rva < ins.operands[0].imm < rva + 0x400:
                furthest = max(furthest, ins.operands[0].imm)
        if ins.mnemonic == 'ret' and ins.address >= furthest:
            return ins.address + 1
    raise SystemExit(f'{rva:#x}: no closing ret within 1 KB')


def describe(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def define_global(name):
    entries = [d for d in defines_map(ACTIVE_SHA) if d['name'] == name]
    if len(entries) != 1:
        raise SystemExit(f'{name}: {len(entries)} entries in the defines map (expected 1)')
    return int(entries[0]['address'], 16)


def rip_readers(binary, text_rva, text, target):
    """Routines holding an instruction whose RIP-relative operand is `target`."""
    found = set()
    for at, _, _ in rip_users(binary, text_rva, text, target):
        span = binary.enclosing(at)
        if span:
            found.add(span[0])
    return found


def callers(binary, text_rva, text, target):
    """Addresses of the direct `call rel32` instructions to `target`."""
    import numpy as np
    raw = np.frombuffer(text, dtype=np.uint8)
    n = len(raw) - 5
    rel = (raw[1:n + 1].astype(np.int64) | raw[2:n + 2].astype(np.int64) << 8 | raw[3:n + 3].astype(np.int64) << 16 |
           raw[4:n + 4].astype(np.int64) << 24)
    rel = np.where(rel >= 2**31, rel - 2**32, rel)
    hits = np.nonzero((raw[:n] == 0xe8) & (text_rva + np.arange(n) + 5 + rel == target))[0]
    sites = []
    for k in hits:
        at = text_rva + int(k)
        span = binary.enclosing(at)
        if span and any(i.address == at for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])):
            sites.append(at)
    return sites


def stagger(ins, base_reg):
    """(refresh F, frame global G, frame object K, counter C, id I, index of the test) of the stagger prologue."""
    test = next(k for k, i in enumerate(ins) if i.mnemonic == 'cmp' and i.op_str.startswith(f'byte ptr [{base_reg} + ')
                and i.op_str.endswith('], 0'))
    refresh = mem(ins[test], 0).disp
    loads = [i for i in ins[test:test + 8] if i.mnemonic == 'mov' and rip_target(i)]
    if not loads:
        raise SystemExit('stagger: the frame object global is not loaded after the refresh test')
    frame_global = rip_target(loads[0])
    obj = next(i for i in ins[test:test + 8] if i.mnemonic == 'mov' and i.op_str.startswith(('rdx, qword ptr [rax + ',
                                                                                                'rcx, qword ptr [rax + ')))
    frame_object = mem(obj, 1).disp
    add = next(k for k in range(test, test + 10) if ins[k].mnemonic == 'add' and mem(ins[k], 1) is not None)
    counter = mem(ins[add], 1).disp
    idload = next(i for i in ins[test:add] if mem(i, 1) is not None and i.op_str.split(',')[1].strip().startswith(
        ('byte ptr', 'dword ptr')) and f'[{base_reg} + ' in i.op_str)
    system_id = mem(idload, 1).disp
    if ins[add + 1].mnemonic != 'test' or ins[add + 1].op_str != 'al, 3' or ins[add + 2].mnemonic != 'jne':
        raise SystemExit('stagger: `test al, 3 ; jne` does not follow the counter add')
    return refresh, frame_global, frame_object, counter, system_id, add


def find_prepare(binary, text_rva, text):
    starname = define_global(STARNAME_DEFINE)
    builders = rip_readers(binary, text_rva, text, starname)
    if len(builders) != 1:
        raise SystemExit(f'state builder: {len(builders)} routines read {STARNAME_DEFINE} (expected 1)')
    builder = builders.pop()
    sites = callers(binary, text_rva, text, builder)
    rdata = next(s for s in binary.pe.sections if s.Name.startswith(b'.rdata'))
    pointers = {}
    data = rdata.get_data()
    for k in range(0, len(data) - 7, 8):
        value = struct.unpack_from('<Q', data, k)[0] - IMAGE_BASE
        if text_rva <= value < text_rva + len(text):
            pointers.setdefault(value, []).append(rdata.VirtualAddress + k)
    found = []
    for site in sites:
        for prepare in range(site - 0x60, site):
            if prepare in pointers and prepare not in (f for f, _ in found):
                ins = decode(binary, prepare, routine_end(binary, prepare) - prepare)
                if ins[-1].mnemonic == 'ret' and any(i.address == site for i in ins):
                    found.append((prepare, site))
    if len(found) != 1:
        raise SystemExit(f'prepare: {len(found)} vtable routines hold a call of the state builder (expected 1)')
    prepare, site = found[0]
    slots = pointers[prepare]
    if len(slots) != 1:
        raise SystemExit(f'prepare: in {len(slots)} vtable slots (expected 1)')
    return builder, prepare, site, slots[0]


def main_discovery(binary):
    text_rva, text = text_section(binary)
    builder, prepare, builder_site, slot = find_prepare(binary, text_rva, text)
    prepare_end = routine_end(binary, prepare)
    pins = decode(binary, prepare, prepare_end - prepare)
    refresh, frame_global, frame_object, counter, system_id, add = stagger(pins, 'rcx')
    state_lea = next(i for i in pins if i.mnemonic == 'lea' and i.op_str.startswith('rdx, [rcx + '))
    if pins[add + 2].operands[0].imm != pins[-2].address and pins[add + 2].operands[0].imm != pins[-3].address:
        raise SystemExit('prepare: the stagger branch does not go to the epilogue')

    update = struct.unpack('<Q', binary.read(slot + 8, 8))[0] - IMAGE_BASE
    update_size = kernel_size(binary, update)
    uins = decode(binary, update, update_size)
    u_refresh, u_global, u_object, u_counter, u_id, u_add = stagger(uins, 'rsi')
    if (u_refresh, u_global, u_object, u_counter, u_id) != (refresh, frame_global, frame_object, counter, system_id):
        raise SystemExit('update: its stagger test reads other fields than the prepare')
    run = uins[u_add]
    jne = uins[u_add + 2]
    if run.address + RUN_LENGTH != jne.address + jne.size or run.op_str != f'rax, qword ptr [rcx + {hex(counter)}]':
        raise SystemExit('update: the run is not `add rax,[rcx+C] ; test al,3 ; jne` in 15 bytes')
    skip = jne.operands[0].imm
    due = jne.address + jne.size
    clear = uins[u_add + 3]
    if clear.mnemonic != 'mov' or clear.op_str != f'byte ptr [rsi + {hex(refresh)}], 0':
        raise SystemExit('update: the due path does not clear the refresh byte first')
    tail = [i for i in uins if i.address >= skip]
    if not tail or tail[-1].mnemonic != 'ret' or any(i.mnemonic in ('call', 'jmp') or i.mnemonic.startswith('j') for i in tail):
        raise SystemExit('update: the skip target is not the straight epilogue')
    inside = range(run.address + 1, run.address + RUN_LENGTH)
    for i in uins:
        if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands[0].type == capstone.CS_OP_IMM and \
                i.operands[0].imm in inside:
            raise SystemExit(f'update: {i.address:#x} branches into the run')

    creators = set()
    marker = f'byte ptr [rsi + {hex(refresh)}], 1'
    for begin, end in binary.functions:
        if not text_rva <= begin < text_rva + len(text):
            continue
        chunk = binary.read(begin, end - begin)
        if struct.pack('<I', refresh) not in chunk:
            continue
        if any(i.mnemonic == 'mov' and i.op_str == marker for i in binary.cs.disasm(chunk, begin)):
            creators.add(begin)
    if len(creators) != 1:
        raise SystemExit(f'creator: {len(creators)} routines set the refresh byte (expected 1)')
    creator = creators.pop()
    managers = {binary.enclosing(s)[0] for s in callers(binary, text_rva, text, creator)}
    if len(managers) != 1:
        raise SystemExit(f'manager: {len(managers)} routines call the creator (expected 1)')
    manager = managers.pop()
    manager_size = kernel_size(binary, manager)
    mins = decode(binary, manager, manager_size)
    # The entry's vtable is the one its constructor stores, with the prepare in slot 2 and the update in slot 3. Neither
    # routine has a direct caller: the engine reaches them only through that vtable, from the parallel-for bodies that
    # run every shown entry (`cmp byte [rcx+0x8c], 0 ; je ; mov rax,[rcx] ; call [rax+slot]`).
    vtable = slot - 0x10
    stores = [at for at, _, _ in rip_users(binary, text_rva, text, vtable)]
    if not stores or any(callers(binary, text_rva, text, r) for r in (prepare, update)):
        raise SystemExit('vtable: no constructor stores it, or the prepare or update has a direct caller')
    bodies = {}
    for offset in (0x10, 0x18):
        pattern = bytes.fromhex('80b98c0000000074')  # cmp byte ptr [rcx+0x8c], 0 ; je rel8
        hits = []
        start = 0
        while (k := text.find(pattern, start)) >= 0:
            start = k + 1
            tail = text[k + 9:k + 9 + 6]
            if tail[:3] == bytes.fromhex('488b01') and tail[3:6] == bytes([0xff, 0x50, offset]):  # mov rax,[rcx] ; call [rax+slot]
                hits.append(text_rva + k + 12)
        if not hits:
            raise SystemExit(f'vtable: no parallel body calls slot +{offset:#x} of a shown entry')
        bodies[hex(offset)] = [hex(h) for h in hits]

    flag_tests = [k for k, i in enumerate(mins) if i.mnemonic == 'cmp' and i.op_str == 'byte ptr [rcx + 0x8c], 0']
    if len(flag_tests) != 1:
        raise SystemExit('manager: the shown-byte test before the on-screen call is not unique')
    onscreen_call = next(i for i in mins[flag_tests[0]:] if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM)
    onscreen = onscreen_call.operands[0].imm
    oins = decode(binary, onscreen, kernel_size(binary, onscreen))
    vcalls = [k for k, i in enumerate(oins) if i.mnemonic == 'call' and i.op_str.startswith('qword ptr [rax + ')]
    view_loads = [rip_target(i) for k in vcalls for i in oins[k - 3:k]
                  if i.mnemonic == 'mov' and i.op_str.startswith('rcx, qword ptr [rip') and rip_target(i)]
    if len(view_loads) != len(vcalls):
        raise SystemExit('on-screen: a camera call does not load its view object from a global')
    if len(set(view_loads)) != 1:
        raise SystemExit('on-screen: the camera does not come from one view object global')
    view_global = view_loads[0]
    camera_slot = mem(oins[vcalls[0]], 0).disp
    direct = direct_calls(oins)
    direction, projection = direct[0].operands[0].imm, direct[1].operands[0].imm
    position = sorted(mem(i, 1).disp for i in oins if i.mnemonic == 'subss' and mem(i, 1) is not None
                      and mem(i, 1).base == x86.X86_REG_RBX)
    entry_position = sorted(mem(i, 1).disp for i in oins if i.mnemonic == 'movss' and mem(i, 1) is not None
                            and mem(i, 1).base == x86.X86_REG_RDI)[:3]
    renderer_load = next(oins[k] for k in range(len(oins)) if oins[k].mnemonic == 'mov' and oins[k].op_str.startswith('rbx, qword ptr [rip')
                         and k > vcalls[0])
    renderer_global = rip_target(renderer_load)
    pos_arg = next(i for i in oins if i.mnemonic == 'lea' and i.op_str.startswith('r8, [rdi + '))
    if position != [position[0], position[0] + 4, position[0] + 8] or entry_position != [mem(pos_arg, 1).disp + 4 * k for k in range(3)]:
        raise SystemExit('on-screen: the camera or entry position is not three consecutive floats')
    jins = decode(binary, projection, kernel_size(binary, projection))
    view = [mem(i, 1).disp for i in jins if i.mnemonic == 'mov' and i.op_str.startswith('rax, qword ptr [rbx + ')]
    size = [mem(i, 1).disp for i in jins if i.mnemonic in ('movd', 'mov') and mem(i, 1) is not None and mem(i, 1).base == x86.X86_REG_RAX
            and i.op_str.startswith(('xmm0', 'rcx'))]
    if len(set(view)) != 1 or len(set(size)) != 1:
        raise SystemExit('projection: the viewport is not one int pair behind one renderer field')

    return dict(
        prepare=describe(binary, prepare, prepare_end - prepare), update=describe(binary, update, update_size),
        onscreen=describe(binary, onscreen, kernel_size(binary, onscreen)),
        direction=describe(binary, direction, kernel_size(binary, direction)),
        projection=describe(binary, projection, kernel_size(binary, projection)),
        evidence=dict(state_builder=hex(builder), state_builder_site=hex(builder_site), vtable=hex(vtable),
                      vtable_stores=[hex(x) for x in stores], prepare_calls=bodies['0x10'], update_calls=bodies['0x18'],
                      creator=hex(creator), manager=hex(manager), state_offset=hex(mem(state_lea, 1).disp)),
        refresh_offset=hex(refresh), frame_global=hex(frame_global),
        frame_object_offset=hex(frame_object), frame_counter_offset=hex(counter), system_id_offset=hex(system_id),
        run=dict(site=hex(run.address), length=RUN_LENGTH, original=binary.read(run.address, RUN_LENGTH).hex()),
        due=hex(due), skip=hex(skip), view_global=hex(view_global), camera_slot=hex(camera_slot),
        camera_position_offset=hex(position[0]), entry_position_offset=hex(entry_position[0]), renderer_global=hex(renderer_global),
        viewport_object_offset=hex(view[0]), viewport_size_offset=hex(size[0]))


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('prepare', 'update', 'onscreen', 'direction', 'projection')


def fixture(binary, manifest_path, output):
    """galaxy_offscreen.bin: b'SMTGOS01'; the routine count; per routine (prepare, update, on-screen, direction,
    projection, in that order): rva, size, bytes, the external count, then per external its kind (0 call, 1 jump, 2 rip,
    3 gs), offset and target; then the data count and per block (16 bytes at each RIP target of the direction and the
    projection: their constants): rva, size, bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['galaxy_offscreen_skip']
    found = main_discovery(binary)
    for key in ('refresh_offset', 'frame_global', 'frame_object_offset', 'frame_counter_offset', 'system_id_offset', 'run', 'due',
                'skip', 'view_global', 'camera_slot', 'camera_position_offset', 'entry_position_offset', 'renderer_global',
                'viewport_object_offset', 'viewport_size_offset'):
        if reviewed[key] != found[key]:
            raise SystemExit(f'galaxy_offscreen_skip.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    data = bytearray(b'SMTGOS01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    constants = []
    for name in FIXTURE_ROUTINES:
        r = reviewed[name]
        if r != found[name]:
            raise SystemExit(f'galaxy_offscreen_skip.{name}: differs from the code')
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
            if name in ('direction', 'projection') and e['kind'] == 'rip':
                constants.append(int(e['target'], 16))
    data += struct.pack('<I', len(constants))
    for rva in constants:
        data += struct.pack('<QI', rva, 16) + binary.read(rva, 16)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'galaxy_offscreen.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='galaxy_offscreen.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'galaxy_offscreen_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote galaxy_offscreen.bin; game was not launched')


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
        global ACTIVE_SHA
        ACTIVE_SHA = binary.sha256
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  galaxy_offscreen_skip=main_discovery(binary))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    g = report['galaxy_offscreen_skip']
    print(f'prepare {g["prepare"]["rva"]}, update {g["update"]["rva"]} (run {g["run"]["site"]}), on-screen {g["onscreen"]["rva"]}; '
          f'wrote {args.output}')


if __name__ == '__main__':
    main()
