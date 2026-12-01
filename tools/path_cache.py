"""Discovery report and test fixture for features path_day_cache and cursor_eta_throttle. Static only; the game is
never launched.

    python tools/path_cache.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/path_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                               --output research/private/<id>

B5 and C9 (research/Fleet Performance.md). Rules, checked on the executable:

- The ETA routine: the one routine that loads the string 'ETA %.1f days'.
- The context builder and the search: CalcCanMoveTo (the reviewed cursor_path_cache.can_move) calls one routine twice,
  the context builder, and right after the second of those calls the search.
- The path request: the ETA routine's one direct callee that calls both the context builder and the search. Its sites
  are every direct call to it; the one inside the ETA routine is the ETA site, the others are the fleet sites. After
  each call the caller does not read rax (the request returns nothing its callers use).
- Its fields, read from its instructions: the out path's waypoint count (the first store of zero through rcx); the
  waypoint vector inside the out path (rcx + 8 before the append) and its count (+0x14); the system id of a position
  (+0x20, read from both endpoints); the position's fields (+8 to +0x26, copied from the start position); the fleet's
  id (+0x30, read from the fifth argument); the validity slot of the fourth argument; the size of the search context
  (the stack distance from the context to the query that follows it).
- The waypoint append: the request's routine called twice with edx = the vector's count; it grows its buffer by
  0x30-byte waypoints. The context's owner: the builder's store of the owner country (+0x10).
- The table builder: the routine whose call is followed, at three or more sites, by `mov dword ptr [rip + flag], 2`
  for one flag (the galaxy-changed flag; research/Fleet Performance.md, row 6).
- The owner-change handler: a system's owner (the logistics layout's system_owner_id) is written by the owner update,
  which also sets the dirty bytes of both owners; its one caller reads the owner before and after it and, when they
  differ, calls the handler.

The fixture path_cache.bin holds the hash-checked routines and every site's routine, from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records
from logistics_cache import callers, direct_calls
from ship_daily import body, disp, rip, routine_record, routine_size, text
from path_keep import KEEP_ROUTINES, keep_discover

ETA_TEXT = b'ETA %.1f days\0'
ROUTINES = ('request', 'context', 'insert', 'builder', 'owner_changed')
ETA_MAX_AGE_MS = 250
MAX_WAYPOINTS = 256


def string_rva(binary, needle):
    found = []
    for section in binary.pe.sections:
        data = section.get_data()
        at = data.find(needle)
        while at >= 0:
            found.append(section.VirtualAddress + at)
            at = data.find(needle, at + 1)
    if len(found) != 1:
        raise SystemExit(f'{needle!r}: expected one copy, found {len(found)}')
    return found[0]


def eta_routine(binary):
    target = string_rva(binary, ETA_TEXT)
    owners = {int(r['function'][0], 16) for r in binary.address_refs(target) if r['kind'] == 'rip_candidate' and r['function']}
    if len(owners) != 1:
        raise SystemExit(f'ETA text: expected one routine, found {sorted(hex(o) for o in owners)}')
    return owners.pop()


def call_targets(binary, rva):
    return [int(i.op_str, 16) for i in direct_calls(body(binary, rva, routine_size(binary, rva)))]


def builds_on_stack(code, target):
    """Every call to `target` gets rcx = a stack slot (the routine fills an object the caller owns)."""
    sites = [k for k, i in enumerate(code) if i.mnemonic == 'call' and i.op_str == hex(target)]
    return all(any(text(code[j]).startswith(('lea rcx, [rsp + ', 'lea rcx, [rbp ')) for j in range(max(0, k - 3), k))
               for k in sites)


def context_and_search(binary, can_move):
    code = body(binary, can_move, routine_size(binary, can_move))
    calls = [int(i.op_str, 16) for i in direct_calls(code)]
    twice = [t for t in set(calls) if calls.count(t) == 2 and builds_on_stack(code, t)]
    if len(twice) != 1:
        raise SystemExit(f'CalcCanMoveTo {can_move:#x}: expected one routine called twice, found {[hex(t) for t in twice]}')
    context = twice[0]
    second = [k for k, t in enumerate(calls) if t == context][1]
    if second + 1 >= len(calls):
        raise SystemExit('CalcCanMoveTo: nothing follows the second context call')
    return context, calls[second + 1]


def find_request(binary, eta, context, search):
    hits = []
    for target in set(call_targets(binary, eta)):
        span = binary.enclosing(target)
        if not span or span[0] != target:
            continue
        inner = set(call_targets(binary, target))
        if context in inner and search in inner:
            hits.append(target)
    if len(hits) != 1:
        raise SystemExit(f'ETA routine {eta:#x}: expected one callee that builds a context and searches, found {hits}')
    return hits[0]


def reads_rax(ins):
    regs_read, regs_written = ins.regs_access()
    rax = {capstone.x86.X86_REG_RAX, capstone.x86.X86_REG_EAX, capstone.x86.X86_REG_AX, capstone.x86.X86_REG_AL,
           capstone.x86.X86_REG_AH}
    if ins.mnemonic in ('xor', 'sub') and len(ins.operands) == 2 and ins.op_str.split(', ')[0] == ins.op_str.split(', ')[1]:
        return False
    return bool(rax & set(regs_read))


def find_sites(binary, request, eta):
    sites = []
    for ref in binary.address_refs(request):
        at = int(ref['rva'], 16)
        if ref['kind'] != 'branch_candidate' or not ref['function']:
            continue
        ins = next(binary.cs.disasm(binary.read(at, 5), at), None)
        if ins is None or ins.mnemonic != 'call':
            continue
        span = binary.enclosing(at)
        # The return value is not read: the instructions after the call write rax before reading it, up to a branch.
        for nxt in binary.cs.disasm(binary.read(at + 5, 64), at + 5):
            if nxt.mnemonic == 'nop':
                continue
            if reads_rax(nxt):
                raise SystemExit(f'site {at:#x}: the caller reads rax after the request ({text(nxt)})')
            _, written = nxt.regs_access()
            if capstone.x86.X86_REG_RAX in written or capstone.x86.X86_REG_EAX in written or nxt.mnemonic.startswith('j') \
                    or nxt.mnemonic in ('call', 'ret'):
                break
        sites.append(dict(site=hex(at), routine=dict(rva=hex(span[0]), size=span[1] - span[0],
                                                     sha256=hashlib.sha256(binary.read(span[0], span[1] - span[0])).hexdigest()),
                          eta=span[0] == eta))
    sites.sort(key=lambda s: int(s['site'], 16))
    eta_sites = [s for s in sites if s.pop('eta')]
    if len(eta_sites) != 1:
        raise SystemExit(f'request {request:#x}: expected one site in the ETA routine, found {len(eta_sites)}')
    return [s for s in sites if s not in eta_sites], eta_sites


IDLER_SELECTION = ('+ 0xb10]', '+ 0xb1c]')   # the in-game idler's selection list and count (the ETA routine reads them)


def rip_targets(code):
    out = set()
    for i in code:
        for op in i.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                out.add(i.address + i.size + op.mem.disp)
    return out


def walks_selection(binary, rva, idler):
    """The routine loads the in-game idler and reads its selection list and count."""
    code = body(binary, rva, routine_size(binary, rva))
    t = ' '.join(text(i) for i in code)
    return idler in rip_targets(code) and all(x in t for x in IDLER_SELECTION)


def find_route_sites(binary, sites, eta):
    """route_line_throttle: the fleet sites whose routine is called by a routine that walks the idler's selection,
    directly or through one routine between. The idler global is the one the ETA routine reads its selection from."""
    code = body(binary, eta, routine_size(binary, eta))
    # The idler: the global loaded into a register that the next instructions read the selection count through.
    idlers = set()
    for k, i in enumerate(code):
        if i.mnemonic == 'mov' and text(i).startswith(('mov rax, qword ptr [rip + ', 'mov rcx, qword ptr [rip + ', 'mov rdx, qword ptr [rip + ')):
            reg = i.op_str.split(',')[0]
            if any(text(j).endswith(f'[{reg} + 0xb1c], r14d') or f'[{reg} + 0xb1c]' in text(j) for j in code[k + 1:k + 7]):
                idlers.add(rip(i))
    idler = idlers.pop() if len(idlers) == 1 else None
    if idler is None:
        raise SystemExit('ETA routine: the idler global with the selection not found')
    route, walkers = [], set()
    for s in sites:
        r = int(s['routine']['rva'], 16)
        found = set()
        for up in callers(binary, r):
            if walks_selection(binary, up, idler):
                found.add(up)
            for up2 in callers(binary, up):
                if walks_selection(binary, up2, idler):
                    found.add(up2)
        if found:
            route.append(s)
            walkers |= found
    if len(route) != 2 or len(walkers) != 1:
        raise SystemExit(f'route sites: expected two fleet sites under one selection walk, found {[s["site"] for s in route]}')
    return route, dict(idler=hex(idler), selection_walk=hex(walkers.pop()))


def request_fields(binary, request, context, insert_hint=None):
    code = body(binary, request, routine_size(binary, request))
    t = [text(i) for i in code]

    def first(pred, what):
        for i in code:
            if pred(i):
                return i
        raise SystemExit(f'request: {what} not found')

    count = first(lambda i: text(i).startswith('mov dword ptr [rcx + ') and text(i).endswith('], 0'), 'the out count reset')
    start = first(lambda i: text(i).startswith('mov r14d, dword ptr [rdx + '), 'the start system id')
    goal = first(lambda i: text(i).startswith('mov esi, dword ptr [r8 + '), 'the goal system id')
    if disp(start) != disp(goal):
        raise SystemExit('request: the two endpoints keep their system id at different offsets')
    # The start position copied field by field: movups [r15+8] ... movzx [r15+0x25].
    first_field = first(lambda i: text(i).startswith('movups xmm6, xmmword ptr [r15 + '), 'the position copy')
    last_field = first(lambda i: text(i).startswith('movzx eax, byte ptr [r15 + '), 'the position copy end')
    position_begin, position_end = disp(first_field), disp(last_field) + 1
    fleet_id = first(lambda i: text(i).startswith('mov eax, dword ptr [rax + ') and i.address > last_field.address,
                     "the fleet's id")
    valid = next((code[k + 2] for k in range(len(code) - 2) if t[k] == 'mov rax, qword ptr [r12]' and
                  t[k + 1] == 'mov rcx, r12' and t[k + 2].startswith('call qword ptr [rax + ')), None)
    if valid is None:
        raise SystemExit("request: the fourth argument's validity call not found")
    # The context and the query on the stack: lea rcx, [rsp + C] before the context call; lea rdx, [rsp + Q] before the search.
    calls = [k for k, i in enumerate(code) if i.mnemonic == 'call' and i.op_str.startswith('0x')]
    ctx_call = next(k for k in calls if int(code[k].op_str, 16) == context)
    ctx_lea = next(code[k] for k in range(ctx_call - 1, 0, -1) if t[k].startswith('lea rcx, [rsp + '))
    query_lea = next(code[k] for k in range(ctx_call, len(code)) if t[k].startswith('lea rdx, [rsp + '))
    context_size = disp(query_lea) - disp(ctx_lea)
    # The append: a routine called twice, each time with edx = [rcx + 0x14] just before, rcx = out + 8.
    appends = [int(code[k].op_str, 16) for k in calls if t[k - 1].startswith('mov edx, dword ptr [rcx + ')]
    if len(appends) != 2 or appends[0] != appends[1]:
        raise SystemExit(f'request: expected two appends of one routine, found {[hex(a) for a in appends]}')
    vector_count = disp(next(code[k - 1] for k in calls if t[k - 1].startswith('mov edx, dword ptr [rcx + ')))
    # rcx = out + 8, taken in the two dozen instructions before the first append (out reloaded from its home slot).
    first_append = next(k for k in calls if t[k - 1].startswith('mov edx, dword ptr [rcx + '))
    adds = [code[k] for k in range(first_append - 24, first_append) if re.fullmatch(r'add rcx, (0x[0-9a-f]+|\d+)', t[k])]
    if len(adds) != 1:
        raise SystemExit('request: the waypoint vector offset is not taken before the append')
    vector_offset = int(adds[0].op_str.split(', ')[1], 0)
    if vector_offset + vector_count != disp(count):
        raise SystemExit('request: the vector count does not sit at the out count')
    return dict(out_count_offset=hex(disp(count)), vector_offset=hex(vector_offset), vector_count_offset=hex(vector_count),
                position_offset=hex(position_begin), position_size=hex(position_end - position_begin),
                system_id_offset=hex(disp(start)), fleet_id_offset=hex(disp(fleet_id)), valid_slot=hex(disp(valid)),
                context_size=hex(context_size)), appends[0]


def insert_fields(binary, insert):
    code = body(binary, insert, routine_size(binary, insert))
    t = [text(i) for i in code]
    if 'mov eax, 0x30' not in t:
        raise SystemExit(f'append {insert:#x}: it does not grow by 0x30-byte waypoints')
    data = next(i for i in code if text(i).startswith('mov rdx, qword ptr [rbp + '))
    capacity = next(i for i in code if text(i).startswith('mov ecx, dword ptr [rcx + '))
    return dict(waypoint_size='0x30', vector_data_offset=hex(disp(data)), vector_capacity_offset=hex(disp(capacity)))


def context_owner(binary, context, weekly):
    code = body(binary, context, routine_size(binary, context))
    registry = int(weekly['country_registry_global_rva'], 16)
    seen = False
    for i in code:
        if 'rip + ' in i.op_str and i.mnemonic == 'mov':
            try:
                seen |= rip(i) == registry
            except SystemExit:
                pass
        if seen and text(i).startswith('mov qword ptr [rbx + ') and text(i).endswith(', rax'):
            return hex(disp(i))
    raise SystemExit(f'context {context:#x}: the owner store after the country lookup not found')


def find_builder(binary):
    found = {}
    for section in binary.pe.sections:
        if not section.Characteristics & 0x20000000:
            continue
        code = section.get_data()
        for m in re.finditer(rb'(?=\xe8(....)\xc7\x05(....)\x02\x00\x00\x00)', code, re.S):
            at = section.VirtualAddress + m.start()
            target = at + 5 + struct.unpack('<i', m.group(1))[0]
            flag = at + 15 + struct.unpack('<i', m.group(2))[0]
            found.setdefault((target, flag), []).append(at)
    best = [(k, v) for k, v in found.items() if len(v) >= 3]
    if len(best) != 1:
        raise SystemExit(f'table builder: expected one routine and flag with three or more sites, found {best}')
    (builder, flag), sites = best[0]
    return builder, dict(galaxy_flag=hex(flag), direct_sites=[hex(s) for s in sorted(sites)])


def find_owner_handler(binary, owner_offset):
    needle = struct.pack('<i', owner_offset)
    writers = set()
    for section in binary.pe.sections:
        if not section.Characteristics & 0x20000000:
            continue
        code = section.get_data()
        for m in re.finditer(re.escape(needle), code):
            st = m.start() - 2
            ins = next(binary.cs.disasm(code[st:st + 6], section.VirtualAddress + st), None)
            if ins and ins.size == 6 and ins.mnemonic == 'mov' and ins.op_str.startswith(f'dword ptr [') and \
                    ins.op_str.split(', ')[0].endswith(f'+ {owner_offset:#x}]') and 'ptr' not in ins.op_str.split(', ')[1]:
                span = binary.enclosing(ins.address)
                if span and span[0] == binary.enclosing(span[0])[0]:
                    writers.add(span[0])
    handlers = {}
    for writer in sorted(writers):
        ups = callers(binary, writer)
        if len(ups) != 1:
            continue
        up = ups.pop()
        code = body(binary, up, routine_size(binary, up))
        t = [text(i) for i in code]
        reads = [k for k, s in enumerate(t) if s.endswith(f'+ {owner_offset:#x}]') and s.startswith('mov ')]
        wcall = [k for k, i in enumerate(code) if i.mnemonic == 'call' and i.op_str == hex(writer)]
        if len(reads) < 2 or len(wcall) != 1 or not (reads[0] < wcall[0] < reads[1]):
            continue
        after = [int(i.op_str, 16) for i in direct_calls(code) if i.address > code[reads[1]].address]
        if len(after) == 1:
            handlers[after[0]] = dict(owner_update=hex(writer), owner_update_caller=hex(up))
    if len(handlers) != 1:
        raise SystemExit(f'owner handler: expected one, found {[hex(h) for h in handlers]}')
    handler, evidence = handlers.popitem()
    evidence['handler_callers'] = sorted(hex(c) for c in callers(binary, handler))
    return handler, evidence


def discover(binary, manifest):
    can_move = int(manifest['cursor_path_cache']['can_move']['rva'], 16)
    eta = eta_routine(binary)
    context, search = context_and_search(binary, can_move)
    request = find_request(binary, eta, context, search)
    fields, insert = request_fields(binary, request, context)
    fields.update(insert_fields(binary, insert))
    fields['context_owner_offset'] = context_owner(binary, context, manifest['weekly_ai'])
    sites, eta_sites = find_sites(binary, request, eta)
    route_sites, route_evidence = find_route_sites(binary, sites, eta)
    builder, builder_evidence = find_builder(binary)
    owner_offset = int(manifest['logistics_class_cache']['system_owner_id'], 16)
    handler, owner_evidence = find_owner_handler(binary, owner_offset)
    found = {name: routine_record(binary, rva, routine_size(binary, rva)) for name, rva in
             (('request', request), ('context', context), ('insert', insert), ('builder', builder), ('owner_changed', handler))}
    found.update(fields)
    found.update(eta_max_age_ms=ETA_MAX_AGE_MS, max_waypoints=MAX_WAYPOINTS, sites=sites, eta_sites=eta_sites)
    # path_keep_days: what the search reads, its writers and its live routines (tools/path_keep.py).
    keep, keep_evidence = keep_discover(binary, search, manifest['weekly_ai'])
    found.update(keep)
    found['route_sites'] = route_sites
    found['evidence'] = dict(eta_routine=hex(eta), can_move=hex(can_move), search=hex(search), **builder_evidence, **owner_evidence,
                             keep=keep_evidence, route=route_evidence)
    return found


def fixture(binary, manifest_path, output):
    """path_cache.bin: b'SMTPTH01', count; per routine (ROUTINES, the same-system routine, then each site's routine, then
    path_keep_days' routines (KEEP_ROUTINES, then the live routines) that are not already written):
    rva, size, bytes, external count, then per external kind (0 call, 1 jump, 2 rip, 3 gs), offset, displacement
    offset, target. A routine that holds two sites is written once. A site's routine is only hash-checked and holds the
    test's call, never run, so it carries no externals (a compiler chunk may leave by a short jump)."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    section = manifest['path_cache']
    routines = [section[name] for name in ROUTINES]
    # The request's same-system routine: its callee that itself calls the append (it adds the goal as the one waypoint).
    insert = int(section['insert']['rva'], 16)
    helpers = sorted({int(e['target'], 16) for e in section['request']['externals'] if e['kind'] == 'call'} - {insert})
    same_system = [t for t in helpers if binary.enclosing(t) and binary.enclosing(t)[0] == t and insert in call_targets(binary, t)]
    if len(same_system) != 1:
        raise SystemExit(f'request: expected one callee that calls the append, found {[hex(t) for t in same_system]}')
    routines.append(routine_record(binary, same_system[0], routine_size(binary, same_system[0])))
    fixture_routines = len(routines)
    for s in section['sites'] + section['eta_sites']:
        if all(r['rva'] != s['routine']['rva'] for r in routines):
            routines.append(s['routine'])
    for r in [section[name] for name in KEEP_ROUTINES] + section['live']:
        if all(x['rva'] != r['rva'] for x in routines):
            routines.append(r)
    data = bytearray(b'SMTPTH01') + struct.pack('<I', len(routines))
    for index, r in enumerate(routines):
        rva, size = int(r['rva'], 16), r['size']
        code = binary.read(rva, size)
        if hashlib.sha256(code).hexdigest() != r['sha256']:
            raise SystemExit(f'{r["rva"]}: bytes differ from the reviewed manifest')
        records = external_records(binary, code, rva) if index < fixture_routines else []
        data += struct.pack('<QI', rva, size) + code + struct.pack('<I', len(records))
        for kind, offset, displacement, target in records:
            data += struct.pack('<IIIQ', kind, offset, displacement, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'path_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='path_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'path_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote path_cache.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, help='reviewed manifest for CalcCanMoveTo and the weekly AI fields (discovery)')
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
    diff = []
    if 'path_cache' in manifest:
        reviewed = {k: v for k, v in manifest['path_cache'].items() if k not in ('evidence', 'note')}
        mine = {k: v for k, v in found.items() if k != 'evidence'}
        diff = sorted(k for k in set(reviewed) | set(mine) if reviewed.get(k) != mine.get(k))
    # The report is written even when it differs: a new build's review takes facts from it (review.json's
    # from_discovery), so a fresh clone can regenerate everything the review reads from the executable alone.
    status = 'discovery report, not a manifest' + (f'; differs from the reviewed manifest in: {diff}' if diff else '')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status=status, path_cache=found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    if diff:
        raise SystemExit(f'the reviewed manifest differs from discovery in: {diff}')
    print(f'request {found["request"]["rva"]}, {len(found["sites"])} fleet sites, ETA site {found["eta_sites"][0]["site"]}, '
          f'builder {found["builder"]["rva"]}, owner handler {found["owner_changed"]["rva"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
