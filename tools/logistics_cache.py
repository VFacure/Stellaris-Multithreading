"""Discovery report and test fixture for feature logistics_class_cache. Static only; the game is never launched.

    python tools/logistics_cache.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/logistics_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                    --output research/private/<id>

Fleet row 7 (research/Fleet Performance.md). Rules, checked on the executable:

- The kernel: task 114 of the manifest's fleet_trace table, the economy graph's parallel pass over fleets that fills
  each fleet's upkeep state.
- The class routine: the kernel's one direct call to a routine that loads the weekly AI layout's country registry.
  It returns one of four LOGISTIC_FLEET_UPKEEP_* define values through its out pointer. The call's return address is
  the site where the cache acts.
- Its fields, read from its instructions in order: the docked test (movement manager offset and its test routine, the
  dock state byte and value, the modifier container, modifier id and value routine, the docked define global); the
  location virtual (fleet offset, slot) and the system id it returns; the system registry, the system's full id and
  the null system; the system's owner id; the country registry (the weekly AI layout's), the country's full id and the
  null country; the fleet's owner id. After the docked test the answer depends only on the system's owner and the
  fleet's owner.
- The run driver: the kernel's invoke thunk sits in one job vtable; the routines that load that vtable are the run's
  launchers; their one common caller is the dispatcher; its one caller is the driver, which every run of the pass
  enters once, the serial path for small counts included. The driver's own serial path never reaches the site.

The fixture logistics_cache.bin holds the three hash-checked routines and their external references, from the
reviewed manifest only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records
from fleet_kernels import kernel_size
from ship_daily import body, disp, rip, routine_record, routine_size, text

ROUTINES = ('class_routine', 'kernel', 'driver')


def direct_calls(code):
    return [i for i in code if i.mnemonic == 'call' and i.op_str.startswith('0x')]


def loads_global(binary, rva, size, global_rva):
    for ins in body(binary, rva, size):
        if 'rip + ' in ins.op_str and ins.mnemonic == 'mov':
            try:
                if rip(ins) == global_rva:
                    return True
            except SystemExit:
                pass
    return False


def find_class_routine(binary, kernel, kernel_bytes, country_registry):
    hits = []
    for ins in direct_calls(body(binary, kernel, kernel_bytes)):
        target = int(ins.op_str, 16)
        span = binary.enclosing(target)
        if span and span[0] == target and loads_global(binary, target, routine_size(binary, target), country_registry):
            hits.append((target, ins.address + ins.size))
    if len(hits) != 1:
        raise SystemExit(f'kernel {kernel:#x}: expected one call to a routine that loads the country registry, found {hits}')
    return hits[0]


class Reader:
    """Walks the class routine's instructions in order; each step must match the next instruction it names."""

    def __init__(self, code):
        self.code, self.at = code, 0

    def next(self, predicate, what):
        for k in range(self.at, len(self.code)):
            if predicate(self.code[k]):
                self.at = k + 1
                return self.code[k]
        raise SystemExit(f'class routine: {what} not found where the rules expect it')

    def peek(self, offset=0):
        return self.code[self.at + offset]


def starts(prefix):
    return lambda i: text(i).startswith(prefix)


def class_fields(binary, rva, size, weekly):
    code = body(binary, rva, size)
    r = Reader(code)
    # The docked test.
    mm = r.next(starts('add rcx, '), 'movement manager offset')
    test = r.next(lambda i: i.mnemonic == 'call' and i.op_str.startswith('0x'), 'docked test call')
    state = r.next(starts('cmp byte ptr [rdi + '), 'dock state byte')
    container = r.next(starts('lea rcx, [rdi + '), 'modifier container')
    modifier_id = r.next(starts('mov r8d, '), 'modifier id')
    value = r.next(lambda i: i.mnemonic == 'call' and i.op_str.startswith('0x'), 'modifier value call')
    if text(r.peek()) != 'cmp qword ptr [rax], 0':
        raise SystemExit('class routine: the docked test does not compare the modifier value with zero')
    docked = r.next(starts('mov rax, qword ptr [rip + '), 'docked define')
    if text(r.peek()) != 'mov qword ptr [rbx], rax':
        raise SystemExit('class routine: the docked define is not stored through the out pointer')
    # The location virtual and the system id it returns.
    location = r.next(starts('mov rax, qword ptr [rdi + '), 'location object')
    lea = r.next(starts('lea rcx, [rdi + '), 'location this')
    slot = r.next(starts('call qword ptr [rax + '), 'location virtual')
    if disp(location) != disp(lea):
        raise SystemExit('class routine: the location virtual is not called on its own object')
    system_registry = r.next(starts('mov rdx, qword ptr [rip + '), 'system registry')
    system_id = r.next(starts('mov r8d, dword ptr [rax + '), 'system id')
    system_full = r.next(lambda i: i.mnemonic == 'cmp' and i.op_str.endswith(', r8d'), 'system full id check')
    null_system = r.next(starts('mov rax, qword ptr [rip + '), 'null system')
    # The system's owner, looked up in the country registry.
    country_registry = r.next(starts('mov rdx, qword ptr [rip + '), 'country registry')
    owner_id = r.next(starts('mov r8d, dword ptr [rax + '), "system's owner id")
    owner_full = r.next(lambda i: i.mnemonic == 'cmp' and i.op_str.endswith(', r8d'), 'country full id check')
    null_country = r.next(starts('mov rsi, qword ptr [rip + '), 'null country')
    # The owner's own test, then the fleet's owner, looked up the same way.
    r.next(starts('call qword ptr [rax + '), "the system owner's test")
    r.next(starts('mov rax, qword ptr [rip + '), 'the not-valid result')
    fleet_registry = r.next(starts('mov rax, qword ptr [rip + '), 'country registry, again')
    fleet_owner = r.next(starts('mov edx, dword ptr [rdi + '), "fleet's owner id")
    fleet_full = r.next(lambda i: i.mnemonic == 'cmp' and i.op_str.endswith(', edx'), 'country full id check, again')
    fleet_null = r.next(starts('mov rdi, qword ptr [rip + '), 'null country, again')
    if text(r.peek()) != 'cmp rsi, rdi':
        raise SystemExit("class routine: the two owners are not compared after their lookups")
    registries = {rip(country_registry), rip(fleet_registry)}
    if registries != {int(weekly['country_registry_global_rva'], 16)}:
        raise SystemExit("class routine: both owner lookups must use the weekly AI layout's country registry")
    if {disp(owner_full), disp(fleet_full)} != {int(weekly['country_id_offset'], 16)} or rip(null_country) != rip(fleet_null):
        raise SystemExit('class routine: the owner lookups disagree with the weekly AI country layout')
    # Every result is one of the four defines; the relation calls sit between the owner comparison and them.
    results = sorted({rip(i) for i in code if text(i).startswith('mov rax, qword ptr [rip + ') and
                      rip(i) not in (rip(null_system), rip(country_registry))})
    relations = [int(i.op_str, 16) for i in direct_calls(code)[2:]]
    if len(results) != 4 or len(relations) != 3:
        raise SystemExit(f'class routine: expected four results and three relation calls, found {results} {relations}')
    return dict(movement_offset=hex(int(mm.op_str.split(', ')[1], 16)), docked_test=hex(int(test.op_str, 16)),
                dock_state=hex(disp(state)), dock_state_value=int(state.op_str.split(', ')[1], 0),
                modifier_container=hex(disp(container)), modifier_id=hex(int(modifier_id.op_str.split(', ')[1], 16)),
                modifier_value=hex(int(value.op_str, 16)), docked_global=hex(rip(docked)),
                location_offset=hex(disp(location)), location_slot=hex(disp(slot)),
                system_registry_global=hex(rip(system_registry)), location_system_id=hex(disp(system_id)),
                system_id=hex(disp(system_full)), null_system_global=hex(rip(null_system)),
                system_owner_id=hex(disp(owner_id)), null_country_global=hex(rip(null_country)),
                fleet_owner_id=hex(disp(fleet_owner))), results, relations


def pointer_slots(binary, target):
    """RVAs in .rdata that hold the absolute address of `target`."""
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    needle = struct.pack('<Q', base + target)
    found = []
    for section in binary.pe.sections:
        if not section.Name.startswith(b'.rdata'):
            continue
        data = binary.data[section.PointerToRawData:section.PointerToRawData + section.SizeOfRawData]
        at = data.find(needle)
        while at >= 0:
            if at % 8 == 0:
                found.append(section.VirtualAddress + at)
            at = data.find(needle, at + 1)
    return found


def callers(binary, target, kind='branch_candidate'):
    out = set()
    for ref in binary.address_refs(target):
        if ref['kind'] == kind and ref['function']:
            ins = next(binary.cs.disasm(binary.read(int(ref['rva'], 16), 15), int(ref['rva'], 16)), None)
            if ins is not None and (kind != 'branch_candidate' or ins.mnemonic in ('call', 'jmp')):
                out.add(int(ref['function'][0], 16))
    return out


def find_driver(binary, kernel):
    # The invoke thunk: mov rcx, [rcx+8] ; jmp kernel, without unwind data of its own.
    thunks = []
    for ref in binary.address_refs(kernel):
        at = int(ref['rva'], 16)
        if ref['kind'] == 'branch_candidate' and ref['function'] is None and binary.read(at - 4, 5) == bytes.fromhex('488b4908e9'):
            thunks.append(at - 4)
    if len(thunks) != 1:
        raise SystemExit(f'kernel {kernel:#x}: expected one invoke thunk, found {[hex(t) for t in thunks]}')
    slots = pointer_slots(binary, thunks[0])
    if len(slots) != 1:
        raise SystemExit(f'invoke thunk {thunks[0]:#x}: expected one vtable slot, found {[hex(s) for s in slots]}')
    vtable = slots[0] - 0x10   # slot 2 of the job vtable (clone, clone, invoke, type, ...)
    launchers = callers(binary, vtable, 'rip_candidate')
    if len(launchers) != 2:
        raise SystemExit(f'job vtable {vtable:#x}: expected two launchers, found {[hex(l) for l in launchers]}')
    dispatchers = set.intersection(*(callers(binary, l) for l in launchers))
    if len(dispatchers) != 1:
        raise SystemExit(f'launchers {sorted(hex(l) for l in launchers)}: expected one common caller, found {dispatchers}')
    dispatcher = dispatchers.pop()
    drivers = callers(binary, dispatcher)
    if len(drivers) != 1:
        raise SystemExit(f'dispatcher {dispatcher:#x}: expected one caller, found {[hex(d) for d in drivers]}')
    return drivers.pop(), dict(invoke_thunk=hex(thunks[0]), job_vtable=hex(vtable),
                               launchers=sorted(hex(l) for l in launchers), dispatcher=hex(dispatcher))


def serial_path(binary, driver, driver_size, class_routine, dispatcher):
    """The driver's other call besides the dispatcher that leads to the class routine: its serial path, and the record
    routine that path calls, whose call to the class routine is a different site."""
    calls = [int(i.op_str, 16) for i in direct_calls(body(binary, driver, driver_size))]
    for target in calls:
        if target == dispatcher or not binary.enclosing(target) or binary.enclosing(target)[0] != target:
            continue
        for ins in direct_calls(body(binary, target, routine_size(binary, target))):
            inner = int(ins.op_str, 16)
            if not binary.enclosing(inner) or binary.enclosing(inner)[0] != inner:
                continue
            sites = [i.address + i.size for i in direct_calls(body(binary, inner, routine_size(binary, inner)))
                     if int(i.op_str, 16) == class_routine]
            if sites:
                return dict(serial_path=hex(target), record_routine=hex(inner), record_site=hex(sites[0]))
    raise SystemExit(f'driver {driver:#x}: its serial path does not reach the class routine')


def discover(binary, manifest):
    kernel = next(int(t['rva'], 16) for t in manifest['fleet_trace']['targets'] if t['id'] == 114)
    kernel_bytes = kernel_size(binary, kernel)
    weekly = manifest['weekly_ai']
    class_routine, site = find_class_routine(binary, kernel, kernel_bytes, int(weekly['country_registry_global_rva'], 16))
    class_size = routine_size(binary, class_routine)
    fields, results, relations = class_fields(binary, class_routine, class_size, weekly)
    driver, chain = find_driver(binary, kernel)
    driver_size = routine_size(binary, driver)
    serial = serial_path(binary, driver, driver_size, class_routine, int(chain['dispatcher'], 16))
    other_sites = sorted(hex(int(r['rva'], 16) + 5) for r in binary.address_refs(class_routine)
                         if r['kind'] == 'branch_candidate' and int(r['rva'], 16) + 5 != site)
    return dict(class_routine=routine_record(binary, class_routine, class_size),
                kernel=routine_record(binary, kernel, kernel_bytes),
                driver=routine_record(binary, driver, driver_size),
                site=hex(site), **fields,
                evidence=dict(**chain, **serial, results=[hex(r) for r in results], relations=[hex(r) for r in relations],
                              other_sites=other_sites))


def fixture(binary, manifest_path, output):
    """logistics_cache.bin: b'SMTLOG01'; per routine in ROUTINES order: rva, size, bytes, external count, then per
    external kind (0 call, 1 jump, 2 rip, 3 gs), offset, displacement offset, target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    section = manifest['logistics_class_cache']
    data = bytearray(b'SMTLOG01')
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
    (output / 'logistics_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='logistics_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'logistics_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote logistics_cache.bin; game was not launched')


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
    if 'logistics_class_cache' in manifest:
        reviewed = {k: v for k, v in manifest['logistics_class_cache'].items() if k not in ('evidence', 'note')}
        mine = {k: v for k, v in found.items() if k != 'evidence'}
        if reviewed != mine:
            diff = sorted(k for k in set(reviewed) | set(mine) if reviewed.get(k) != mine.get(k))
            raise SystemExit(f'the reviewed manifest differs from discovery in: {diff}')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  logistics_class_cache=found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'class routine {found["class_routine"]["rva"]} (site {found["site"]}), kernel {found["kernel"]["rva"]}, '
          f'driver {found["driver"]["rva"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
