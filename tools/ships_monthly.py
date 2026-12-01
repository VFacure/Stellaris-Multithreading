"""Check ships monthly (A6 target #4, Feature2::ships_monthly) of one reviewed build against the executable.
Static only; never runs the game.

    python tools/ships_monthly.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                  [--output research/private/<id>/ships_monthly_discovery.json]

src/ships_monthly.hpp hooks the three per-fleet routines of CGameState::MonthlyUpdate's fleet loop and runs them ahead on
the safety net. This tool checks, from the instructions:
- every reviewed routine holds its reviewed bytes, and each of the three per-fleet routines has exactly one direct
  caller, inside the monthly update's loop, with the fleet alone in rcx and its result unused;
- the loop reads the game state's id array and count at the reviewed offsets, resolves each id through the fleet
  registry by its id field, skips a fleet whose validity virtual (slot 4 of the interface at +0x18) answers false, calls
  the update, then calls the navy and growth pair only when the owner's type (owner id at owner_offset, resolved in the
  country registry, else the null country) has the flag; the "game state access" byte is set around the three calls;
- the fleet class: the constructor stores the reviewed vtable, its validity virtual answers true, and its deleting
  destructor frees fleet_size bytes.

Exit code 0 when every fact holds, 1 with the first fact that does not.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from split_enablers import Facts, Image, call_target, need

ROUTINES = ('monthly_update', 'fleet_update', 'navy', 'growth', 'fleet_deleting_destructor')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--manifest', required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output')
    args = parser.parse_args()
    manifest = json.loads(Path(args.manifest).read_text(encoding='utf-8'))
    s = manifest['ships_monthly']
    weekly = manifest['weekly_ai']
    report = {'build_id': manifest['build_id']}
    h = lambda key: int(s[key], 16)
    try:
        image = Image(args.exe, manifest['executable']['sha256'])
        for key in ROUTINES:
            r = s[key]
            need(hashlib.sha256(image.read(int(r['rva'], 16), r['size'])).hexdigest() == r['sha256'], f'{key} holds its reviewed bytes')
        monthly = int(s['monthly_update']['rva'], 16)
        loop = image.routine(monthly)
        sites = {}
        for key in ('fleet_update', 'navy', 'growth'):
            target = int(s[key]['rva'], 16)
            calls = []
            for section in image.text:
                raw = section.get_data()
                for at in range(len(raw) - 5):
                    if raw[at] in (0xe8, 0xe9) and section.VirtualAddress + at + 5 + struct.unpack_from('<i', raw, at + 1)[0] == target:
                        calls.append(section.VirtualAddress + at)
            need(len(calls) == 1 and image.enclosing(calls[0])[0] == monthly, f'{key} has one caller, in the monthly update')
            sites[key] = calls[0]
        index = {i.address: n for n, i in enumerate(loop)}
        for key, site in sites.items():
            n = index[site]
            need(loop[n - 1].mnemonic == 'mov' and loop[n - 1].op_str == 'rcx, rbx', f'{key} gets the fleet (rbx) in rcx')
            after = loop[n + 1]
            need(not any(r in after.op_str.split(', ')[1:] for r in ('al', 'eax', 'rax')) or after.mnemonic == 'nop',
                 f"{key}'s result is unused")
        update, navy, growth = sites['fleet_update'], sites['navy'], sites['growth']
        need(update < navy < growth, 'the update comes first, then the navy and growth pair')
        window = loop[index[update] - 40:index[growth] + 3]
        text = [f'{i.mnemonic} {i.op_str}' for i in window]
        need(f'mov rax, qword ptr [r15 + {h("fleet_ids_offset"):#x}]' in text, 'the loop reads the id array from the game state')
        need(any(i.mnemonic == 'movsxd' and i.op_str.endswith(f'[r15 + {h("fleet_count_offset"):#x}]') for i in loop),
             'the loop bound is the game state\'s id count')
        need(h('fleet_registry_global_rva') in [image.rip(i) for i in window], 'ids resolve through the fleet registry')
        need(f'cmp dword ptr [rbx + {h("fleet_id_offset"):#x}], r8d' in text, "a resolved fleet's id field must match")
        need('call qword ptr [rax + 0x20]' in text and 'lea rcx, [rbx + 0x18]' in text, 'the validity virtual is slot 4 at +0x18')
        need(f'mov eax, dword ptr [rbx + {h("owner_offset"):#x}]' in text, 'the owner id is read from the fleet')
        need(int(weekly['country_registry_global_rva'], 16) in [image.rip(i) for i in window] and
             h('null_country_global_rva') in [image.rip(i) for i in window], 'the owner resolves in the country registry, else the null country')
        need(f'mov rax, qword ptr [rcx + {h("country_type_offset"):#x}]' in text and
             f'test byte ptr [rax + {h("type_flag_offset"):#x}], {h("type_flag_mask")}' in text, "the pair waits for the owner type's flag")
        flag_test = next(i for i in window if i.mnemonic == 'test' and i.op_str.startswith('byte ptr [rax + '))
        need(flag_test.address < navy and update < flag_test.address, 'the flag is tested between the update and the pair')
        access = [i for i in window if image.rip(i) == h('access_flag_rva') and i.mnemonic == 'mov' and i.op_str.startswith('byte ptr')]
        need(len(access) >= 2 and access[0].address < update and access[-1].address > growth,
             'the game state access byte is set before the update and restored after the pair')
        # The fleet class.
        vtable = h('fleet_vtable_rva')
        refs = image.rip_references(vtable)
        need(len(refs) == 1 and refs[0].mnemonic == 'lea', 'one constructor stores the fleet vtable')
        ctor = image.routine(image.enclosing(refs[0].address)[0])
        interface = next(image.rip(i) for i in ctor if i.mnemonic == 'lea' and image.rip(i) and
                         ctor[ctor.index(i) + 1].op_str == 'qword ptr [rcx + 0x18], rax')
        validity = image.qword(interface + 0x20)
        need([(i.mnemonic, i.op_str) for i in image.code(validity, 3)] == [('mov', 'al, 1'), ('ret', '')],
             "a CFleet's validity virtual answers true")
        need(image.qword(vtable) == int(s['fleet_deleting_destructor']['rva'], 16), "the fleet's slot 0 is its deleting destructor")
        dtor = image.code(int(s['fleet_deleting_destructor']['rva'], 16), s['fleet_deleting_destructor']['size'])
        need(any(i.op_str == f'edx, {h("fleet_size"):#x}' for i in dtor), 'the deleting destructor frees fleet_size bytes')
        report.update({'sites': {k: hex(v) for k, v in sites.items()}, 'constructor': hex(image.enclosing(refs[0].address)[0]),
                       'validity': hex(validity), 'interface_vtable': hex(interface)})
    except (Facts, StopIteration, KeyError) as fact:
        print(f'FAIL: {fact}')
        return 1
    report['verdict'] = 'every fact holds'
    if args.output:
        Path(args.output).write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f"{manifest['build_id']}: every fact holds; sites {report['sites']}")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
