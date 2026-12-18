"""Port the project to a new Stellaris executable (a game update) in one command. Static only; never starts the game.

    python tools/port_new_build.py --new-exe <stellaris.exe> --version 4.6.1 [--label "<game label>"]
        [--old-build 4_6_0_6b23d65a] [--old-exe <previous stellaris.exe>]
        [--fixtures] [--adapters] [--build --lock-file <path>] [--suite]

What it does, in order:
 1. Hashes and inventories the new executable; the build id is <version with underscores>_<first 8 hex of its SHA-256>.
    Creates research/builds/<id>/ and research/private/<id>/.
 2. Maps every routine of the previous build to the new one (tools/build_map.py: equal masked instruction shapes) and
    every global, vtable and leaf routine through the references of the paired code.
 3. Writes a DRAFT manifest, research/builds/<id>/manifest.json: every address of the previous manifest translated,
    every routine's size and SHA-256 re-read from the new executable, every patched window's original bytes re-read.
    Struct offsets and constants are kept: an update that changes a layout shows up in the routines that use it.
 4. Writes research/builds/<id>/port_report.json and port_report.md (the routine diffs, which are the game's instructions,
    go to research/private/<id>/routine_diffs.md): per manifest section and per feature, whether every
    address is a unique match (`unique`), something must be reviewed (`review`: the reason and the addresses), or a
    routine changed (`changed`). A feature that is not `unique` is set to `disabled` in the draft, with the reason.
 5. --fixtures: runs every feature tool's fixture mode against the new executable and the draft. Each tool refuses
    unless the routine bytes and their external references match the draft, so this is the per-feature check.
 6. --adapters: regenerates src/adapters (tools/generate_build_adapters.py).
 7. --build: tools/build.ps1 into build-merged, holding --lock-file while it compiles (created, then removed).
 8. --suite: tools/test.ps1 for the new build, writing research/private/<id>/validation_build-merged.json.

The draft is only a draft: a person reviews every `review` and `changed` row, and every feature tool's discovery mode,
before a feature's state is raised. The previous build's executable is needed for step 2; the loader keeps a copy of
each supported executable in Documents\\Paradox Interactive\\Stellaris\\stellaris_mt_exe_archive (see
docs/dev/VERSION_MAINTENANCE.md).
"""
from __future__ import annotations

import argparse
import copy
import ctypes
import hashlib
import json
import re
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_map  # noqa: E402
import defines_map  # noqa: E402
from extract_test_kernels import externals  # noqa: E402  (the decoder every feature tool checks references with)

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)

ROOT = Path(__file__).resolve().parents[1]
ADDRESS_FLOOR = 0x100000          # every address in a manifest is at or above it; offsets and constants are below
HEX = re.compile(r'0x[0-9a-f]+')
ARCHIVE = Path.home() / 'Documents' / 'Paradox Interactive' / 'Stellaris' / 'stellaris_mt_exe_archive'

# The manifest sections each feature reads (beyond its own section of the same name). A feature is `unique` only when
# all of them are.
FEATURE_SECTIONS = {
    'byte_compare': ['routines'], 'string_equal': ['routines'], 'economic_batch': ['routines'],
    'task_context': ['routines'], 'task_trace': ['routines', 'trace'], 'modifier_scratch': ['routines'],
    'resource_scale': ['routines'], 'define_tuning': ['defines'], 'fleet_trace': ['fleet_trace'],
    'weekly_ai': ['weekly_ai'], 'fleet_parallel_grain': ['code_patches'], 'combat_no_copy': ['code_patches'],
    'ai_war_distance': ['code_patches'], 'ai_survey_monthly': ['code_patches'],
    'render_cap': ['render_cap'], 'weekly_jobs': ['weekly_jobs', 'weekly_ai'],
    'research_cadence': ['research_cadence', 'weekly_ai', 'game_epoch'],
    'country_write_watch': ['country_write_watch', 'weekly_ai', 'mimalloc_heap', 'save_sections'],
    'combat_skip_empty': ['combat_skip_empty'], 'fleet_power_cache': ['fleet_power_cache', 'weekly_ai'],
    'mega_afford_cache': ['mega_afford_cache'], 'save_fast_writer': ['save_writer'], 'tick_batch': ['tick_batch'],
    'fleet_upgrade_cache': ['fleet_upgrade_cache', 'weekly_ai'],
    'fleet_reinforce_throttle': ['fleet_reinforce_throttle', 'weekly_ai'], 'save_fast_format': ['save_format'],
    'tooltip_cache': ['tooltip_cache', 'weekly_ai'],
    'modifier_cascade_gate': ['modifier_cascade_gate'],
    'cursor_path_cache': ['cursor_path_cache', 'weekly_ai'],
    'mimalloc_heap': ['mimalloc_heap'], 'freed_block_guard': ['mimalloc_heap'],
    'colony_monthly_batch': ['colony_monthly_batch'], 'ship_exp_idle': ['ship_daily', 'weekly_ai'],
    'ai_ship_regen_weekly': ['ship_daily', 'weekly_ai'], 'fleet_hibernate': ['fleet_hibernate', 'ship_daily', 'weekly_ai'],
    'map_end_guard': ['map_end_guard'], 'isqrt_exact': ['isqrt_exact'], 'resource_table_memo': ['resource_table_memo'], 'asset_read_ahead': ['asset_read_ahead'], 'script_watch': ['script_watch'], 'modifier_scan': ['modifier_scan'],
    # War fronts read the ship daily layout's fleet registry and combat record and the logistics layout's system chain.
    'war_front_cadence': ['weekly_ai', 'ship_daily', 'logistics_class_cache'],
    'modifier_coalesce': ['modifier_cascade_gate', 'weekly_ai', 'game_epoch'], 'flag_simd': ['flag_scan'],
    'ai_weight_cache': ['ai_weight_cache', 'weekly_ai'],
    'logistics_class_cache': ['logistics_class_cache', 'weekly_ai'],
    'path_day_cache': ['path_cache', 'weekly_ai'], 'cursor_eta_throttle': ['path_cache', 'weekly_ai'],
    'route_line_throttle': ['path_cache', 'weekly_ai'], 'path_keep_days': ['path_cache', 'weekly_ai'],
    'ai_unmet_monthly': ['weekly_ai'], 'rule_cache': ['ai_update_caches', 'ai_weight_cache', 'weekly_ai'],
    'scripted_trigger_cache': ['scripted_trigger_cache', 'ai_weight_cache', 'weekly_ai'],
    'ai_colony_ships': ['ai_mid_fixes', 'weekly_ai', 'game_epoch'],
    'ai_construction_ships': ['ai_mid_fixes', 'weekly_ai', 'game_epoch'],
    'ai_boss_threat_floor': ['ai_mid_fixes', 'weekly_ai'], 'ai_opportunist_wars': ['ai_mid_fixes', 'weekly_ai'],
    'ai_war_plan_check': ['ai_mid_fixes', 'weekly_ai'], 'ai_build_plan_keep': ['ai_build_plan', 'weekly_ai'],
    'ai_build_plan_skip': ['ai_build_plan', 'weekly_ai'], 'numeric_resource_amount': ['numeric_fixes'],
    'pulse_spread': ['pulse_spread', 'weekly_ai'], 'ai_threat_day_cache': ['ai_threat_day_cache', 'weekly_ai', 'game_epoch'],
    # The decision planner's getter reads the weekly AI registry; its tool proves the country virtual from the write
    # watch's reviewed country vtable.
    'ai_decisions_weekly': ['ai_decisions_weekly', 'weekly_ai', 'country_write_watch'],
    'galaxy_offscreen_skip': ['galaxy_offscreen_skip'], 'save_split': ['save_sections', 'save_writer'],
    'strike_craft_speed': ['strike_craft_speed'], 'strike_craft_skip': ['strike_craft_skip'], 'strike_angle_wrap': ['strike_angle_wrap'], 'fixed_sine': ['fixed_sine'], 'planet_icon_resources': ['planet_icon_resources'], 'ship_step_skip': ['ship_step_skip'], 'hangar_refill': ['ship_step_skip', 'hangar_refill'], 'aura_apply_skip': ['aura_apply_skip'], 'tech_scan': ['tech_scan'], 'fleet_prefetch': ['fleet_prefetch'], 'micro_prefetch': ['micro_prefetch'], 'daily_ship_prefetch': ['daily_ship_prefetch'], 'strike_craft_prefetch': ['strike_craft_prefetch'], 'combat_map_lean': ['combat_map_lean'],
    'engine_task_threads': ['engine_task_threads'],
    # The dispatcher's tool finds it from the clock's tick/ai phase; the hook reads the weekly AI's day and AI layout.
    # The placement search comes from the mega_afford_cache section; the asks' flag and block from the component
    # weights' and the AI weight cache's sections.
    'mega_scores': ['mega_scores', 'mega_afford_cache', 'component_weights', 'ai_weight_cache'],
    # The search's tool reads the clock's parallel-for and the AI weight cache's scope layout and weight block.
    'component_weights': ['component_weights', 'phase_map', 'ai_weight_cache'],
    'pass_grain': ['pass_grain', 'engine_task_threads'],
    'spam_guard': ['spam_guard', 'weekly_ai', 'game_epoch', 'defines'],
    # The subsystem clock has no section of its own: its spans go where the phase map says.
    'phase_clock': ['phase_map'],
}

# Each feature tool's fixture mode: (tool, convention). `A`: --exe E --fixture <manifest> --output <dir>;
# `B`: --exe E --manifest <manifest> --fixture <dir>.
FIXTURE_TOOLS = [
    ('ai_build_plan', 'A'), ('ai_cadence', 'A'), ('ai_code_patches', 'A'), ('ai_mid_fixes', 'A'),
    ('ai_update_caches', 'B'), ('ai_weight_cache', 'B'), ('code_patches', 'A'),
    ('colony_monthly_batch', 'B'), ('combat_skip_empty', 'A'), ('cursor_path_cache', 'A'), ('flag_scan', 'B'),
    ('fleet_kernels', 'A'), ('fleet_power_cache', 'A'), ('fleet_reinforce_throttle', 'A'),
    ('fleet_upgrade_cache', 'A'), ('galaxy_offscreen', 'A'), ('heap_swap', 'A'),
    ('loader_start', 'B'), ('logistics_cache', 'A'), ('mega_afford_cache', 'A'), ('modifier_cascade_gate', 'B'), ('modifier_scan', 'B'),
    ('resource_table_memo', 'B'),
    ('numeric_fixes', 'A'), ('path_cache', 'A'),
    ('pulse_spread', 'A'), ('render_cap', 'A'), ('save_format', 'B'), ('save_writer', 'B'),
    ('scripted_trigger_cache', 'B'), ('ai_decisions_weekly', 'B'), ('ship_daily', 'A'), ('fleet_hibernate', 'A'), ('spam_guard', 'B'), ('spam_loops', 'B'), ('fleet_ceiling', 'B'), ('map_end_guard', 'A'), ('isqrt_sites', 'A'), ('asset_read_ahead', 'A'), ('threat_cache', 'A'),
    ('tick_batch', 'A'), ('tooltip_cache', 'A'), ('strike_craft_speed', 'A'), ('strike_craft_skip', 'A'), ('strike_angle_wrap', 'A'), ('fixed_sine', 'A'), ('planet_icon_resources', 'A'), ('ship_step_skip', 'A'), ('hangar_refill', 'A'), ('aura_apply_skip', 'A'), ('tech_scan', 'A'), ('fleet_prefetch', 'A'), ('micro_prefetch', 'A'), ('daily_ship_prefetch', 'A'), ('strike_craft_prefetch', 'A'), ('combat_map_lean', 'A'),
    ('engine_task_threads', 'B'),
    ('mega_scores', 'B'),
    ('component_weights', 'B'),
    ('pass_grain', 'B'),
]
# Fixture writers with their own command line: (tool, arguments; {exe}, {manifest} and {out} are filled in).
OTHER_FIXTURES = [
    ('extract_test_kernels', ['--exe', '{exe}', '--manifest', '{manifest}', '--output', '{out}']),
    ('extract_parallel_fixtures', ['--exe', '{exe}', '--manifest', '{manifest}', '--output', '{out}']),
    ('extract_weekly_ai_fixtures', ['--exe', '{exe}', '--manifest', '{manifest}', '--output', '{out}']),
    # Reads the vanilla defines file beside the new executable.
    ('verify_define_tuning', ['--build-id', '{build_id}', '--manifest', '{manifest}', '--game', '{game}', '--output', '{out}']),
    # The phase map and phase clock tests read phase_map.bin.
    ('phase_map', ['--manifest', '{manifest}', '--exe', '{exe}', '--fixture', '--output', '{out}']),
]


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


DEFINE_MOVES: dict[int, int] = {}   # old define global -> new, by (category, name); filled by port()


def translate(bmap: build_map.BuildMap, value: int) -> tuple[int | None, str]:
    """An engine define's global by its name (defines can change places), else the map."""
    if value in DEFINE_MOVES:
        return DEFINE_MOVES[value], 'define'
    return bmap.translate(value)


class _Cs:
    """The `binary.cs` the shared externals() decoder needs."""
    def __init__(self):
        import capstone
        self.cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.cs.detail = True


def routine_diff(bmap: build_map.BuildMap, old_rva: int, old_size: int, new_rva: int, new_size: int) -> dict:
    """The instruction-level diff of a changed routine: unchanged count and every changed stretch, as text."""
    import difflib
    import capstone
    a = build_map.instruction_shapes(bmap.old, old_rva, old_rva + old_size)
    b = build_map.instruction_shapes(bmap.new, new_rva, new_rva + new_size)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)

    def text(image, address, size):
        ins = next(md.disasm(image.read(address, size), address), None)
        return f'{address:#x}: {ins.mnemonic} {ins.op_str}' if ins else f'{address:#x}: ?'
    matcher = difflib.SequenceMatcher(None, [x[2] for x in a], [x[2] for x in b], autojunk=False)
    hunks, equal = [], 0
    for tag, i1, i2, j1, j2 in matcher.get_opcodes():
        if tag == 'equal':
            equal += i2 - i1
            continue
        old = [text(bmap.old, x[0], x[1]) for x in a[i1:i2]]
        new = [text(bmap.new, x[0], x[1]) for x in b[j1:j2]]
        hunks.append(dict(kind=classify(old, new), old=old[:40], new=new[:40]))
    return dict(old_count=len(a), new_count=len(b), equal=equal, hunks=hunks)


def jump_tables(image: build_map.Image, rva: int, size: int) -> list[int]:
    """Image-relative table addresses (`[base + index*4 + table]`) that a routine's instructions index inside itself."""
    import capstone
    import struct
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True
    found = set()
    for ins in md.disasm(image.read(rva, size), rva):
        if ins.id == 0 or ins.disp_size != 4 or 'rip' in ins.op_str:
            continue
        disp = struct.unpack_from('<i', ins.bytes, ins.disp_offset)[0]
        if rva < disp < rva + size:
            found.add(disp)
    return sorted(found)


def last_instruction(image: build_map.Image, rva: int, size: int) -> tuple[int, int] | None:
    """(address, size) of the last instruction that decodes within [rva, rva + size)."""
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    last = None
    for ins in md.disasm(image.read(rva, size), rva):
        last = (ins.address, ins.size)
    return last


NUMBER = re.compile(r'0x[0-9a-f]+|\b\d+\b')


def layout_numbers(instruction: str) -> list[int]:
    """The numbers of an instruction that can be a layout: immediates, and displacements off a base that is not the
    stack frame (rsp, rbp) or the instruction pointer. Branch targets and stack slots are left out."""
    mnemonic, _, operands = instruction.partition(' ')
    if mnemonic.startswith('j') or mnemonic == 'call':
        return []
    out = []
    for part in re.findall(r'\[[^\]]*\]|[^,\[\]]+', operands):
        if part.startswith('['):
            if any(r in part for r in ('rsp', 'rbp', 'rip')):
                continue
        out += [int(n, 0) for n in NUMBER.findall(part)]
    return out


def classify(old: list[str], new: list[str]) -> str:
    """`line number`: only `mov edx|r8d|r9d, <small>` immediates moved by a little (a source line handed to the engine's
    assert, log or random call); `operands`: the same instructions with other numbers (a layout, size or constant);
    `code`: anything else."""
    if len(old) != len(new) or not old:
        return 'code'
    kinds = set()
    for x, y in zip(old, new):
        x, y = x.split(': ', 1)[1], y.split(': ', 1)[1]
        if NUMBER.sub('#', x) != NUMBER.sub('#', y):
            return 'code'
        m1 = re.fullmatch(r'mov (edx|r8d|r9d), (0x[0-9a-f]+|\d+)', x)
        m2 = re.fullmatch(r'mov (edx|r8d|r9d), (0x[0-9a-f]+|\d+)', y)
        if m1 and m2 and abs(int(m1.group(2), 0) - int(m2.group(2), 0)) <= 256 and int(m1.group(2), 0) < 0x8000:
            kinds.add('line number')
        else:
            kinds.add('operands')
    return 'operands' if 'operands' in kinds else 'line number'


class Translator:
    def __init__(self, bmap: build_map.BuildMap):
        self.map = bmap
        self.diffs: list[dict] = []
        self._range_kinds: dict[int, set] = {}
        self.operand_changes: list[tuple[str, str]] = []
        self.problems: dict[str, list] = defaultdict(list)
        self.how: dict[str, defaultdict] = defaultdict(lambda: defaultdict(int))

    def address(self, section: str, path: str, value: int) -> int:
        new, how = translate(self.map, value)
        if new is None:
            self.problems[section].append(dict(path=path, old=hex(value), reason=how))
            return value
        self.how[section][how] += 1
        if how == 'aligned':
            kinds = self.range_change_kinds(value)
            if kinds == {'line number'}:
                self.problems[section].append(dict(path=path, old=hex(value), new=hex(new), severity='note',
                                                   reason='aligned in a routine whose only change is source line numbers'))
            else:
                self.problems[section].append(dict(path=path, old=hex(value), new=hex(new),
                                                   reason='inside a changed routine, mapped by instruction alignment '
                                                          f'(changes: {", ".join(sorted(kinds)) or "unknown"})'))
        if how in ('majority reference', 'interpolated code'):
            self.problems[section].append(dict(path=path, old=hex(value), new=hex(new), reason=how, severity='note'))
        if how == 'interpolated':
            # A data address no code reference names: trusted only from its neighbours. Recorded, never silent.
            self.problems[section].append(dict(path=path, old=hex(value), new=hex(new), reason='interpolated data',
                                               severity='note'))
        return new

    def range_change_kinds(self, rva: int) -> set[str]:
        """The kinds of change in the unwind range holding `rva` (old build), from its instruction alignment."""
        i = self.map.old_index(rva)
        found = self.map.alignment(i) if i is not None else None
        if not found:
            return set()
        old_range, new_range = found[0], found[1]
        if i not in self._range_kinds:
            diff = routine_diff(self.map, old_range[0], old_range[1] - old_range[0], new_range[0], new_range[1] - new_range[0])
            self._range_kinds[i] = {h['kind'] for h in diff['hunks']}
            self.operand_changes += [(x, y) for h in diff['hunks'] if h['kind'] == 'operands' for x, y in zip(h['old'], h['new'])]
        return self._range_kinds[i]

    def walk(self, section: str, path: str, node, old_node):
        if isinstance(node, dict):
            # A table keyed by address (combat_map_lean.map_references): its keys are translated like any address,
            # in their order, and the old table is read through the same renaming.
            renamed = {key: hex(self.address(section, f'{path}[{key}]', int(key, 16))) for key in node
                       if HEX.fullmatch(key) and int(key, 16) >= ADDRESS_FLOOR}
            if renamed:
                if len(set(renamed.values())) != len(renamed):
                    self.problems[section].append(dict(path=path, old=None, reason='two address keys map to one: re-derive it'))
                items = [(renamed.get(k, k), v) for k, v in node.items()]
                node.clear()
                node.update(items)
                if isinstance(old_node, dict):
                    old_node = {renamed.get(k, k): v for k, v in old_node.items()}
            for key, value in node.items():
                child = f'{path}.{key}'
                if isinstance(value, str) and key != 'offset' and not key.endswith('mask') and HEX.fullmatch(value) \
                        and int(value, 16) >= ADDRESS_FLOOR:
                    node[key] = hex(self.address(section, child, int(value, 16)))
                elif isinstance(value, str) and key not in ('sha256', 'original', 'bytes', 'patched') and \
                        not HEX.fullmatch(value) and HEX.search(value):
                    # Free text (a note): addresses inside it are translated where they map exactly.
                    node[key] = self.text(value)
                else:
                    self.walk(section, child, value, old_node[key] if isinstance(old_node, dict) else None)
            if {'rva', 'size', 'sha256'} <= node.keys() and isinstance(node['size'], int):
                # The walk has translated `rva`; the size and hash are re-read from the new executable.
                self.routine_with_old(section, path, node, int(old_node['rva'], 16))
            if 'site' in node and 'original' in node and isinstance(node['original'], str):
                site = int(node['site'], 16)
                original = bytes.fromhex(node['original'].replace(' ', ''))
                now = self.map.new.read(site, len(original))
                old_site = int(old_node['site'], 16) if isinstance(old_node, dict) and 'site' in old_node else None
                if now != original:
                    same = old_site is not None and build_map.shape(self.map.old, old_site, old_site + len(original))[0] == \
                        build_map.shape(self.map.new, site, site + len(original))[0]
                    if same and self.map.old.read(old_site, len(original)) == original:
                        # The same instructions; only a relative call or RIP displacement moved with the code.
                        node['original'] = now.hex() if ' ' not in node['original'] else ' '.join(f'{b:02x}' for b in now)
                        self.how[section]['window re-read'] += 1
                    else:
                        self.problems[section].append(dict(path=path, old=hex(old_site) if old_site else None,
                                                           reason=f'patched window changed: {now.hex()} vs {original.hex()}'))
                if isinstance(node.get('patched'), str) and old_site is not None:
                    node['patched'] = self.patched(section, path, old_site, site, node['patched'])
        elif isinstance(node, list):
            for i, value in enumerate(node):
                child = f'{path}[{i}]'
                if isinstance(value, str) and HEX.fullmatch(value) and int(value, 16) >= ADDRESS_FLOOR:
                    node[i] = hex(self.address(section, child, int(value, 16)))
                else:
                    self.walk(section, child, value, old_node[i] if isinstance(old_node, list) and i < len(old_node) else None)

    def patched(self, section: str, path: str, old_site: int, site: int, text: str) -> str:
        """A patch's bytes for the new place: each RIP displacement or call/jump target in them that reaches outside the
        routine holding the old site is re-encoded through the map (the rest of a patch does not depend on where it
        is). A target the map does not know is a problem, and the bytes stay as they were."""
        import bisect
        import capstone
        patched = bytearray(bytes.fromhex(text.replace(' ', '')))
        ranges = self.map.old.ranges
        k = bisect.bisect_right(ranges, (old_site, float('inf'))) - 1
        begin, end = ranges[k] if k >= 0 and ranges[k][0] <= old_site < ranges[k][1] else (old_site, old_site + len(patched))
        cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        cs.detail = True
        for ins in cs.disasm(bytes(patched), old_site):
            fields = []
            if 'rip' in ins.op_str and ins.disp_offset:
                fields.append((ins.disp_offset, ins.address + ins.size + ins.disp))
            if ins.imm_size == 4 and (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)) and \
                    ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM:
                fields.append((ins.imm_offset, ins.operands[0].imm))
            for offset, target in fields:
                if begin <= target < end:
                    continue                      # inside the routine: moves with it
                new_target, how = translate(self.map, target)
                if new_target is None:
                    self.problems[section].append(dict(path=f'{path}.patched', old=hex(target),
                                                       reason=f'the patch reaches {target:#x}, which does not map'))
                    return text
                at = ins.address - old_site + offset
                patched[at:at + 4] = (new_target - (site + ins.address - old_site + ins.size)).to_bytes(4, 'little', signed=True)
        out = bytes(patched)
        return out.hex() if ' ' not in text else ' '.join(f'{b:02x}' for b in out)

    def routine_with_old(self, section: str, path: str, node: dict, old_rva: int) -> None:
        size = node['size']
        new = int(node['rva'], 16)
        end, how = self.map.translate(old_rva + size - 1)
        if new == old_rva and self.map.translate(old_rva)[0] is None:
            return  # its start did not map; already recorded
        if build_map.shape(self.map.old, old_rva, old_rva + size)[0] == build_map.shape(self.map.new, new, new + size)[0]:
            # The same instructions at the new place (only references moved): unchanged.
            node['sha256'] = hashlib.sha256(self.map.new.read(new, size)).hexdigest()
            return
        # The routine changed. Its new end is where its last instruction went (instruction alignment), else the new
        # function's extent when the old routine was a whole function. Its bytes and references are re-read and the
        # instruction diff is kept for review; the feature stays off until a person has read it.
        new_size = 0
        last = last_instruction(self.map.old, old_rva, size)
        if last is not None:
            mapped, how_last = self.map.translate(last[0])
            if mapped is not None and how_last in ('range', 'aligned'):
                ins = last_instruction(self.map.new, mapped, last[1])
                if ins is not None and ins[0] == mapped:
                    new_size = mapped + ins[1] - new
        if not new_size and self.map.old.extent(old_rva) == size:
            new_size = self.map.new.extent(new)
        if not new_size:
            self.problems[section].append(dict(path=path, old=hex(old_rva),
                                               reason='the routine changed and its end does not map: re-derive it'))
            return
        code = self.map.new.read(new, new_size)
        try:
            externals(_Cs(), code, new)
        except SystemExit:
            # The function ends in jump tables that no longer decode as instructions: the routine is its code, up to
            # the first table its own instructions index.
            tables = jump_tables(self.map.new, new, new_size)
            if tables and tables[0] > new:
                new_size = tables[0] - new
                code = self.map.new.read(new, new_size)
                self.problems[section].append(dict(path=path, old=hex(old_rva), new=hex(new), severity='note',
                                                   reason=f'trimmed to its code: jump tables from {tables[0]:#x}'))
        node['size'] = new_size
        node['sha256'] = hashlib.sha256(code).hexdigest()
        if 'externals' in node:
            try:
                node['externals'] = [dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(_Cs(), code, new)]
                # The old list's translation problems no longer apply: the list was re-read from the new code.
                self.problems[section] = [p for p in self.problems[section] if not p['path'].startswith(path + '.externals')]
            except SystemExit as error:
                self.problems[section].append(dict(path=path, old=hex(old_rva), new=hex(new),
                                                   reason=f'the routine changed and its new extent does not decode ({error}): re-derive it'))
        diff = routine_diff(self.map, old_rva, size, new, new_size)
        self.operand_changes += [(x, y) for h in diff['hunks'] if h['kind'] == 'operands' for x, y in zip(h['old'], h['new'])]
        self.diffs.append(dict(section=section, path=path, old=hex(old_rva), new=hex(new), old_size=size,
                               new_size=new_size, **diff))
        self.problems[section].append(dict(path=path, old=hex(old_rva), new=hex(new),
                                           reason=f"the routine changed: {diff['equal']} of {diff['old_count']} "
                                                  f"instructions unchanged, {len(diff['hunks'])} changed stretches "
                                                  f"(routine_diffs.md)"))

    def text(self, value: str) -> str:
        """Addresses inside a note, translated where they map exactly (others are left as they were)."""
        def one(match):
            x = int(match.group(0), 16)
            if x < ADDRESS_FLOOR:
                return match.group(0)
            new, how = translate(self.map, x)
            return hex(new) if new is not None and how in ('range', 'reference', 'define') else match.group(0)
        return HEX.sub(one, value)


def fill_define_moves(old_rows: list, rows: list) -> None:
    """Maps every define global of the previous build to the new one by (category, name), for translate()."""
    by_name = {(r['category'], r['name']): int(r['address'], 16) for r in rows}
    DEFINE_MOVES.clear()
    DEFINE_MOVES.update({int(r['address'], 16): by_name[(r['category'], r['name'])]
                         for r in old_rows if (r['category'], r['name']) in by_name})


def grade(old_manifest: dict, bmap: build_map.BuildMap, old_build: str) -> dict:
    """Translates the previous manifest through the map and grades it, writing nothing: the draft (its features
    that are not `unique` set to `disabled`), the translator (its diffs and problems), every section's and every
    feature's status, and the layout numbers the update moved. Call fill_define_moves() first."""
    draft = copy.deepcopy(old_manifest)
    t = Translator(bmap)
    for section, value in draft.items():
        if section in ('schema', 'build_id', 'game_label', 'executable', 'features'):
            continue
        t.walk(section, section, value, old_manifest[section])

    # Layouts. Every number that moved in an operand-only change (a struct offset, a size, a constant) is a layout the
    # update changed; any manifest value below the address floor that equals one of the old numbers is flagged with the
    # new candidates, and its feature must re-derive it.
    moved: dict[int, set] = defaultdict(set)
    for x, y in t.operand_changes:
        for u, v in zip(layout_numbers(x.split(': ', 1)[1]), layout_numbers(y.split(': ', 1)[1])):
            if u != v:
                moved[u].add(v)
    layout_hits = 0

    own_moves = {}
    for d in t.diffs:
        m = defaultdict(set)
        for h in d['hunks']:
            if h['kind'] == 'operands':
                for x, y in zip(h['old'], h['new']):
                    for u, v in zip(layout_numbers(x.split(': ', 1)[1]), layout_numbers(y.split(': ', 1)[1])):
                        if u != v:
                            m[u].add(v)
        own_moves[d['path']] = m

    def scan_layout(section, path, node):
        nonlocal layout_hits
        if isinstance(node, dict):
            own = own_moves.get(path, {}) if {'rva', 'size', 'sha256'} <= node.keys() else {}
            for k, v in node.items():
                if isinstance(v, str) and k not in ('offset', 'sha256') and HEX.fullmatch(v) and 0x10 <= int(v, 16) < ADDRESS_FLOOR \
                        and int(v, 16) in own and len(own[int(v, 16)]) == 1:
                    # A layout value of this very routine, which its own diff moved to one new value: updated.
                    node[k] = hex(next(iter(own[int(v, 16)])))
                    t.problems[section].append(dict(path=f'{path}.{k}', old=v, new=node[k], severity='note',
                                                    reason="layout value moved in the routine's own diff"))
                elif isinstance(v, str) and k not in ('offset', 'sha256') and HEX.fullmatch(v) and 0x10 <= int(v, 16) < ADDRESS_FLOOR \
                        and int(v, 16) in moved:
                    layout_hits += 1
                    t.problems[section].append(dict(path=f'{path}.{k}', old=v, reason='a layout value the update moved '
                                                    f'(now {", ".join(hex(n) for n in sorted(moved[int(v, 16)]))}?): re-derive it'))
                else:
                    scan_layout(section, f'{path}.{k}', v)
        elif isinstance(node, list):
            for i, v in enumerate(node):
                scan_layout(section, f'{path}[{i}]', v)
    for section, value in draft.items():
        if section not in ('schema', 'build_id', 'game_label', 'executable', 'features'):
            scan_layout(section, section, value)

    sections = {}
    for section in draft:
        if section in ('schema', 'build_id', 'game_label', 'executable', 'features'):
            continue
        hard = [p for p in t.problems.get(section, []) if p.get('severity') != 'note']
        changed = [p for p in hard if 'changed' in p['reason']]
        sections[section] = dict(status='changed' if changed else 'review' if hard else 'unique',
                                 translated=dict(t.how[section]), problems=t.problems.get(section, []))
    features = {}
    for name, feature in draft['features'].items():
        needs = [name] if name in draft else []
        needs += FEATURE_SECTIONS.get(name, [])
        needs = [s for s in dict.fromkeys(needs) if s in sections]
        worst = 'unique'
        for s in needs:
            if sections[s]['status'] == 'changed':
                worst = 'changed'
            elif sections[s]['status'] == 'review' and worst == 'unique':
                worst = 'review'
        features[name] = dict(status=worst, sections=needs, previous_state=feature.get('state'))
        if worst != 'unique':
            feature['state'] = 'disabled'
            feature['note'] = f'Draft port from {old_build}: {worst} in ' + ', '.join(
                s for s in needs if sections[s]['status'] != 'unique') + '. Review before enabling.'
    return dict(draft=draft, translator=t, sections=sections, features=features, moved=moved)


def port(args) -> dict:
    new_exe = Path(args.new_exe)
    new_sha = sha256(new_exe)
    build_id = f"{args.version.replace('.', '_')}_{new_sha[:8]}"
    old_manifest_path = ROOT / 'research' / 'builds' / args.old_build / 'manifest.json'
    old_manifest = json.loads(old_manifest_path.read_text(encoding='utf-8'))
    old_exe = Path(args.old_exe) if args.old_exe else ARCHIVE / f'{args.old_build}.exe'
    if not old_exe.exists():
        raise SystemExit(f'The previous executable is needed: {old_exe} (pass --old-exe)')
    if sha256(old_exe) != old_manifest['executable']['sha256']:
        raise SystemExit(f'{old_exe} is not the executable of {args.old_build}')
    builds, private = ROOT / 'research' / 'builds' / build_id, ROOT / 'research' / 'private' / build_id
    builds.mkdir(parents=True, exist_ok=True)
    private.mkdir(parents=True, exist_ok=True)
    # The defines map, read from the new executable (tools that resolve defines by name read it).
    rows = defines_map.scan(build_map.Image(new_exe))
    (private / 'defines_map.json').write_text(json.dumps(rows, indent=1) + '\n', encoding='utf-8', newline='\n')
    print(f'defines: {len(rows)}')
    started = time.time()
    fill_define_moves(defines_map.scan(build_map.Image(old_exe)), rows)
    bmap = build_map.build(old_exe, new_exe, args.workers)
    print(f'map: {bmap.paired_count} of {len(bmap.old.ranges)} ranges paired, {len(bmap.refs)} reference targets, '
          f'{time.time() - started:.0f} s')

    graded = grade(old_manifest, bmap, args.old_build)
    draft, t, sections, features, moved = (graded[k] for k in ('draft', 'translator', 'sections', 'features',
                                                                  'moved'))
    draft['build_id'] = build_id
    draft['game_label'] = args.label or f'Stellaris {args.version}'
    draft['executable'] = dict(sha256=new_sha, file_size=new_exe.stat().st_size, machine=hex(bmap.new.machine),
                               image_size=bmap.new.image_size, timestamp=bmap.new.timestamp)
    if args.depots:
        draft['executable']['steam_depots'] = args.depots
    (builds / 'manifest.json').write_text(json.dumps(draft, indent=2) + '\n', encoding='utf-8', newline='\n')
    diff_lines = [f'# Changed routines: {args.old_build} to {build_id}', '',
                  'Each routine the previous manifest names whose code changed, with every changed stretch (old above, '
                  'new below; references masked when comparing). Generated by `tools/port_new_build.py`.', '']
    for d in t.diffs:
        diff_lines += [f"## `{d['path']}`: {d['old']} ({d['old_size']} bytes) to {d['new']} ({d['new_size']} bytes)", '',
                       f"{d['equal']} of {d['old_count']} instructions unchanged ({d['new_count']} now), "
                       f"{len(d['hunks'])} changed stretches.", '']
        for k, h in enumerate(d['hunks'][:30]):
            diff_lines += [f"Stretch {k + 1} ({h['kind']}):", '```', *[f'- {x}' for x in h['old']],
                           *[f'+ {x}' for x in h['new']], '```', '']
    # The diffs are the game's instructions: they stay in the build's private folder, like every extracted byte.
    (private / 'routine_diffs.md').write_text('\n'.join(diff_lines) + '\n', encoding='utf-8', newline='\n')
    report = dict(build_id=build_id, executable_sha256=new_sha, previous_build=args.old_build,
                  previous_sha256=old_manifest['executable']['sha256'], game_launched=False,
                  map=dict(old_ranges=len(bmap.old.ranges), new_ranges=len(bmap.new.ranges),
                           paired=bmap.paired_count, reference_targets=len(bmap.refs),
                           conflicting_targets=len(bmap.conflicts)),
                  sections=sections, features=features, routine_diffs=t.diffs,
                  moved_constants={hex(k): sorted(hex(x) for x in v) for k, v in sorted(moved.items())},
                  test_addresses=write_test_addresses(bmap, args.old_build, build_id))
    return report


def _select(node, part: str):
    """One path step: `key`, `key[3]`, or `key[name=value]` (the list entry whose `name` is value)."""
    m = re.fullmatch(r'([^\[]+)(?:\[(?:(\d+)|(\w+)=([^\]]+))\])?', part)
    key, index, field, value = m.groups()
    if index is not None:
        return node[key], int(index)
    if field is not None:
        return node[key], next(i for i, x in enumerate(node[key]) if x.get(field) == value)
    return node, key


def set_path(root: dict, path: str, value) -> None:
    parts = path.split('.')
    node = root
    for part in parts[:-1]:
        holder, key = _select(node, part)
        node = holder[key]
    holder, key = _select(node, parts[-1])
    holder[key] = value


def get_path(root, path: str):
    node = root
    for part in path.split('.'):
        holder, key = _select(node, part)
        node = holder[key]
    return node


def apply_review(build_id: str, exe: Path, report: dict, folder: Path | None = None, private: Path | None = None) -> None:
    """research/builds/<id>/review.json: the reviewed decisions, applied on top of every draft so a re-run keeps them.
      "set": {path: value}                   a value a person proved (with "why" beside it in "notes")
      "from_discovery": [[report, path, into]] a value a feature tool's discovery mode derived for this build
      "write_tools": [tool]                  feature tools whose --write mode owns their section
      "features": {name: {state, note}}      a feature's reviewed state
    `folder` holds review.json and the manifest it changes (default research/builds/<id>), `private` the discovery
    reports (default research/private/<id>); tools/port.py passes its own."""
    folder = folder or ROOT / 'research' / 'builds' / build_id
    path = folder / 'review.json'
    if not path.exists():
        return
    review = json.loads(path.read_text(encoding='utf-8'))
    manifest_path = folder / 'manifest.json'
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    private = private or ROOT / 'research' / 'private' / build_id
    for key, value in review.get('set', {}).items():
        set_path(manifest, key, value)
    for tool, source, into in review.get('from_discovery', []):
        # A tool's discovery report (<tool>_discovery.json), or a named JSON file in the build's private folder.
        source_file = private / (tool if tool.endswith('.json') else f'{tool}_discovery.json')
        found = json.loads(source_file.read_text(encoding='utf-8'))
        set_path(manifest, into, get_path(found, source) if source else found)
    for name, decision in review.get('features', {}).items():
        manifest['features'][name].update(decision)
    manifest_path.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
    written = {}
    for tool in review.get('write_tools', []):
        written[tool] = _run([sys.executable, str(ROOT / 'tools' / f'{tool}.py'), '--exe', str(exe), '--manifest',
                              str(manifest_path), '--write'])
    report['review'] = dict(set=len(review.get('set', {})), from_discovery=len(review.get('from_discovery', [])),
                            features=len(review.get('features', {})), write_tools=written)


# Discovery modes (--exe --expected-sha256 --output): each derives its section from the executable alone. Their report is
# compared with the draft section, fact by fact. Section names where the report differs from the tool's name:
DISCOVERY_TOOLS = ['ai_build_plan', 'ai_code_patches', 'ai_mid_fixes', 'code_patches', 'combat_skip_empty',
                   'cursor_path_cache', 'fleet_kernels', 'fleet_power_cache', 'fleet_reinforce_throttle',
                   'fleet_upgrade_cache', 'galaxy_offscreen', 'heap_swap', 'mega_afford_cache',
                   'numeric_fixes', 'pulse_spread', 'render_cap', 'scripted_trigger_cache', 'hangar_refill', 'ship_step_skip', 'aura_apply_skip', 'tech_scan', 'fleet_prefetch', 'micro_prefetch', 'combat_map_lean', 'strike_craft_speed', 'strike_craft_skip', 'strike_angle_wrap', 'fixed_sine', 'planet_icon_resources', 'threat_cache',
                   'tick_batch', 'tooltip_cache']
DISCOVERY_SECTION = {'ai_code_patches': 'code_patches', 'fleet_kernels': 'fleet_trace', 'galaxy_offscreen': 'galaxy_offscreen_skip',
                     'heap_swap': 'mimalloc_heap', 'threat_cache': 'ai_threat_day_cache'}
# Check modes (--exe --manifest [extra]): each re-derives its facts and exits non-zero on a difference.
CHECK_TOOLS = {'ai_cadence': ['--output', '{out}/ai_cadence_discovery.json'], 'daily_ship_prefetch': ['--output', '{out}/daily_ship_prefetch_discovery.json'],
               'strike_craft_prefetch': ['--output', '{out}/strike_craft_prefetch_discovery.json'], 'ai_update_caches': [], 'ai_weight_cache': [],
               'ai_decisions_weekly': [], 'engine_task_threads': [], 'mega_scores': [], 'component_weights': [], 'pass_grain': [], 'colony_monthly_batch': [], 'flag_scan': [], 'game_epoch': [],
               'modifier_cascade_gate': [], 'modifier_coalesce': ['--output', '{out}/modifier_coalesce_discovery.json'],
               'save_format': [], 'save_sections': [],
               'save_writer': [], 'spam_guard': [], 'spam_loops': [], 'fleet_ceiling': [], 'verify_research_cadence': [],
               'country_write_watch': [], 'logistics_cache': ['--output', '{out}/logistics_cache_verification.json'],
               'path_cache': ['--output', '{out}/path_cache_verification.json'],
               'ship_daily': ['--output', '{out}/ship_daily_verification.json'],
               'fleet_hibernate': ['--output', '{out}/fleet_hibernate_verification.json'],
               'map_end_guard': [], 'script_watch': [], 'isqrt_sites': ['--output', '{out}/isqrt_sites_discovery.json'],
               'asset_read_ahead': ['--output', '{out}/asset_read_ahead_discovery.json'], 'modifier_scan': [], 'resource_table_memo': []}
SKIP_KEYS = {'note', 'notes', 'status', 'problems', 'executable_sha256', 'game_launched', 'evidence', 'caveat'}


def _leaves(prefix, value, out):
    if isinstance(value, dict):
        for k, x in value.items():
            if k not in SKIP_KEYS:
                _leaves(f'{prefix}.{k}' if prefix else k, x, out)
    elif isinstance(value, list):
        for i, x in enumerate(value):
            _leaves(f'{prefix}[{i}]', x, out)
    else:
        out[prefix] = value
    return out


TEST_ADDRESSES = ROOT / 'tests' / 'ported_addresses.json'
TEST_HEADER = ROOT / 'tests' / 'ported_addresses.generated.hpp'
BASE_BUILD = '4_6_0_6b23d65a'   # the build whose addresses the tests are written with
EXTRA_TEST_ADDRESSES = (0x221efa0,)  # engine addresses tests name that no manifest field holds: 4.6.0's WinMain


def write_test_addresses(bmap: build_map.BuildMap, previous: str, build_id: str) -> int:
    """Every 4.6.0 address the tests name, at its place in this build: the previous build's place (the same address
    when the previous build is 4.6.0) carried through the map. Writes tests/ported_addresses.json and the C++ header
    the fixture harness reads (tests/relocated_routine.hpp, through SMT_TEST_BUILD)."""
    # A test literal is an engine address only when 4.6.0's reviewed manifest names it (a routine, a site, a global or
    # any external reference of a routine) or it is a define's global; masks and made-up values are left alone.
    base_manifest = json.loads((ROOT / 'research' / 'builds' / BASE_BUILD / 'manifest.json').read_text(encoding='utf-8'))
    known = set()

    def addresses(node, key=''):
        if isinstance(node, dict):
            for k, v in node.items():
                addresses(v, k)
        elif isinstance(node, list):
            for v in node:
                addresses(v, key)
        elif isinstance(node, str) and key != 'offset' and not key.endswith('mask') and HEX.fullmatch(node) \
                and int(node, 16) >= ADDRESS_FLOOR:
            known.add(int(node, 16))
    addresses({k: v for k, v in base_manifest.items() if k not in ('features', 'executable')})
    # And any address inside a routine the manifest names (a window, a probe, a site inside it).
    spans = []

    def routines(node):
        if isinstance(node, dict):
            if {'rva', 'size'} <= node.keys() and isinstance(node['size'], int) and isinstance(node['rva'], str):
                spans.append((int(node['rva'], 16), int(node['rva'], 16) + node['size']))
            for v in node.values():
                routines(v)
        elif isinstance(node, list):
            for v in node:
                routines(v)
    routines(base_manifest)
    inside = lambda v: any(a <= v < b for a, b in spans)  # noqa: E731
    # And whatever those routines call or reference (callees and globals the tests stand in for).
    for a, b in set(spans):
        known.update(target for target in build_map.shape(bmap.old, a, b)[1] if target >= ADDRESS_FLOOR)
    known |= {int(r['address'], 16) for r in defines_map.scan(bmap.old)}
    known |= set(EXTRA_TEST_ADDRESSES)
    tables = json.loads(TEST_ADDRESSES.read_text(encoding='utf-8')) if TEST_ADDRESSES.exists() else {}
    # The spans and defines above are read from the previous executable, which is 4.6.0 only when the port starts from
    # 4.6.0. From a later build, every 4.6.0 address the previous build's table already carries is known too: without
    # them, references found only through 4.6.0's routine shapes (vtables, globals) would drop out of the new table.
    if previous != BASE_BUILD:
        known |= {int(k, 16) for k in tables.get(previous, {})}
    literals = set()
    for source in [p for pattern in ('*.cpp', '*.hpp', '*.py') for p in (ROOT / 'tests').glob(pattern)]:
        if source.name == TEST_HEADER.name:
            continue  # this table's own output: later builds' addresses, not the tests' 4.6.0 ones
        for match in re.finditer(r'\b0x([0-9a-fA-F]{6,8})\b', source.read_text(encoding='utf-8', errors='replace')):
            value = int(match.group(1), 16)
            if ADDRESS_FLOOR <= value < bmap.old.image_size and (value in known or inside(value)):
                literals.add(value)
    before = {int(k, 16): int(v, 16) for k, v in tables.get(previous, {}).items()} if previous != BASE_BUILD else None
    mapped = {}
    for literal in sorted(literals):
        here = literal if before is None else before.get(literal)
        if here is None:
            continue
        new, how = translate(bmap, here)
        if new is not None and how in ('range', 'reference', 'majority reference', 'aligned', 'interpolated code',
                                       'interpolated', 'define'):
            mapped[hex(literal)] = hex(new)
    # A translated address must not also be a 4.6.0 address the tests name: the harness translates what a test binds,
    # and a test may bind a value it already translated (P()), which must then pass through unchanged.
    clash = {v for k, v in mapped.items() if k != v} & set(mapped)
    if clash:
        raise SystemExit(f'test addresses: {sorted(clash)} are both a 4.6.0 address and another one\'s place in {build_id}')
    tables[build_id] = mapped
    TEST_ADDRESSES.write_text(json.dumps(tables, indent=1, sort_keys=True) + '\n', encoding='utf-8', newline='\n')
    lines = ['#pragma once', '// Generated by tools/port_new_build.py from tests/ported_addresses.json: each 4.6.0 address the tests',
             '// name, at its place in a later build (through tools/build_map.py). Never edit by hand.',
             '#include <cstddef>', '#include <cstdint>', '#include <cstring>', '', 'namespace ported {',
             'struct Pair { std::uint64_t from, to; };']
    names = []
    for build, pairs in sorted(tables.items()):
        name = 'build_' + build
        names.append((build, name, len(pairs)))
        body = ','.join(f'{{{k},{v}}}' for k, v in sorted(pairs.items(), key=lambda kv: int(kv[0], 16)))
        lines.append(f'inline constexpr Pair {name}[] = {{{body}}};')
    lines += ['struct Table { const char* build; const Pair* pairs; std::size_t count; };',
              'inline constexpr Table tables[] = {' + ','.join(f'{{"{b}",{n},{c}}}' for b, n, c in names) + '};',
              '// The address `base` (written for 4.6.0) has in `build`; `base` itself for 4.6.0 or an address not listed.',
              'inline std::uint64_t address(const char* build, std::uint64_t base) {',
              '    if (!build) return base;',
              '    for (const auto& t : tables) {',
              '        if (std::strcmp(t.build, build)) continue;',
              '        for (std::size_t i = 0; i < t.count; ++i) if (t.pairs[i].from == base) return t.pairs[i].to;',
              '    }',
              '    return base;',
              '}', '}', '']
    TEST_HEADER.write_text('\n'.join(lines), encoding='utf-8', newline='\n')
    return len(mapped)


def run_checks(report: dict, exe: Path) -> None:
    """Every feature tool's check and discovery mode against the draft, and each discovery report compared with the
    draft section (the facts both hold must be equal)."""
    from concurrent.futures import ThreadPoolExecutor
    build_id = report['build_id']
    manifest_path = ROOT / 'research' / 'builds' / build_id / 'manifest.json'
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    out = ROOT / 'research' / 'private' / build_id
    py = sys.executable
    jobs = {f'discover:{t}': [py, str(ROOT / 'tools' / f'{t}.py'), '--exe', str(exe), '--expected-sha256',
                              manifest['executable']['sha256'], '--output', str(out / f'{t}_discovery.json')]
            for t in DISCOVERY_TOOLS}
    for t, extra in CHECK_TOOLS.items():
        args = [a.format(out=out) for a in extra]
        if t == 'ai_cadence':
            args = ['--expected-sha256', manifest['executable']['sha256']] + args
        jobs[f'check:{t}'] = [py, str(ROOT / 'tools' / f'{t}.py'), '--exe', str(exe), '--manifest', str(manifest_path)] + args
    with ThreadPoolExecutor(6) as pool:
        results = dict(zip(jobs, pool.map(_run, jobs.values())))
    for t in DISCOVERY_TOOLS:
        r = results[f'discover:{t}']
        path = out / f'{t}_discovery.json'
        section = DISCOVERY_SECTION.get(t, t)
        if not r['ok'] or not path.exists() or section not in manifest:
            continue
        found = json.loads(path.read_text(encoding='utf-8'))
        found = found.get(section, found) if isinstance(found, dict) else found
        if section == 'code_patches':
            by_name = {p['name']: p for p in manifest[section]}
            d, s = {}, {}
            for p in found:
                if p.get('name') in by_name:
                    _leaves(p['name'], p, d)
                    _leaves(p['name'], by_name[p['name']], s)
        else:
            d, s = _leaves('', found, {}), _leaves('', manifest[section], {})
        common = set(d) & set(s)
        differ = sorted(k for k in common if d[k] != s[k])
        r['compared'] = len(common)
        r['differ'] = [f'{k}: draft {s[k]} / discovered {d[k]}' for k in differ][:20]
        if differ:
            r['ok'] = False
            r['last'] = f'{len(differ)} of {len(common)} facts differ from the draft'
    report['checks'] = results


def run_fixtures(report: dict, exe: Path) -> None:
    build_id = report['build_id']
    manifest = ROOT / 'research' / 'builds' / build_id / 'manifest.json'
    out = ROOT / 'research' / 'private' / build_id
    py = sys.executable
    results = {}
    for tool, style in FIXTURE_TOOLS:
        if style == 'A':
            command = [py, str(ROOT / 'tools' / f'{tool}.py'), '--exe', str(exe), '--fixture', str(manifest), '--output', str(out)]
        else:
            command = [py, str(ROOT / 'tools' / f'{tool}.py'), '--exe', str(exe), '--manifest', str(manifest), '--fixture', str(out)]
        results[tool] = _run(command)
    for tool, template in OTHER_FIXTURES:
        command = [py, str(ROOT / 'tools' / f'{tool}.py')] + [a.format(exe=exe, manifest=manifest, out=out, build_id=build_id, game=Path(exe).parent) for a in template]
        results[tool] = _run(command)
    report['fixtures'] = results


def _run(command: list[str]) -> dict:
    done = subprocess.run(command, capture_output=True, text=True, cwd=ROOT, creationflags=NO_WINDOW)
    text = (done.stdout + done.stderr).strip().splitlines()
    return dict(ok=done.returncode == 0, exit=done.returncode, last=text[-1][:300] if text else '')


def write_report(report: dict) -> None:
    builds = ROOT / 'research' / 'builds' / report['build_id']
    private = ROOT / 'research' / 'private' / report['build_id']
    (private / 'port_report_full.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    # The public report: the same, with each changed routine reduced to its counts and kinds of change (no instructions).
    public = dict(report, routine_diffs=[dict({k: v for k, v in d.items() if k != 'hunks'},
                                              kinds=sorted({h['kind'] for h in d['hunks']}), stretches=len(d['hunks']))
                                         for d in report.get('routine_diffs', [])])
    (builds / 'port_report.json').write_text(json.dumps(public, indent=2) + '\n', encoding='utf-8', newline='\n')
    lines = [f"# Port report: {report['build_id']}", '',
             f"From `{report['previous_build']}` to `{report['build_id']}` (SHA-256 `{report['executable_sha256']}`). "
             'Generated by `tools/port_new_build.py`; the game was not launched.', '',
             f"Map: {report['map']['paired']} of {report['map']['old_ranges']} unwind ranges paired by shape, "
             f"{report['map']['reference_targets']} reference targets.", '',
             '| Feature | Status | Sections | Fixture |', '|---|---|---|---|']
    fixtures = report.get('fixtures', {})
    for name, f in report['features'].items():
        lines.append(f"| `{name}` | {f['status']} | {', '.join(f['sections'])} | |")
    lines += ['', '## Sections', '', '| Section | Status | Problems |', '|---|---|---|']
    for name, s in report['sections'].items():
        hard = [p for p in s['problems'] if p.get('severity') != 'note']
        lines.append(f"| `{name}` | {s['status']} | {len(hard)} (+{len(s['problems']) - len(hard)} notes) |")
    if report.get('checks'):
        lines += ['', '## Check and discovery tools', '', '| Tool | Result |', '|---|---|']
        for tool, r in report['checks'].items():
            compared = f" ({r['compared']} facts compared)" if 'compared' in r else ''
            lines.append(f"| `{tool}` | {('ok' + compared) if r['ok'] else 'FAILED: ' + r['last'].replace('|', '/')} |")
    if fixtures:
        lines += ['', '## Fixture tools', '', '| Tool | Result |', '|---|---|']
        for tool, r in fixtures.items():
            lines.append(f"| `{tool}` | {'ok' if r['ok'] else 'FAILED: ' + r['last'].replace('|', '/')} |")
    (builds / 'port_report.md').write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--new-exe', required=True)
    parser.add_argument('--version', required=True, help='the game version, for example 4.6.1')
    parser.add_argument('--label')
    parser.add_argument('--old-build', default='4_6_0_6b23d65a')
    parser.add_argument('--old-exe')
    parser.add_argument('--depots', help='the Steam depot manifests of the new build, as text')
    parser.add_argument('--workers', type=int, default=8)
    parser.add_argument('--checks', action='store_true', help="run every feature tool's check and discovery mode")
    parser.add_argument('--fixtures', action='store_true')
    parser.add_argument('--adapters', action='store_true')
    parser.add_argument('--build', action='store_true')
    parser.add_argument('--lock-file', type=Path, help='a lock file to hold while compiling')
    parser.add_argument('--suite', action='store_true')
    parser.add_argument('--report-only', action='store_true', help='rewrite the report from an existing port_report.json')
    args = parser.parse_args()
    report = port(args)
    apply_review(report['build_id'], Path(args.new_exe), report)
    if args.checks:
        run_checks(report, Path(args.new_exe))
    if args.fixtures:
        run_fixtures(report, Path(args.new_exe))
    write_report(report)
    counts = defaultdict(int)
    for f in report['features'].values():
        counts[f['status']] += 1
    print(f"{report['build_id']}: features " + ', '.join(f'{k} {v}' for k, v in sorted(counts.items())))
    for name, s in report['sections'].items():
        if s['status'] != 'unique':
            print(f"  section {name}: {s['status']}: " + '; '.join(f"{p['path']} {p['old']} ({p['reason']})"
                                                               for p in s['problems'] if p.get('severity') != 'note')[:600])
    for step in ('checks', 'fixtures'):
        for tool, r in report.get(step, {}).items():
            if not r['ok']:
                print(f'  {step} {tool}: {r["last"]}')
                for line in r.get('differ', [])[:5]:
                    print(f'      {line}')
    if args.adapters:
        done = subprocess.run([sys.executable, str(ROOT / 'tools' / 'generate_build_adapters.py')], cwd=ROOT, creationflags=NO_WINDOW)
        if done.returncode:
            return done.returncode
    if args.build:
        lock = args.lock_file
        if lock and lock.exists():
            raise SystemExit(f'{lock} is held: {lock.read_text(errors="replace").strip()}')
        try:
            if lock:
                lock.write_text(f'port_new_build {report["build_id"]} {time.strftime("%Y-%m-%d %H:%M")}\n')
            done = subprocess.run(['pwsh', '-NoProfile', '-File', str(ROOT / 'tools' / 'build.ps1'), '-OutputDirectory',
                                   str(ROOT / 'build-merged')], cwd=ROOT, creationflags=NO_WINDOW)
        finally:
            if lock and lock.exists():
                lock.unlink()
        if done.returncode:
            return done.returncode
    if args.suite:
        private = ROOT / 'research' / 'private' / report['build_id']
        done = subprocess.run(['pwsh', '-NoProfile', '-File', str(ROOT / 'tools' / 'test.ps1'), '-BuildId', report['build_id'],
                               '-FixtureDirectory', str(private), '-BuildDirectory', str(ROOT / 'build-merged'),
                               '-ReportPath', str(private / 'validation_build-merged.json')], cwd=ROOT, creationflags=NO_WINDOW)
        return done.returncode
    return 0


if __name__ == '__main__':
    sys.exit(main())
