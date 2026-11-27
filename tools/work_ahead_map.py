"""Static map for A5 (work ahead) and the C9 empire and economy panels. Static only; the game is never launched.

    python tools/work_ahead_map.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output <report.json>

The report answers two questions from the instructions:

- Day order. Which routine runs the day, what it runs before CGameState::DailyUpdate, and the order in which
  DailyUpdate starts its parallel-fors and its serial stretches (A2). A result computed ahead for day N+1 is usable
  only if nothing between the point it was computed and the point it is read writes its inputs.
- Panels. The empire window's per-frame update (its vtable slot, aligned on CFleetManagerView::Update from the
  manifest), what that update calls, and the routines of its budget tab and of the empire view's sector list.

Every address is derived and checked; a mismatch stops the tool.
"""
import argparse
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import routine_of, string_rva, text_section

DAILY = 'CGameState::DailyUpdate'
MONTHLY = 'CGameState::MonthlyUpdate'


def call_index(text_rva, text):
    """Direct rel32 call sites by target."""
    index = {}
    for m in re.finditer(rb'\xe8', text):
        at = m.start()
        if at + 5 <= len(text):
            target = (text_rva + at + 5 + struct.unpack_from('<i', text, at + 1)[0]) & 0xffffffff
            index.setdefault(target, []).append(text_rva + at)
    return index


def start_of(binary, rva):
    """The start of the unwind-described routine holding rva, or None for code with no unwind entry (leaf stubs)."""
    found = binary.enclosing(rva)
    return found[0] if found else None


def size_of(binary, rva):
    found = binary.enclosing(rva)
    return found[1] - found[0] if found else 0


def instructions(binary, start):
    """The routine's instructions; none for leaf code without an unwind entry."""
    found = binary.enclosing(start)
    if not found:
        return []
    return list(binary.cs.disasm(binary.read(found[0], found[1] - found[0]), found[0]))


def direct_calls(binary, start):
    return [(i.address, i.operands[0].imm) for i in instructions(binary, start)
            if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def strings_used(binary, start):
    found = set()
    for ins in instructions(binary, start):
        target = rip_target(ins)
        if target is None:
            continue
        try:
            raw = binary.read(target, 96).split(b'\0')[0]
        except Exception:
            continue
        if len(raw) >= 4 and all(32 <= c < 127 for c in raw):
            found.add(raw.decode())
    return sorted(found)


class Image:
    def __init__(self, binary):
        self.binary = binary
        self.base = binary.pe.OPTIONAL_HEADER.ImageBase
        self.code = [(s.VirtualAddress, s.VirtualAddress + s.Misc_VirtualSize)
                     for s in binary.pe.sections if s.Characteristics & 0x20000000]
        rdata = next(s for s in binary.pe.sections if s.Name.rstrip(b'\0') == b'.rdata')
        self.rdata_rva, self.rdata = rdata.VirtualAddress, rdata.get_data()

    def is_code(self, value):
        return any(a <= value - self.base < e for a, e in self.code)

    def qword(self, rva):
        return struct.unpack_from('<Q', self.rdata, rva - self.rdata_rva)[0]

    def in_rdata(self, rva):
        return self.rdata_rva <= rva < self.rdata_rva + len(self.rdata) - 8

    def vtable(self, rva):
        """Slots from rva while they point at code; rva must follow a non-code qword (the RTTI locator)."""
        if self.is_code(self.qword(rva - 8)):
            raise SystemExit(f'{rva:#x} is not the start of a vtable')
        slots = []
        while self.in_rdata(rva + 8 * len(slots)) and self.is_code(self.qword(rva + 8 * len(slots))):
            slots.append(self.qword(rva + 8 * len(slots)) - self.base)
        return slots

    def vtables_holding(self, routine):
        out = []
        for m in re.finditer(re.escape(struct.pack('<Q', self.base + routine)), self.rdata):
            slot = self.rdata_rva + m.start()
            start = slot
            while self.is_code(self.qword(start - 8)):
                start -= 8
            out.append((start, (slot - start) // 8))
        return out

    def vtables_loaded_by(self, routine):
        out = []
        for ins in instructions(self.binary, routine):
            target = rip_target(ins) if ins.mnemonic == 'lea' else None
            if target and self.in_rdata(target) and self.is_code(self.qword(target)) \
                    and not self.is_code(self.qword(target - 8)) and self.qword(target - 8) > self.base:
                out.append(target)
        return out


def routine_loading(binary, text_rva, text, name):
    """The one routine that loads the string `name` with a RIP-relative lea or mov."""
    target = string_rva(binary, name)
    users = set()
    for m in re.finditer(rb'(?=[\x48\x4c][\x8d\x8b][\x05\x0d\x15\x1d\x25\x2d\x35\x3d])', text):
        at = text_rva + m.start()
        if at + 7 + struct.unpack_from('<i', text, m.start() + 3)[0] == target:
            users.add(start_of(binary, at))
    users.discard(None)
    if len(users) != 1:
        raise SystemExit(f'{name!r}: loaded by {len(users)} routines (expected 1)')
    return users.pop()


def day_order(binary, text_rva, text, calls, roots, tasks):
    daily, monthly = roots[DAILY], roots[MONTHLY]
    driver_sites = calls.get(daily, [])
    if len(driver_sites) != 1 or len(calls.get(monthly, [])) != 1:
        raise SystemExit('DailyUpdate and MonthlyUpdate must each have exactly one direct caller')
    driver = routine_of(binary, driver_sites[0])[0]
    if routine_of(binary, calls[monthly][0])[0] != driver:
        raise SystemExit('DailyUpdate and MonthlyUpdate are not called from the same routine')
    if 'It is a new day: ' not in strings_used(binary, driver):
        raise SystemExit('the day driver does not load "It is a new day: "')
    driver_calls = direct_calls(binary, driver)
    before_daily = [hex(t) for a, t in driver_calls if a < driver_sites[0]]

    vtables = {int(t['vtable_rva'], 16): t for t in tasks if 'DailyUpdate@CGameState' in t['type']}
    builders = {}
    for m in re.finditer(rb'(?=[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d])', text):
        at = text_rva + m.start()
        vt = at + 7 + struct.unpack_from('<i', text, m.start() + 3)[0]
        if vt in vtables:
            builders.setdefault(vt, set()).add(start_of(binary, at))
    begin, size = routine_of(binary, daily)
    launches = []
    for vt, starts in builders.items():
        starts.discard(None)
        frontier, seen, site = [(s, 0) for s in starts], set(starts), None
        while frontier and site is None:
            routine, depth = frontier.pop(0)
            for caller in calls.get(routine, []):
                if begin <= caller < begin + size:
                    site = caller
                    break
                up = start_of(binary, caller)
                if up is not None and depth < 4 and up not in seen:
                    seen.add(up)
                    frontier.append((up, depth + 1))
        lam = re.search(r'<lambda_(\w+)>', vtables[vt]['type'])
        launches.append(dict(site=hex(site) if site else None, lambda_=lam.group(1) if lam else None,
                             kernel=vtables[vt]['kernel_rva']))
    launches.sort(key=lambda x: int(x['site'], 16) if x['site'] else 1 << 40)
    serial = {'0x9e62a0': 'peace offers', '0x9e6a00': 'wars', '0x7bdd90': 'CCountry::DailyUpdate (A2 #1)',
              '0xd76150': 'per-fleet daily (A2 #2)', '0x8ecc90': 'per-army daily (A2 #7)',
              '0x6cbec0': 'galactic community (A2 #3)'}
    stretches = []
    for routine, what in serial.items():
        for site in calls.get(int(routine, 16), []):
            outer = start_of(binary, site)
            if outer == daily:
                stretches.append(dict(site=hex(site), callee=routine, what=what))
    stretches.sort(key=lambda x: int(x['site'], 16))
    return dict(driver=hex(driver), daily_site=hex(driver_sites[0]), monthly_site=hex(calls[monthly][0]),
                driver_calls_before_daily=before_daily, parallel_for_launches=launches, serial_stretches=stretches)


def panels(binary, text_rva, text, fleet_manager_update):
    image = Image(binary)
    holders = image.vtables_holding(fleet_manager_update)
    if len(holders) != 1:
        raise SystemExit(f'CFleetManagerView::Update is in {len(holders)} vtables (expected 1)')
    fleet_vt, update_slot = holders[0]
    fleet_slots = image.vtable(fleet_vt)

    gov_ctor = routine_loading(binary, text_rva, text, 'government_view')
    gov_vts = image.vtables_loaded_by(gov_ctor)
    if len(gov_vts) != 1:
        raise SystemExit(f'government_view: {len(gov_vts)} vtables in its constructor (expected 1)')
    gov_slots = image.vtable(gov_vts[0])
    shared = [i for i in range(min(len(gov_slots), len(fleet_slots))) if gov_slots[i] == fleet_slots[i]]
    if not any(abs(i - update_slot) <= 1 for i in shared):
        raise SystemExit('the empire window and the fleet manager share no base slot beside the update slot')
    gov_update = gov_slots[update_slot]
    update_calls = [hex(t) for _, t in direct_calls(binary, gov_update)]

    def profile(routine):
        callees = sorted({t for _, t in direct_calls(binary, routine)})
        sizes = {hex(c): size_of(binary, c) for c in callees}
        back = sum(1 for i in instructions(binary, routine) if i.mnemonic.startswith('j') and i.operands
                   and i.operands[0].type == capstone.CS_OP_IMM and i.operands[0].imm < i.address)
        return dict(rva=hex(routine), size=routine_of(binary, routine)[1], loops=back,
                    largest_callee=max(sizes.values(), default=0), strings=strings_used(binary, routine)[:12])

    budget = [profile(s) for s in sorted(set(gov_slots))
              if {'incomes', 'expenses', 'balance_value'} & set(strings_used(binary, s))]
    if not budget:
        raise SystemExit('no budget routine found in the empire window')

    empire_ctor = routine_loading(binary, text_rva, text, 'empire_view')
    empire_vts = image.vtables_loaded_by(empire_ctor)
    if len(empire_vts) != 1:
        raise SystemExit(f'empire_view: {len(empire_vts)} vtables in its constructor (expected 1)')
    empire_slots = image.vtable(empire_vts[0])
    sector_list = None
    for slot, routine in enumerate(empire_slots):
        code = instructions(binary, routine)
        reads_count = any(i.mnemonic == 'mov' and '0x19d4]' in i.op_str for i in code)
        keeps_count = any(i.mnemonic == 'mov' and '0x69c]' in i.op_str for i in code)
        if reads_count and keeps_count:
            sector_list = dict(slot=slot, **profile(routine),
                               entry_builders=[hex(t) for _, t in direct_calls(binary, routine)
                                               if size_of(binary, t) > 2000])
    if sector_list is None:
        raise SystemExit('empire_view: no slot reads the sector count (+0x19d4) and keeps it (+0x69c)')
    return dict(fleet_manager_vtable=hex(fleet_vt), update_slot=update_slot, shared_base_slots=shared,
                empire_window=dict(constructor=hex(gov_ctor), vtable=hex(gov_vts[0]), slots=len(gov_slots),
                                   update=hex(gov_update), update_calls=update_calls,
                                   update_callees=[profile(int(c, 16)) for c in update_calls]),
                budget_routines=budget,
                empire_view=dict(constructor=hex(empire_ctor), vtable=hex(empire_vts[0]), slots=len(empire_slots),
                                 sector_list=sector_list))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--fixture', type=Path, required=True)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.fixture.read_text(encoding='utf-8'))
    private = args.fixture.parents[2] / 'private' / manifest['build_id']
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    roots = {r['name']: int(r['rva'], 16)
             for r in json.loads((private / 'serial_stretches.json').read_text(encoding='utf-8'))['roots']}
    tasks = json.loads((private / 'parallel_tasks.json').read_text(encoding='utf-8'))
    fleet_manager_update = int(manifest['fleet_reinforce_throttle']['sites'][0]['routine']['rva'], 16)
    text_rva, text = text_section(binary)
    calls = call_index(text_rva, text)
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  day=day_order(binary, text_rva, text, calls, roots, tasks),
                  panels=panels(binary, text_rva, text, fleet_manager_update))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    day = report['day']
    print(f'work ahead: driver {day["driver"]}, {len(day["parallel_for_launches"])} DailyUpdate parallel-fors, '
          f'{len(day["serial_stretches"])} serial stretch sites; empire window update '
          f'{report["panels"]["empire_window"]["update"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
