"""Discovery report and test fixture for the pulse spread (second mask word: Feature2::pulse_spread, backlog C7).
Static only; the game is never launched.

    python tools/pulse_spread.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/pulse_spread.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The first form finds every value by the rules below and writes a report to copy into the manifest's
`pulse_spread` section; the second checks the manifest against the instructions and writes pulse_spread.bin (the
routines' bytes, for the test that lays them out at their own RVAs).

What the engine does (4.6.0):

- The on_action database is a singleton (`common/on_actions`). Its loader matches the fourteen pulse names and stores
  each one's on_action in a slot of the object. Readers load the singleton from its global and the slot from it.
- `on_monthly_pulse_country` is fired once per country by CCountry::MonthlyUpdateSerial, which CGameState::MonthlyUpdate
  calls for every country on the first day of a month: `mov [rsp+20h],rdi ; xor r9d,r9d ; lea r8,[rsp+70h] ;
  mov rdx,[rip+DB] ; mov rdx,[rdx+SLOT] ; call RunOnAction`, guarded by bit 2 of the country type's event flags
  (`mov rcx,[rsi+TYPE] ; movzx eax,byte [rcx+FLAGS] ; shr al,2 ; test al,1 ; je`). The country is rsi.
- `on_yearly_pulse_country` is fired for every country by the yearly update on the first day of a year, in the same
  form with the scope at [rbp-30h]; the country is rdi.
- Both build the scope (CScope, 0x170 bytes) inline: the engine's random number (`call Random` with the source file
  and line), the scope vtable, the seed hash of that number, the root `{type 4 (country), id}`. The same construction
  exists out of line as the scope constructor with a seed (`ScopeCtor(scope, seed)`, which calls the reset that hashes
  the seed); the scope's deleting destructor is its vtable's slot 0, and its first call is the plain destructor.
- CGameState::DailyUpdate walks every country each day: `mov rcx,rdi ; call CCountry::DailyUpdate ;
  lea rcx,[rdi+3B08h] ; call X`. The second call is the daily site the feature adds its own fire to; the country is rdi.

Every slot is proven against the loader: the loader stores each name's on_action at [rdi-X]; the readers' slots
(`on_monthly_pulse` in MonthlyUpdate, `on_yearly_pulse` and the yearly country slot in the yearly update, the monthly
country slot in the country update) must all equal VBASE-X for one constant VBASE.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from binary_query import Binary
from code_patches import find_all, routine_of, string_rva, text_section
from extract_test_kernels import externals

PULSE_NAMES = ('on_monthly_pulse', 'on_yearly_pulse', 'on_monthly_pulse_country', 'on_yearly_pulse_country')
REGISTERS = dict(rax=0, rcx=1, rdx=2, rbx=3, rsp=4, rbp=5, rsi=6, rdi=7)
FIXTURE_ROUTINES = ('monthly_update', 'yearly_update', 'daily_update', 'runner', 'scope_ctor', 'scope_reset',
                    'scope_deleting_dtor', 'scope_dtor', 'random', 'daily_callee')


def routine_record(binary, rva):
    start, size = routine_of(binary, rva)
    if start != rva:
        raise SystemExit(f'{rva:#x}: not the start of its routine')
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


# The country's daily argument (the field CGameState::DailyUpdate hands the call after CCountry::DailyUpdate): 0x3b08 on
# 4.6.0 and 4.6.1, 0x3b48 on 4.6.2 (the country grew by 0x40 below it).
DAILY_ARGUMENTS = (0x3b08, 0x3b48)


def pattern(text_rva, text, what, hexpattern, expect=1):
    tokens = hexpattern.split()
    raw, mask = bytearray(), []
    for t in tokens:
        if t == '??':
            raw.append(0); mask.append(False)
        else:
            for i in range(0, len(t), 2):
                raw.append(int(t[i:i + 2], 16)); mask.append(True)
    hits = find_all(text_rva, text, bytes(raw), mask)
    if expect is not None and len(hits) != expect:
        raise SystemExit(f'{what}: found {len(hits)} times (expected {expect})')
    return hits


def rel32(binary, at):
    return at + 4 + struct.unpack('<i', binary.read(at, 4))[0]


def decode(binary, start, end):
    return list(binary.cs.disasm(binary.read(start, end - start), start))


def holds_register(binary, routine_start, check_rva, site, register, what):
    """No instruction from check_rva up to the site writes the register (straight-line by construction)."""
    reg = getattr(capstone.x86, f'X86_REG_{register.upper()}')
    for ins in decode(binary, check_rva, site):
        _, written = ins.regs_access()
        if reg in written:
            raise SystemExit(f'{what}: {ins.address:#x} writes {register} between the check and the site')


def loader_slots(binary, text_rva, text):
    """name -> X such that the loader stores that name's on_action at [rdi-X]."""
    users = {}
    for name in PULSE_NAMES:
        target = string_rva(binary, name)
        hits = [h for h in pattern(text_rva, text, name, '48 8d 15 ?? ?? ?? ??', expect=None) if rel32(binary, h + 3) == target]
        if len(hits) != 1:
            raise SystemExit(f'{name}: {len(hits)} loads of the name (expected 1, in the loader)')
        users[name] = hits[0]
    loaders = {routine_of(binary, r) for r in users.values()}
    if len(loaders) != 1:
        raise SystemExit('the pulse names are not matched in one routine')
    slots = {}
    for name, at in users.items():
        # lea rdx,name ; call strcmp ; test eax,eax ; jne next ; movsxd rcx,[rdi-A4h] ; mov rax,[rdi-B0h] ;
        # mov rcx,[rax+rcx*8-8] ; mov [rdi-X],rcx
        ins = decode(binary, at, at + 0x40)
        stores = [i for i in ins[:9] if i.mnemonic == 'mov' and i.op_str.startswith('qword ptr [rdi - ') and i.op_str.endswith('], rcx')]
        if [i.mnemonic for i in ins[:4]] != ['lea', 'call', 'test', 'jne'] or len(stores) != 1:
            raise SystemExit(f'{name}: the loader does not store the match in one [rdi-X] slot')
        slots[name] = int(stores[0].op_str.split(' - ')[1].split(']')[0], 16)
    return loaders.pop()[0], slots


def discover(binary):
    text_rva, text = text_section(binary)
    loader, xs = loader_slots(binary, text_rva, text)

    # The monthly country pulse in CCountry::MonthlyUpdateSerial.
    m = pattern(text_rva, text, 'monthly country pulse',
                '48 8b 8e ?? ?? ?? ?? 0f b6 81 ?? ?? ?? ?? c0 e8 02 a8 01 74 ?? '
                '48 89 7c 24 20 45 33 c9 4c 8d 44 24 70 48 8b 15 ?? ?? ?? ?? 48 8b 92 ?? ?? ?? ?? e8')[0]
    monthly_site = m + 21 + 5 + 3 + 5 + 7 + 7
    db_global = rel32(binary, m + 21 + 5 + 3 + 5 + 3)
    monthly_slot = struct.unpack('<I', binary.read(m + 21 + 5 + 3 + 5 + 7 + 3, 4))[0]
    runner = rel32(binary, monthly_site + 1)
    type_offset = struct.unpack('<I', binary.read(m + 3, 4))[0]
    flags_offset = struct.unpack('<I', binary.read(m + 10, 4))[0]
    monthly_start, _ = routine_of(binary, m)
    holds_register(binary, monthly_start, m, monthly_site, 'rsi', 'monthly site')
    # The scope's random draw and inline construction in the same routine: mov edx,LINE ; lea rcx,FILE ; call Random ;
    # mov r15d,eax ; mov dword [rbp-6Ch],-1 ; lea rax,VTABLE
    draws = [h for h in pattern(text_rva, text, 'monthly scope draw', 'ba ?? ?? 00 00 48 8d 0d ?? ?? ?? ?? e8 ?? ?? ?? ?? 44 8b f8 c7 45 94 ff ff ff ff 48 8d 05', expect=None)
             if routine_of(binary, h)[0] == monthly_start and h < monthly_site]
    if len(draws) != 1:
        raise SystemExit(f'monthly scope draw: {len(draws)} in the monthly routine before the site (expected 1)')
    r = draws[0]
    random_line = struct.unpack('<I', binary.read(r + 1, 4))[0]
    random_file = rel32(binary, r + 8)
    random_ = rel32(binary, r + 13)
    vtable = rel32(binary, r + 27 + 3)
    if not binary.read(random_file, 64).split(b'\0')[0].endswith(b'country.cpp'):
        raise SystemExit('monthly scope draw: the source file is not country.cpp')

    # The yearly country pulse in the yearly update.
    y = pattern(text_rva, text, 'yearly country pulse',
                '8b 47 20 48 c7 45 d8 04 00 00 00 89 45 e0 48 89 5d e4 48 89 5d ec '
                '48 8b 05 ?? ?? ?? ?? 48 89 5c 24 20 45 33 c9 4c 8d 45 d0 48 8b 90 ?? ?? ?? ?? e8')[0]
    yearly_site = y + 22 + 7 + 5 + 3 + 4 + 7
    if rel32(binary, y + 22 + 3) != db_global or rel32(binary, yearly_site + 1) != runner:
        raise SystemExit('yearly site: another database global or runner')
    yearly_slot = struct.unpack('<I', binary.read(y + 22 + 7 + 5 + 3 + 4 + 3, 4))[0]
    yearly_start, _ = routine_of(binary, y)
    # Its flag test: mov rax,[rdi+TYPE] ; movzx ecx,byte [rax+FLAGS] ; shr cl,2 ; test cl,1 ; je ... ; then the draw.
    yf = [h for h in pattern(text_rva, text, 'yearly flag test', '48 8b 87 ?? ?? ?? ?? 0f b6 88 ?? ?? ?? ?? c0 e9 02 f6 c1 01 0f 84', expect=None)
          if routine_of(binary, h)[0] == yearly_start and h < yearly_site]
    if len(yf) != 1 or struct.unpack('<I', binary.read(yf[0] + 3, 4))[0] != type_offset or \
            struct.unpack('<I', binary.read(yf[0] + 10, 4))[0] != flags_offset:
        raise SystemExit('yearly flag test: not the monthly site\'s type and flag fields')
    holds_register(binary, yearly_start, yf[0], yearly_site, 'rdi', 'yearly site')
    yrs = [h for h in pattern(text_rva, text, 'yearly scope draw', 'ba ?? ?? 00 00 48 8d 0d ?? ?? ?? ?? e8 ?? ?? ?? ?? 44 8b e0 c7 45 f4 ff ff ff ff 48 8d 05', expect=None)
           if routine_of(binary, h)[0] == yearly_start and yf[0] < h < yearly_site]
    if len(yrs) != 1:
        raise SystemExit(f'yearly scope draw: {len(yrs)} between the flag test and the site (expected 1)')
    yr = yrs[0]
    if rel32(binary, yr + 13) != random_ or rel32(binary, yr + 30) != vtable:
        raise SystemExit('yearly scope draw: another random routine or scope vtable')

    # The global pulses' readers anchor the slot base: on_monthly_pulse in MonthlyUpdate, on_yearly_pulse in the yearly
    # update (mov rax,[rip+DB] ... mov rdx,[rax+SLOT]).
    readers = {}
    for name, routine in (('on_monthly_pulse', None), ('on_yearly_pulse', yearly_start)):
        found = set()
        for h in pattern(text_rva, text, name, '48 8b 05 ?? ?? ?? ??', expect=None):
            if rel32(binary, h + 3) != db_global:
                continue
            for ins in decode(binary, h + 7, h + 7 + 0x20)[:4]:
                if ins.mnemonic == 'mov' and ins.op_str.startswith('rdx, qword ptr [rax + '):
                    found.add((routine_of(binary, h)[0], int(ins.op_str.split('+ ')[1].rstrip(']'), 16)))
                    break
        readers[name] = found
    base = monthly_slot + xs['on_monthly_pulse_country']
    if yearly_slot + xs['on_yearly_pulse_country'] != base:
        raise SystemExit('the yearly country slot is not the loader\'s on_yearly_pulse_country slot')
    if (yearly_start, base - xs['on_yearly_pulse']) not in readers['on_yearly_pulse']:
        raise SystemExit('the yearly update reads no on_yearly_pulse at the loader\'s slot')
    if not any(slot == base - xs['on_monthly_pulse'] for _, slot in readers['on_monthly_pulse']):
        raise SystemExit('no reader of on_monthly_pulse at the loader\'s slot')

    # The daily site in CGameState::DailyUpdate.
    # `mov rcx,rdi ; call CCountry::DailyUpdate ; lea rcx,[rdi+ARGUMENT] ; call`. The argument's offset moves with the
    # country (DAILY_ARGUMENTS); the pattern with each reviewed offset, one hit in all.
    hits = [h for argument in DAILY_ARGUMENTS
            for h in pattern(text_rva, text, 'daily country loop',
                             f'48 8b cf e8 ?? ?? ?? ?? 48 8d 8f {argument & 0xff:02x} {argument >> 8:02x} 00 00 e8', expect=None)]
    if len(hits) != 1:
        raise SystemExit(f'daily country loop: found {len(hits)} times (expected 1)')
    d = hits[0]
    daily_site = d + 3 + 5 + 7
    daily_callee = rel32(binary, daily_site + 1)
    country_daily = rel32(binary, d + 4)
    daily_start, daily_size = routine_of(binary, d)
    starts = {i.address for i in decode(binary, daily_start, daily_start + daily_size)}
    for at in (d, d + 3, d + 8, daily_site, daily_site + 5):
        if at not in starts:
            raise SystemExit(f'daily site: {at:#x} is not an instruction start')
    for ins in decode(binary, daily_start, daily_start + daily_size):
        if ins.mnemonic.startswith('j') or ins.mnemonic == 'call':
            op = ins.operands[0]
            if op.type == capstone.CS_OP_IMM and daily_site < op.imm < daily_site + 5:
                raise SystemExit('daily site: a branch lands inside the run')

    # The scope's out-of-line constructor with a seed: stores the vtable, sets byte +0x169 to 1 and calls the reset;
    # the reset hashes its edx into the seed at +0x68 with the inline sites' constants.
    ctor = None
    for h in pattern(text_rva, text, 'scope ctor', '40 53 48 83 ec 20 48 8b d9 48 8d 05 ?? ?? ?? ?? 33 c9 48 89 03', expect=None):
        if rel32(binary, h + 12) == vtable:
            start, size = routine_of(binary, h)
            code = binary.read(start, size)
            if start == h and b'\xc6\x83\x69\x01\x00\x00\x01' in code and b'\x33\xd2' not in code:
                if ctor is not None:
                    raise SystemExit('scope ctor: two candidates')
                ctor = h
    if ctor is None:
        raise SystemExit('scope ctor: not found')
    ctor_code = binary.read(*routine_of(binary, ctor))
    calls = [i for i in binary.cs.disasm(ctor_code, ctor) if i.mnemonic == 'call']
    if len(calls) != 1:
        raise SystemExit('scope ctor: expected one call (the reset)')
    reset = calls[0].operands[0].imm
    reset_code = binary.read(*routine_of(binary, reset))
    if b'\x69\xc3\xb3\x85\xd6\x4a' not in reset_code or b'\x89\x47\x68' not in reset_code or b'\x8b\xda' not in reset_code:
        raise SystemExit('scope reset: does not hash edx into the seed at +0x68')
    deleting = struct.unpack('<Q', binary.read(vtable, 8))[0] - binary.pe.OPTIONAL_HEADER.ImageBase
    dcode = binary.read(*routine_of(binary, deleting))
    dcalls = [i for i in binary.cs.disasm(dcode, deleting) if i.mnemonic == 'call']
    if len(dcalls) != 2 or b'\xba\x70\x01\x00\x00' not in dcode:
        raise SystemExit('scope deleting destructor: expected the destructor, then the free of 0x170 bytes')
    dtor = dcalls[0].operands[0].imm
    rcode = binary.read(*routine_of(binary, random_))
    main_thread = string_rva(binary, 'Calling random outside of the main thread!')
    if not any(op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP and
               i.address + i.size + op.mem.disp == main_thread for i in binary.cs.disasm(rcode, random_) for op in i.operands):
        raise SystemExit('random: does not assert the main thread')
    rcode = binary.read(*routine_of(binary, runner))
    if not rcode.startswith(bytes.fromhex('4055415441564883ec40')):
        raise SystemExit('runner: unexpected prologue')

    site = lambda at, reg: dict(site=hex(at), original=binary.read(at, 5).hex(), resume=hex(at + 5), country_register=reg)
    return dict(
        monthly_update=routine_record(binary, monthly_start), yearly_update=routine_record(binary, yearly_start),
        daily_update=routine_record(binary, daily_start), runner=routine_record(binary, runner),
        scope_ctor=routine_record(binary, ctor), scope_reset=routine_record(binary, reset),
        scope_deleting_dtor=routine_record(binary, deleting), scope_dtor=routine_record(binary, dtor),
        random=routine_record(binary, random_), daily_callee=routine_record(binary, daily_callee),
        monthly=site(monthly_site, 'rsi'), yearly=site(yearly_site, 'rdi'), daily=site(daily_site, 'rdi'),
        on_action_db_global=hex(db_global), monthly_slot=hex(monthly_slot), yearly_slot=hex(yearly_slot),
        country_type_offset=hex(type_offset), country_type_flags_offset=hex(flags_offset), pulse_flag_shift='0x2',
        scope_vtable=hex(vtable), scope_size='0x170', scope_type_offset='0x8', scope_id_offset='0x10',
        scope_country_type='0x4', random_file=hex(random_file), random_line=hex(random_line),
        daily_argument_offset=hex(struct.unpack('<I', binary.read(d + 3 + 5 + 3, 4))[0]),
        loader=hex(loader), slot_base=hex(base), country_daily_update=hex(country_daily))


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
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary)
    if manifest:
        if strip_notes(manifest.get('pulse_spread')) != found:
            raise SystemExit('pulse_spread: the manifest differs from the instructions')
        data = bytearray(b'SMTPLS01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
        for key in FIXTURE_ROUTINES:
            rva, size = int(found[key]['rva'], 16), found[key]['size']
            data += struct.pack('<II', rva, size) + binary.read(rva, size)
        # The random routine's source file string, which the fire passes (it is only logged).
        for rva, size in ((int(found['random_file'], 16), 64),):
            data += struct.pack('<II', rva, size) + binary.read(rva, size)
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / 'pulse_spread.bin').write_bytes(bytes(data))
        (args.output / 'pulse_spread_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='pulse_spread.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(FIXTURE_ROUTINES)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote pulse_spread.bin with {len(FIXTURE_ROUTINES)} routines; game was not launched')
        return
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest', **found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'pulse_spread: monthly {found["monthly"]["site"]}, yearly {found["yearly"]["site"]}, daily {found["daily"]["site"]}; '
          f'slots {found["monthly_slot"]}/{found["yearly_slot"]} of {found["on_action_db_global"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
