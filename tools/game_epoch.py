"""The game epoch's two routines (src/game_epoch.hpp; an earlier change, backlog I8). Static only; the game is never launched.

    python tools/game_epoch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]

Without --write it checks the manifest's `game_epoch` section against the instructions and exits 1 on a difference;
with --write it puts the derived section into the manifest.

What the engine does (4.6.0):

- The load's key handler is the game state's virtual two slots after the gamestate writer (the writer's slot is
  0x2522c20, so 0x2522c30). It takes (game state, reader, key token): a save's reader calls it for each top-level key.
  The proof that it is the reader's: it names "Invalid open player event!", and it compares the key with the writer's
  own section key tokens (at least 30 of them appear as immediates in it).
- Galaxy generation is the one routine that names "Generating World! Specified Seed: ". It runs once per new game, and
  calls the routine that holds the direct call to the pathfinding table builder (research/Fleet Performance.md, 0xa9abc0).
"""
import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

from binary_query import Binary
from code_patches import rip_users, routine_of, string_rva, text_section
from extract_test_kernels import externals

MIN_SHARED_KEYS = 30


def anchors(binary, manifest):
    """The writer (the save sections' gamestate writer), its vtable slot (the one data word holding its address), the
    routine it writes each section key with (its most frequent call right after `mov edx, <key>`), and the pathfinding
    table builder's call site (the reviewed evidence). 4.6.0: 0x2e0c80, 0x2522c20, 0x1d61de0, 0xa9abc0."""
    from save_sections import writer_anchors
    writer = int(manifest['save_sections']['writer']['rva'], 16)
    slot, write_key = writer_anchors(binary, writer)
    return writer, slot, write_key, int(manifest['game_epoch']['evidence']['table_builder_site'], 16)


def record(binary, start, size):
    """A routine whose entry is detoured and whose bytes are hash-checked whole. The load key handler holds data past
    its instructions (a jump table), which no linear decode covers, so its external references are not listed: the
    DLL relies on none of them."""
    code = binary.read(start, size)
    try:
        found = [dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)]
    except SystemExit:
        found = []
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(), externals=found)


def decode(binary, start, size):
    return list(binary.cs.disasm(binary.read(start, size), start))


def derive(binary, manifest):
    problems = []
    WRITER, WRITER_SLOT, WRITE_KEY, TABLE_BUILDER_SITE = anchors(binary, manifest)
    LOAD_KEY_SLOT = WRITER_SLOT + 0x10
    text_rva, text = text_section(binary)
    slot = binary.read(LOAD_KEY_SLOT, 8)
    load_key = struct.unpack('<Q', slot)[0] - binary.pe.OPTIONAL_HEADER.ImageBase if slot else 0
    start, size = routine_of(binary, load_key)
    if start != load_key:
        problems.append(f'the slot after the writer does not hold a routine start ({load_key:#x})')
    ins = decode(binary, start, size)
    named = string_rva(binary, 'Invalid open player event!')
    if not any(u[0] >= start and u[0] < start + size for u in rip_users(binary, text_rva, text, named)):
        problems.append('the load key handler does not name "Invalid open player event!"')
    w_start, w_size = routine_of(binary, WRITER)
    writer = decode(binary, w_start, w_size)
    keys = set()
    for k, i in enumerate(writer):
        if i.mnemonic == 'call' and i.op_str == hex(WRITE_KEY):
            for x in reversed(writer[max(0, k - 4):k]):
                if x.mnemonic == 'mov' and x.op_str.startswith('edx, 0x'):
                    keys.add(int(x.op_str.split(', ')[1], 0))
                    break
    immediates = {int(v, 16) for i in ins for v in re.findall(r'0x[0-9a-f]+', i.op_str)}
    shared = len(keys & immediates)
    if shared < MIN_SHARED_KEYS:
        problems.append(f'the load key handler compares only {shared} of the writer\'s keys')
    world = string_rva(binary, 'Generating World! Specified Seed: ')
    users = {routine_of(binary, u[0]) for u in rip_users(binary, text_rva, text, world)}
    if len(users) != 1:
        problems.append(f'"Generating World!" is named by {len(users)} routines')
    new_start, new_size = next(iter(users)) if users else (0, 0)
    builder_host = routine_of(binary, TABLE_BUILDER_SITE)[0]
    calls = [i for i in decode(binary, new_start, new_size) if i.mnemonic == 'call' and i.op_str == hex(builder_host)]
    if len(calls) != 1:
        problems.append(f'galaxy generation does not call {builder_host:#x}, the routine with the table builder call')
    facts = dict(load_key=record(binary, start, size), new_game=record(binary, new_start, new_size),
                 evidence=dict(writer_keys=len(keys), shared_keys=shared, table_builder_site=hex(TABLE_BUILDER_SITE),
                               builder_host=hex(builder_host)))
    return facts, problems


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('--exe', required=True)
    p.add_argument('--manifest', required=True)
    p.add_argument('--write', action='store_true')
    args = p.parse_args()
    manifest = json.loads(Path(args.manifest).read_text(encoding='utf-8'))
    binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    facts, problems = derive(binary, manifest)
    if not problems and args.write:
        manifest['game_epoch'] = facts
        Path(args.manifest).write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
    elif not problems:
        held = manifest.get('game_epoch', {})
        problems += [f'{key}: the manifest differs from the instructions' for key in facts if held.get(key) != facts[key]]
    for problem in problems:
        print('MISMATCH:', problem)
    if not problems:
        e = facts['evidence']
        print(f'game_epoch: every fact matches (load key handler {facts["load_key"]["rva"]}, {e["shared_keys"]} of '
              f'{e["writer_keys"]} writer keys; galaxy generation {facts["new_game"]["rva"]})')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
