"""The subsystem clock's phase map: where its spans go (research/Phase Clock.md). Static only; the game is never launched.

    python tools/phase_map.py --manifest research/builds/<id>/manifest.json [--exe <stellaris.exe>] --discover --output <report.json>
    python tools/phase_map.py --manifest research/builds/<id>/manifest.json [--exe <stellaris.exe>] --verify
    python tools/phase_map.py --manifest research/builds/<id>/manifest.json [--exe <stellaris.exe>] --fixture --output research/private/<id>

A phase is one engine routine and every direct call (E8 rel32) of it in the executable. A span times one call, either
at the routine's entry, or, when a feature already hooks that entry, at each call site (each site's caller is
hash-checked too). Each phase is found from routines the manifest already reviews, by these rules:

- tick, tick/micro, tick/day, tick/month, tick/year: the turn tick (tick_batch.turn_tick) and the four updates it
  calls (render_cap.micro_update, pulse_spread.daily_update, phase_map.monthly_update, pulse_spread.yearly_update).
  The monthly update is reviewed in this section, and it must be one of the turn tick's direct callees.
- tick/ai: the turn tick's one direct callee that itself calls the country AI constructor
  (weekly_ai.country_ai_constructor): the AI update the tick runs at its AI sub-tick.
- day/countries, day/country_pulses, day/jobs: country_write_watch.daily_update, pulse_spread.daily_callee and
  weekly_jobs.daily_jobs, each called by the daily update.
- day/fleets, day/wars, day/galactic_community: the daily update's one direct callee whose own instructions load the
  engine's source-file string fleet.cpp, war.cpp or galactic_community.cpp.
- parallel_for: the engine's parallel-for run-and-wait routine: the last direct call made by at least 16 of the daily
  update's direct callees (its parallel-for launchers), and by more than twice as many as any other routine.
- modifiers/flush, script/events, fleets/paths, textures, save: colony_monthly_batch.flush,
  script_watch.event_trigger, path_cache.request, asset_read_ahead.texture_load and save_sections.writer.
- frame/idler, frame/gui: slots +0x58 and +0x110 of the in-game idler's vtable (the section's `idler_vtable_rva`): the
  idler's frame and its per-frame routine, which calls CheckTick (tick_batch.check_tick) directly, once. Both are
  reached through the vtable only.
- frame/draw: the one routine RenderFrame (render_cap.render_frame) calls: the framework's draw of a frame, run once per
  drawn frame. RenderFrame itself is not a phase: the tick asks it about 225,000 times a game day whether a frame is due.

--discover writes a report from those rules; the manifest's `phase_map` section is written by hand from it.
--verify checks that section against the executable: every routine's bytes, every site's call, and that the sites are
every direct call of the routine. --fixture writes phase_map.bin for tests/phase_map_test.cpp.
"""
import argparse
import hashlib
import json
import re
import struct
from collections import Counter
from pathlib import Path

# The subsystem each phase's own time counts toward (research/Latency Budget.md, plus `countries and diplomacy` and
# `worker waits`), and `frame`: the main thread's time outside `tick`. The manifests' phase_map sections must agree, and
# the reader groups by it (import this; the module loads no engine tools until a mode runs).
SUBSYSTEM_OF = {
    'tick': 'other', 'tick/micro': 'fleets, movement and pathing', 'tick/ai': 'AI planning', 'tick/day': 'other',
    'day/countries': 'countries and diplomacy', 'day/country_pulses': 'scripts, triggers and events',
    'day/jobs': 'pops and jobs', 'day/fleets': 'fleets, movement and pathing', 'day/wars': 'countries and diplomacy',
    'day/galactic_community': 'countries and diplomacy', 'tick/month': 'other', 'tick/year': 'other',
    'parallel_for': 'worker waits', 'modifiers/flush': 'modifiers and their cascade',
    'script/events': 'scripts, triggers and events', 'fleets/paths': 'fleets, movement and pathing',
    'textures': 'texture loads', 'save': 'saving', 'frame/idler': 'GUI and outliner', 'frame/gui': 'GUI and outliner',
    'frame/draw': 'drawing', 'frame': 'GUI and outliner',
}
# Columns the clock's CSV writes for itself (outside: time with no span open), and `frame`: no phase may take one.
RESERVED = ('outside', 'total', 'cpu', 'wait', 'clock', 'day', 'frame')

DEFAULT_EXE = r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe'
# Phase -> the manifest routine it is (dotted path), for the phases that are reviewed routines already.
REVIEWED = {
    'tick': 'tick_batch.turn_tick',
    'tick/micro': 'render_cap.micro_update',
    'tick/day': 'pulse_spread.daily_update',
    'tick/month': 'phase_map.monthly_update',
    'tick/year': 'pulse_spread.yearly_update',
    'day/countries': 'country_write_watch.daily_update',
    'day/country_pulses': 'pulse_spread.daily_callee',
    'day/jobs': 'weekly_jobs.daily_jobs',
    'modifiers/flush': 'colony_monthly_batch.flush',
    'script/events': 'script_watch.event_trigger',
    'fleets/paths': 'path_cache.request',
    'textures': 'asset_read_ahead.texture_load',
    'save': 'save_sections.writer',
}
SOURCE_FILES = {'day/fleets': 'fleet.cpp', 'day/wars': 'war.cpp', 'day/galactic_community': 'galactic_community.cpp'}
ORDER = ('tick', 'tick/micro', 'tick/ai', 'tick/day', 'day/countries', 'day/country_pulses', 'day/jobs', 'day/fleets',
         'day/wars', 'day/galactic_community', 'tick/month', 'tick/year', 'parallel_for', 'modifiers/flush',
         'script/events', 'fleets/paths', 'textures', 'save', 'frame/idler', 'frame/gui', 'frame/draw')
LAUNCHERS = 16
MAGIC = b'SMTPHM01'
# The in-game idler's vtable slots: its frame and its per-frame routine.
FRAME_SLOT, PER_FRAME_SLOT = 0x58, 0x110


def entry_owners(manifest, rva):
    """The features that detour the routine at `rva` at its entry (tools/hook_overlaps.py's HOOKS), comma-joined."""
    from hook_overlaps import HOOKS, resolve, routine_rva
    owners = set()
    for features, path in HOOKS:
        try:
            values = resolve(manifest, path)
        except KeyError:
            continue   # a section this build's manifest does not have
        if any(routine_rva(value) == rva for _, value in values):
            owners.update(f for f in features if f != 'heap_guards')
    return ', '.join(sorted(owners))


def routine_at(manifest, path):
    node = manifest
    for part in path.split('.'):
        node = node[part]
    return int(node['rva'], 16)


def idler_routines(binary, manifest, code):
    """The in-game idler's frame and per-frame routine: slots FRAME_SLOT and PER_FRAME_SLOT of the vtable at the
    section's idler_vtable_rva. The per-frame routine must call CheckTick (tick_batch.check_tick) directly, once."""
    held = manifest.get('phase_map', {}).get('idler_vtable_rva')
    if not held:
        raise SystemExit('frame/idler: the phase_map section needs idler_vtable_rva, the in-game idler\'s vtable')
    vtable, image = int(held, 16), binary.pe.OPTIONAL_HEADER.ImageBase
    frame, per_frame = (struct.unpack('<Q', binary.read(vtable + slot, 8))[0] - image for slot in (FRAME_SLOT, PER_FRAME_SLOT))
    check_tick = routine_at(manifest, 'tick_batch.check_tick')
    count = [target for _, target in code.callees(per_frame)].count(check_tick)
    if count != 1:
        raise SystemExit(f'frame/gui: the idler\'s per-frame routine {per_frame:#x} calls CheckTick {count} times (expected 1)')
    return frame, per_frame


def describe(binary, rva):
    begin, end = binary.enclosing(rva)
    if begin != rva:
        raise SystemExit(f'{rva:#x} is not the start of an unwind-described routine')
    code = binary.read(begin, end - begin)
    return dict(rva=hex(begin), size=end - begin, sha256=hashlib.sha256(code).hexdigest())


def direct_calls(binary, text_rva, text):
    """Every E8 rel32 and E9 rel32 in .text that decodes as such at an instruction boundary of its routine, by target."""
    calls, jumps = {}, {}
    for m in re.finditer(rb'[\xe8\xe9]', text):
        at = m.start()
        if at + 5 > len(text):
            continue
        site = text_rva + at
        target = site + 5 + struct.unpack_from('<i', text, at + 1)[0]
        (calls if text[at] == 0xe8 else jumps).setdefault(target, []).append(site)
    return calls, jumps


class Code:
    """Instruction boundaries per routine, decoded once."""
    def __init__(self, binary):
        self.binary, self.cache = binary, {}

    def instructions(self, rva):
        found = self.binary.enclosing(rva)
        if not found:
            return []   # outside every unwind-described routine (an import thunk or data)
        begin, end = found
        if begin not in self.cache:
            self.cache[begin] = list(self.binary.cs.disasm(self.binary.read(begin, end - begin), begin))
        return self.cache[begin]

    def real_sites(self, candidates, mnemonic, target):
        import capstone
        out = []
        for site in candidates:
            if not self.binary.enclosing(site):
                continue
            for ins in self.instructions(site):
                if ins.address == site:
                    if ins.mnemonic == mnemonic and ins.operands and ins.operands[0].type == capstone.CS_OP_IMM \
                            and ins.operands[0].imm == target and ins.size == 5:
                        out.append(site)
                    break
        return sorted(out)

    def callees(self, rva):
        import capstone
        found = self.binary.enclosing(rva)
        if not found:
            return []
        begin, end = found
        out = []
        for ins in self.instructions(rva):
            if ins.mnemonic == 'call' and ins.operands and ins.operands[0].type == capstone.CS_OP_IMM:
                target = ins.operands[0].imm
                if not begin <= target < end:
                    out.append((ins.address, target))
        return out


def source_files(binary):
    """Routine start -> the engine source-file names (`*.cpp`) its own instructions load."""
    by_routine = {}
    for ref in binary.refs(r'[.]cpp$'):
        if ref['function']:
            name = ref['string'].replace(chr(92), '/').split('/')[-1]
            by_routine.setdefault(int(ref['function'][0], 16), set()).add(name)
    return by_routine


def discover(binary, manifest):
    from code_patches import text_section
    text_rva, text = text_section(binary)
    calls, jumps = direct_calls(binary, text_rva, text)
    code = Code(binary)
    found = {name: routine_at(manifest, path) for name, path in REVIEWED.items()}
    found['frame/idler'], found['frame/gui'] = idler_routines(binary, manifest, code)
    tick, day = found['tick'], found['tick/day']
    # The monthly update, reviewed in this section: one of the turn tick's direct callees.
    if found['tick/month'] not in {target for _, target in code.callees(tick)}:
        raise SystemExit('tick/month: phase_map.monthly_update is not a direct callee of the turn tick')
    # The AI update: the turn tick's one callee that calls the country AI constructor.
    constructor = routine_at(manifest, 'weekly_ai.country_ai_constructor')
    ai = {target for _, target in code.callees(tick) if any(t == constructor for _, t in code.callees(target))}
    if len(ai) != 1:
        raise SystemExit(f'tick/ai: {len(ai)} callees of the turn tick call the country AI constructor (expected 1)')
    found['tick/ai'] = ai.pop()
    # The daily update's callees named by their source file.
    files = source_files(binary)
    day_callees = {target for _, target in code.callees(day)}
    for name, source in SOURCE_FILES.items():
        match = sorted(t for t in day_callees if source in files.get(t, ()))
        if len(match) != 1:
            raise SystemExit(f'{name}: {len(match)} callees of the daily update load {source} (expected 1)')
        found[name] = match[0]
    # The parallel-for run-and-wait: the last direct call of at least LAUNCHERS of the daily update's callees.
    last = Counter()
    for target in day_callees:
        made = code.callees(target)
        if made:
            last[made[-1][1]] += 1
    ranked = last.most_common(2)
    if not ranked or ranked[0][1] < LAUNCHERS or (len(ranked) > 1 and ranked[0][1] <= 2 * ranked[1][1]):
        raise SystemExit(f'parallel_for: no routine ends {LAUNCHERS} or more of the daily update\'s callees and twice '
                         f'as many as any other ({[(hex(t), n) for t, n in ranked]})')
    found['parallel_for'] = ranked[0][0]
    # The draw: RenderFrame's one direct callee.
    draws = {target for _, target in code.callees(routine_at(manifest, 'render_cap.render_frame'))}
    if len(draws) != 1:
        raise SystemExit(f'frame/draw: RenderFrame makes {len(draws)} direct calls (expected 1)')
    found['frame/draw'] = draws.pop()
    phases = []
    for name in ORDER:
        rva = found[name]
        sites = code.real_sites(calls.get(rva, []), 'call', rva)
        tails = code.real_sites(jumps.get(rva, []), 'jmp', rva)
        phases.append(dict(name=name, routine=describe(binary, rva), entry_owner=entry_owners(manifest, rva),
                           sites=[dict(rva=hex(s), caller=describe(binary, binary.enclosing(s)[0])) for s in sites],
                           tail_calls=[hex(t) for t in tails]))
    return phases


def verify(binary, manifest):
    """The manifest's phase_map against the executable. Returns the phases with their decoded facts."""
    section = manifest.get('phase_map')
    if not section:
        raise SystemExit(f'{manifest["build_id"]} has no phase_map section')
    discovered = {p['name']: p for p in discover(binary, manifest)}
    names = [p['name'] for p in section['phases']]
    if set(names) & set(RESERVED):
        raise SystemExit(f'phase_map: {sorted(set(names) & set(RESERVED))} are columns the clock writes for itself')
    if names != list(ORDER):
        raise SystemExit(f'phase_map: the phases must be {list(ORDER)} in that order')
    for phase in section['phases']:
        want = discovered[phase['name']]
        if {k: phase['routine'][k] for k in ('rva', 'size', 'sha256')} != want['routine']:
            raise SystemExit(f'phase_map {phase["name"]}: the routine differs from discovery {want["routine"]}')
        sites = [dict(rva=s['rva'], caller={k: s['caller'][k] for k in ('rva', 'size', 'sha256')}) for s in phase['sites']]
        if sites != want['sites']:
            raise SystemExit(f'phase_map {phase["name"]}: the sites must be every direct call of the routine, '
                             f'with their callers: {[s["rva"] for s in want["sites"]]}')
        if phase.get('entry_owner') != want['entry_owner']:
            raise SystemExit(f'phase_map {phase["name"]}: entry_owner must be "{want["entry_owner"]}" (tools/hook_overlaps.py)')
        if phase.get('tail_calls', []) != want['tail_calls']:
            raise SystemExit(f'phase_map {phase["name"]}: tail calls {want["tail_calls"]}')
        if not isinstance(phase.get('calls_per_day'), int) or phase['calls_per_day'] <= 0:
            raise SystemExit(f'phase_map {phase["name"]}: calls_per_day must be a positive estimate')
        if phase.get('subsystem') != SUBSYSTEM_OF[phase['name']]:
            raise SystemExit(f'phase_map {phase["name"]}: the subsystem must be "{SUBSYSTEM_OF[phase["name"]]}" (SUBSYSTEM_OF)')
    return section['phases']


def fixture(binary, manifest, output):
    """phase_map.bin: MAGIC; routine count; per routine (rva, size, then its bytes). Every phase routine and every
    caller, once each, in RVA order."""
    phases = verify(binary, manifest)
    routines = {}
    for phase in phases:
        routines[int(phase['routine']['rva'], 16)] = phase['routine']['size']
        for site in phase['sites']:
            routines[int(site['caller']['rva'], 16)] = site['caller']['size']
    data = bytearray(MAGIC) + struct.pack('<I', len(routines))
    for rva in sorted(routines):
        code = binary.read(rva, routines[rva])
        data += struct.pack('<II', rva, len(code)) + code
    output.mkdir(parents=True, exist_ok=True)
    (output / 'phase_map.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='phase_map.bin', routines=len(routines), sha256=hashlib.sha256(data).hexdigest())
    (output / 'phase_map_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Wrote phase_map.bin ({len(routines)} routines); game was not launched')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=DEFAULT_EXE)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--discover', action='store_true')
    mode.add_argument('--verify', action='store_true')
    mode.add_argument('--fixture', action='store_true')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    from binary_query import Binary
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.discover:
        phases = discover(binary, manifest)
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='discovery report, not a manifest', phases=phases)
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
        for p in phases:
            print(f'{p["name"]:24s} {p["routine"]["rva"]:>10s} {p["routine"]["size"]:6d}  sites {len(p["sites"]):3d}'
                  f'  tail calls {len(p["tail_calls"])}  entry hooked by: {p["entry_owner"] or "-"}')
    elif args.verify:
        phases = verify(binary, manifest)
        print(f'phase_map: {len(phases)} phases and {sum(len(p["sites"]) for p in phases)} sites match the executable')
    else:
        if not args.output:
            parser.error('--fixture needs --output')
        fixture(binary, manifest, args.output)


if __name__ == '__main__':
    main()
