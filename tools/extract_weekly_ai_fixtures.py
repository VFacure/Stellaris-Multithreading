"""Check the weekly-AI routines of one reviewed build and extract their fixture (Melchior, feature weekly_ai). Static.

    python tools/extract_weekly_ai_fixtures.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                               --output research/private/<id>
    python tools/extract_weekly_ai_fixtures.py ... --describe     print each routine's hash and decoded externals

The executable must match the manifest's SHA-256 and every routine its reviewed hash and external references. Then
the facts the gate relies on are read from the instructions themselves, so a wrong field in the manifest fails here:

- the country update tail-calls the planner (its only jump out), reads the human-player count at
  `human_players_offset`, looks its country up through `country_registry_global_rva` by the id at
  `ai_country_offset`, comparing the entry's id at `country_id_offset`;
- the engine's `is_ai` evaluator tests the same human-player count against zero;
- the date helpers subtract `date_epoch` and split the date into days of `hours_per_day` hours and years of 360 days;
- the AI's constructor stores the vtable `country_ai_vtable_rva`.

Writes <output>/weekly_ai_dates.bin (the date helpers, run unmodified by tests/weekly_ai_test.cpp). Never
redistribute fixtures; they are bytes of the locally installed game.
"""
import argparse
import hashlib
import json
from pathlib import Path

import capstone

from binary_query import Binary

ROUTINES = ('planner', 'country_update', 'date_helpers', 'is_ai_evaluator', 'country_ai_constructor')


def decode(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    digest = hashlib.sha256(code).hexdigest()
    instructions, externals, decoded = [], [], 0
    for ins in binary.cs.disasm(code, rva):
        decoded += ins.size
        instructions.append(ins)
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                externals.append(dict(kind='rip', offset=hex(ins.address - rva), target=hex(ins.address + ins.size + op.mem.disp)))
        if (ins.mnemonic == 'call' or ins.mnemonic.startswith('j')) and ins.operands and ins.operands[0].type == capstone.CS_OP_IMM:
            target = ins.operands[0].imm
            if not rva <= target < rva + size:
                externals.append(dict(kind='call' if ins.mnemonic == 'call' else 'jump', offset=hex(ins.address - rva), target=hex(target)))
    if decoded != size:
        raise SystemExit(f'{name}: decodes to {decoded} of {size} bytes')
    return code, digest, instructions, externals


def operand_texts(instructions):
    return [f'{i.mnemonic} {i.op_str}' for i in instructions]


def require(condition, what):
    if not condition:
        raise SystemExit(f'weekly_ai: {what}')


def disp(value):
    """A displacement as capstone prints it: decimal below 10, hex otherwise."""
    value = int(value, 16) if isinstance(value, str) else value
    return str(value) if value < 10 else hex(value)


def check_facts(binary, weekly, decoded):
    h = lambda key: int(weekly[key], 16)
    weekly = {k: (disp(v) if k.endswith('_offset') else v) for k, v in weekly.items()}
    planner = int(weekly['planner']['rva'], 16)
    _, _, update, update_ext = decoded['country_update']
    jumps = [e for e in update_ext if e['kind'] == 'jump']
    require(len(jumps) == 1 and int(jumps[0]['target'], 16) == planner, 'the country update must tail-call the planner, and only it')
    text = operand_texts(update)
    require(f'cmp dword ptr [rsi + {weekly["human_players_offset"]}], 0' in text, 'the country update tests the human-player count')
    require(any(t.endswith(f'[rcx + {weekly["ai_country_offset"]}]') and t.startswith('mov r8d') for t in text),
            'the country update reads its country id at ai_country_offset')
    # The lookup's own load: the first instruction that loads rdx RIP-relatively, which the index check then uses.
    loads = [i for i in update if i.mnemonic == 'mov' and i.op_str.startswith('rdx, qword ptr [rip')]
    require(loads and loads[0].address + loads[0].size + loads[0].operands[1].mem.disp == h('country_registry_global_rva'),
            'the country update loads the country registry global for its lookup')
    require(f'cmp dword ptr [rcx + {weekly["country_id_offset"]}], r8d' in text, 'the registry entry is matched by its full id')
    require(f'cmp eax, dword ptr [rdx + {weekly["registry_count_offset"]}]' in text and
            f'mov rax, qword ptr [rdx + {weekly["registry_entries_offset"]}]' in text and
            f'mov rcx, qword ptr [rax + rcx*8 + {weekly["registry_entry_object_offset"]}]' in text and
            weekly['registry_entry_stride'] == 16 and 'add rcx, rcx' in text,
            'the registry layout (count, entries, 16-byte entries, object) is the one the update inlines')
    evidence = {k: int(v, 16) for k, v in weekly['evidence'].items() if k.endswith('_rva')}
    first = lambda rva: next(binary.cs.disasm(binary.read(rva, 16), rva))
    call = first(evidence['tick_call_rva'])
    require(call.op_str.startswith('rcx, qword ptr [rip') and call.address + call.size + call.operands[1].mem.disp ==
            h('game_state_global_rva'), 'the game loop loads the game-state global for the tick')
    after = first(call.address + call.size)
    require(after.mnemonic == 'call', 'the game loop calls the tick with the game state')
    pointer, advance = first(evidence['date_pointer_rva']), first(evidence['date_advance_rva'])
    require(f'{pointer.mnemonic} {pointer.op_str}' == f'lea rdi, [rsi + {weekly["date_offset"]}]', 'the tick takes the date at date_offset')
    require(f'{advance.mnemonic} {advance.op_str}' == f'add dword ptr [rdi], {hex(weekly["hours_per_day"])}',
            'the tick advances the date by one day of hours')
    _, _, evaluator, _ = decoded['is_ai_evaluator']
    require(f'cmp dword ptr [rax + {weekly["human_players_offset"]}], 0' in operand_texts(evaluator),
            'the is_ai evaluator tests the same human-player count')
    _, _, dates, _ = decoded['date_helpers']
    dtext = operand_texts(dates)
    require(f'sub edx, {hex(weekly["date_epoch"])}' in dtext, 'the date helpers subtract the epoch')
    require('mov eax, 0x2aaaaaab' in dtext and weekly['hours_per_day'] == 24, 'the date helpers divide hours by 24')
    require('imul eax, edx, 0x168' in dtext, 'the date helpers use 360-day years')
    base = int(weekly['date_helpers']['rva'], 16)
    for key in ('day_of_week_rva', 'absolute_day_rva'):
        require(base <= h(key) < base + weekly['date_helpers']['size'], f'{key} lies inside the date helpers')
    require(any(i.address == h('day_of_week_rva') for i in dates) and any(i.address == h('absolute_day_rva') for i in dates),
            'both date entries are instruction boundaries')
    _, _, ctor, ctor_ext = decoded['country_ai_constructor']
    require(any(e['kind'] == 'rip' and int(e['target'], 16) == h('country_ai_vtable_rva') for e in ctor_ext),
            'the AI constructor stores the country-AI vtable')
    vtable = binary.read(h('country_ai_vtable_rva') + 8 * 8, 8)
    image_base = binary.pe.OPTIONAL_HEADER.ImageBase
    require(int.from_bytes(vtable, 'little') - image_base == int(weekly['country_update']['rva'], 16),
            'the country-AI vtable slot 8 (+0x40, the update the AI functor calls) is the country update')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--describe', action='store_true')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as exc:
        parser.exit(2, f'{exc}\n')
    weekly = manifest.get('weekly_ai')
    if not weekly:
        parser.exit(3, f'{manifest["build_id"]} has no weekly_ai section\n')
    decoded = {}
    for name in ROUTINES:
        code, digest, instructions, externals = decode(binary, name, weekly[name])
        if args.describe:
            print(json.dumps(dict(name=name, sha256=digest, externals=externals)))
            continue
        if digest != weekly[name]['sha256']:
            raise SystemExit(f'{name}: bytes do not match the reviewed hash')
        if externals != weekly[name]['externals']:
            raise SystemExit(f'{name}: external references differ from the manifest')
        decoded[name] = (code, digest, instructions, externals)
    if args.describe:
        return
    check_facts(binary, weekly, decoded)
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
        target = args.output / 'weekly_ai_dates.bin'
        code = decoded['date_helpers'][0]
        target.write_bytes(code)
        print(f'{target}: {len(code)} bytes, sha256 {hashlib.sha256(code).hexdigest()}')
    print('weekly_ai: routines and structural facts match the manifest')


if __name__ == '__main__':
    main()
