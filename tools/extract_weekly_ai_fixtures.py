"""Check the weekly-AI and weekly-jobs routines of one reviewed build and extract their fixtures (Melchior, features
weekly_ai and weekly_jobs). Static.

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
- the AI's constructor stores the vtable `country_ai_vtable_rva`;
- the engine's `is_at_war` evaluator tests the war count at `at_war_offset` against zero, after the same
  scope-to-country call as `is_ai`.

For weekly_jobs (when the manifest has the section):

- the daily job pass reads the colony manager only at `manager_ids_offset` (the list) and `manager_count_offset`, and
  calls only the job driver; the daily root calls the pass with the colony manager and run flag 1;
- the job driver looks colonies up in `colony_registry_global_rva` with the id at `colony_id_offset`, in the shared
  registry layout, and ends by clearing each colony's jobs-dirty bit;
- the host resolver dispatches on the handle's type byte to the two `hosts` registries, ids and interfaces as listed;
- the job collector resolves a colony's owner the same way: handle at `colony_host_offset`, the host resolver, the
  virtual at `owner_slot_offset`, then the country registry.

Writes <output>/weekly_ai_dates.bin (the date helpers), <output>/weekly_ai_at_war.bin (the is_at_war evaluator) and
<output>/weekly_jobs.bin (the daily job pass, then the host resolver), run unmodified by tests/weekly_ai_test.cpp and
tests/weekly_jobs_test.cpp. Never redistribute fixtures; they are bytes of the locally installed game.
"""
import argparse
import hashlib
import json
from pathlib import Path

import capstone

from binary_query import Binary

ROUTINES = ('planner', 'country_update', 'date_helpers', 'is_ai_evaluator', 'country_ai_constructor', 'at_war_evaluator')
JOB_ROUTINES = ('daily_jobs', 'job_driver', 'host_resolver')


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
    _, _, war, war_ext = decoded['at_war_evaluator']
    wtext = operand_texts(war)
    require(f'cmp dword ptr [rax + {weekly["at_war_offset"]}], 0' in wtext and 'setne al' in wtext,
            'the is_at_war evaluator tests the war count at at_war_offset against zero')
    _, _, _, ai_ext = decoded['is_ai_evaluator']
    scope = lambda ext: [e['target'] for e in ext if e['kind'] == 'call']
    require(len(scope(war_ext)) == 1 and scope(war_ext) == scope(ai_ext),
            'is_at_war reaches its country through the same scope call as is_ai')


def check_jobs(binary, weekly, jobs, decoded):
    """The weekly_jobs facts, read from the instructions (see the module docstring)."""
    w = {k: (disp(v) if k.endswith('_offset') else v) for k, v in weekly.items()}
    j = {k: (disp(v) if k.endswith('_offset') else v) for k, v in jobs.items()}
    rva = lambda value: int(value, 16)
    first = lambda at: next(binary.cs.disasm(binary.read(at, 16), at))
    _, _, daily, daily_ext = decoded['daily_jobs']
    require({rva(e['target']) for e in daily_ext if e['kind'] in ('call', 'jump')} == {rva(jobs['job_driver']['rva'])},
            'the daily job pass calls the job driver and nothing else')
    # The manager arrives in rcx and is kept in rbx; every memory read through either is one of the two list fields
    # (an lea computes an address and reads nothing).
    operands = {i.op_str.split('[', 1)[1].split(']', 1)[0] for i in daily
                if i.mnemonic != 'lea' and ('[rcx' in i.op_str or '[rbx' in i.op_str)}
    fields = {f'{r} + {j[k]}' for r in ('rcx', 'rbx') for k in ('manager_ids_offset', 'manager_count_offset')}
    require(operands and operands <= fields, f'the daily job pass reads the manager only at the list fields: {sorted(operands)}')
    text = operand_texts(daily)
    require(f'mov r9, qword ptr [rcx + {j["manager_ids_offset"]}]' in text and
            f'movsxd rax, dword ptr [rcx + {j["manager_count_offset"]}]' in text, 'the pass loads the list and its count')
    evidence = {k: rva(v) for k, v in jobs['evidence'].items() if k.endswith('_rva')}
    call = first(evidence['daily_call_rva'])
    require(call.mnemonic == 'call' and call.operands[0].imm == rva(jobs['daily_jobs']['rva']),
            'the daily root calls the daily job pass')
    span = binary.enclosing(evidence['daily_call_rva'])
    require(span is not None and span[0] == evidence['daily_root_rva'], 'that call lies in CGameState::DailyUpdate')
    before = operand_texts(binary.cs.disasm(binary.read(evidence['daily_call_rva'] - 16, 16), evidence['daily_call_rva'] - 16))
    require('mov dl, 1' in before and any(t.startswith('lea rcx, [r14 + ') for t in before),
            'the daily root passes the colony manager and run flag 1')
    _, _, driver, driver_ext = decoded['job_driver']
    dtext = operand_texts(driver)
    require(any(e['kind'] == 'rip' and rva(e['target']) == rva(jobs['colony_registry_global_rva']) for e in driver_ext),
            'the job driver loads the colony registry')
    require(f'cmp dword ptr [rbx + {j["colony_id_offset"]}], ecx' in dtext, 'the driver matches a colony by its id')
    require(f'cmp eax, dword ptr [rbx + {w["registry_count_offset"]}]' in dtext and
            f'mov rbx, qword ptr [rbx + {w["registry_entries_offset"]}]' in dtext and
            f'mov rbx, qword ptr [rbx + rax*8 + {w["registry_entry_object_offset"]}]' in dtext,
            'the colony registry has the shared registry layout')
    require(jobs['jobs_dirty_bit'] == '0x10' and 'and ecx, 0xffffffef' in dtext and
            f'mov dword ptr [rbx + {disp(jobs["jobs_dirty_offset"])}], ecx' in dtext,
            "the driver ends by clearing each colony's jobs-dirty bit")
    _, _, resolver, resolver_ext = decoded['host_resolver']
    rtext = operand_texts(resolver)
    rips = [rva(e['target']) for e in resolver_ext if e['kind'] == 'rip']
    hosts = jobs['hosts']
    # In the code: the other-type registry and its placeholder, then the type-0 registry and its placeholder.
    require(len(rips) == 4 and rips[0] == rva(hosts[1]['registry_global_rva']) and rips[2] == rva(hosts[0]['registry_global_rva']),
            "the resolver's two registries, in its order")
    require('movsx rax, al' in rtext and 'add rax, 1' in rtext and 'cmp rax, 1' in rtext,
            'the resolver dispatches on the signed type byte: -1, 0, every other')
    compare = next(i for i, ins in enumerate(resolver) if f'{ins.mnemonic} {ins.op_str}' == 'cmp rax, 1')
    branch = resolver[compare + 1]
    require(branch.mnemonic == 'je', 'type 0 branches right after the compare')
    landing = next(ins for ins in resolver if ins.address == branch.operands[0].imm)
    require(landing.address + landing.size + landing.operands[1].mem.disp == rva(hosts[0]['registry_global_rva']),
            'type 0 selects hosts[0]')
    # Each branch on its own: the other-type path runs from the branch to the type-0 landing, the type-0 path after it.
    paths = (operand_texts(ins for ins in resolver if ins.address >= landing.address),
             operand_texts(ins for ins in resolver if branch.address < ins.address < landing.address))
    for host, path in zip(hosts, paths):
        require(f'cmp dword ptr [rax + {disp(host["id_offset"])}], ecx' in path and
                f'lea rcx, [rax + {disp(host["interface_offset"])}]' in path, "each host's id and interface offsets, in its own branch")
    owner = list(binary.cs.disasm(binary.read(evidence['owner_call_rva'], 0x40), evidence['owner_call_rva']))[:12]
    otext = operand_texts(owner)
    resolve = next((i for i, ins in enumerate(owner) if ins.mnemonic == 'call'), None)
    require(otext[0] == f'mov rcx, qword ptr [rsi + {j["colony_host_offset"]}]' and resolve is not None and
            owner[resolve].operands[0].imm == rva(jobs['host_resolver']['rva']),
            "the job collector resolves the colony's host handle with the host resolver")
    # The resolver's result is the interface: its vtable's owner slot is called with the interface as `this`.
    getter = otext[resolve + 1:]
    require(getter[:5] == ['lea rdx, [rbp - 9]', 'mov rcx, qword ptr [rax]',
                           f'mov r8, qword ptr [rcx + {j["owner_slot_offset"]}]', 'mov rcx, rax', 'call r8'],
            "the collector calls the interface's owner slot with a scratch id")
    load = next(ins for ins in owner[resolve + 6:] if ins.op_str.startswith('rdx, qword ptr [rip'))
    require(load.address + load.size + load.operands[1].mem.disp == rva(weekly['country_registry_global_rva']) and
            'mov r8d, dword ptr [rax]' in otext[resolve + 6:],
            "the getter's result points at the owner id, looked up in the country registry")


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
    jobs = manifest.get('weekly_jobs')
    decoded = {}
    for name in ROUTINES + (JOB_ROUTINES if jobs else ()):
        reviewed = (jobs if name in JOB_ROUTINES else weekly)[name]
        code, digest, instructions, externals = decode(binary, name, reviewed)
        if args.describe:
            print(json.dumps(dict(name=name, sha256=digest, externals=externals)))
            continue
        if digest != reviewed['sha256']:
            raise SystemExit(f'{name}: bytes do not match the reviewed hash')
        if externals != reviewed['externals']:
            raise SystemExit(f'{name}: external references differ from the manifest')
        decoded[name] = (code, digest, instructions, externals)
    if args.describe:
        return
    check_facts(binary, weekly, decoded)
    if jobs:
        check_jobs(binary, weekly, jobs, decoded)
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
        fixtures = [('weekly_ai_dates.bin', decoded['date_helpers'][0]),
                    ('weekly_ai_at_war.bin', decoded['at_war_evaluator'][0])]
        if jobs:
            fixtures.append(('weekly_jobs.bin', decoded['daily_jobs'][0] + decoded['host_resolver'][0]))
        for name, code in fixtures:
            target = args.output / name
            target.write_bytes(code)
            print(f'{target}: {len(code)} bytes, sha256 {hashlib.sha256(code).hexdigest()}')
    print('weekly_ai' + (' and weekly_jobs' if jobs else '') + ': routines and structural facts match the manifest')


if __name__ == '__main__':
    main()
