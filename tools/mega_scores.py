"""The megastructure placement search and the three routines it asks for every reachable system, proven from the
instructions for the feature mega_scores (second mask word). Static only; the game is never launched.

    python tools/mega_scores.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/mega_scores.py ... --write                         writes the manifest section
    python tools/mega_scores.py ... --fixture research/private/<id>  writes mega_scores.bin

What the engine does (4.6.1; research/Offload Framework.md, *The megastructure placement search*):

- The search (CAIInteriorMinister::FindBestPositionForMegaStructure, 4.6.1 0xce7dc0, 4.6.0 0xce6400; the routine the
  manifest's mega_afford_cache section already names find_best): (minister, out, type, ship, a5, seed, best). It builds
  the list of systems the ship reaches (E0 into [rsp + 0x50]: the entries at [rsp + 0x58], 16 bytes each, the system
  first; their count at [rsp + 0x64]), a scope of the ship on its frame ([rsp + 0x70]), a counter-based random state
  ([rbp + 0x128]: a counter seeded from its sixth argument), asks the minister's country (E9), and then calls the
  scoring routine once for each entry, in the list's order. rbp is rsp + 0x100, so [rbp + 0x130] is the home of its
  third argument, the megastructure type.
- The scoring routine (4.6.1 0xce7950, 4.6.0 0xce5f90; one caller, the search's loop): for one system it asks
    possible  E0 (type, country, system, ship scope, null)   the type's system check and its `possible` trigger
    queue     E1 (type, country, system, null, 0)            CanQueue, which asks CanAfford (mega_afford_cache)
    weight    E2 (type, &weight, country, system)            the type's `ai_weight` block, through the weight block
                                                            routine the AI weight cache hooks
  stops at the first false (or at a zero weight), then adds a random part to the weight from the shared counter, and
  keeps the best by the type's placement mode: the planet search (E14), a random entry of the system's own lists, or a
  random system. Only that last part writes anything outside its frame: the counter, the caller's best and its result.
  The three asks receive none of those.
- The engine's AI update runs this search on its workers (bench run N: 7.95 of 8.48 ms a game day off the main
  thread), so the three asks are already evaluated concurrently there, for different countries at once.

The feature replaces one run with a mid-routine hook and redirects three direct calls:
    fork      `mov rcx,[rbp+0x130]` in the search, right after the country is known and before the loop
    possible, queue, weight: the scoring routine's three `call rel32`
Each run is whole instructions, 5 to 16 bytes, moves no rsp, and no branch of the routine lands inside it; every call
of the search reaches its loop through the fork (the only branch into the stretch between them is the loop's own step).
REVIEWED_LINES names every line the layout in src/mega_scores.hpp was read from.

The fixture mega_scores.bin holds the search and the scoring routine, each with its unwind entry, unwind data and
externals, so the test runs them at their own RVAs over a model world, and the three asks' bytes for their hash checks.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import text_section
from component_weights import check_run, describe, direct_calls, normalized, shape, unwind_entry, users

SECTION = 'mega_scores'
NOTE = ('The megastructure placement search (search), the routine that scores one system (score_system), the three '
        'routines it asks (is_possible, can_queue, ai_weight), the run the fork hook replaces and where it resumes, the '
        'three direct calls the serve redirects, and the script profiler\'s flag. Proven by tools/mega_scores.py.')
# The routines' instructions, globals and callees named by order (normalized). Each is the same on every build
# except CanQueue, which is one of REVIEWED_QUEUE_SHAPES.
REVIEWED_SEARCH_SHAPE = 'a958f6c30de91506'
REVIEWED_SCORE_SHAPE = 'b4baa440279bdb39'
REVIEWED_POSSIBLE_SHAPE = 'b0b4c6daf57dbd77'
REVIEWED_QUEUE_SHAPES = (
    'e50cdfde7d399aed',     # 4.6.0, 4.6.1
    # 4.6.2: the same instructions; the country grew 0x40 bytes, so its two reads of the country's lists (+0x52,
    # +0x59) are 0x40 higher. No reviewed line names them.
    '99e0f832b60de4bb',
)
REVIEWED_WEIGHT_SHAPE = '2958f29b1efdde17'
FORK_RUN = (0x23f, 7)
FORK_RESUME, LOOP_HEAD, LOOP_STEP, LOOP_CALL = 0x246, 0x271, 0x2be, 0x2ab
CALLS = dict(possible_call=0x49, queue_call=0x67, weight_call=0x88)

# (routine, offset, normalized instruction). Globals and callees are named by their order of first appearance in the
# routine (G0, E1, ...); inner branches by their target's offset.
REVIEWED_LINES = (
    # The search's frame: three argument homes, seven pushes, rbp = rsp + 0x100 once 0x1e0 more is taken. So
    # [rbp + 0x120] is the minister (rcx), [rbp + 0x130] the type (r8).
    ('search', 0x0, 'mov qword ptr [rsp + 0x20], rbx'), ('search', 0x5, 'mov qword ptr [rsp + 0x18], r8'),
    ('search', 0xa, 'mov qword ptr [rsp + 8], rcx'), ('search', 0xf, 'push rbp'), ('search', 0x10, 'push rsi'),
    ('search', 0x11, 'push rdi'), ('search', 0x12, 'push r12'), ('search', 0x14, 'push r13'), ('search', 0x16, 'push r14'),
    ('search', 0x18, 'push r15'), ('search', 0x1a, 'lea rbp, [rsp - 0xe0]'), ('search', 0x22, 'sub rsp, 0x1e0'),
    ('search', 0x29, 'mov r15, r9'), ('search', 0x2c, 'mov rsi, rdx'), ('search', 0x2f, 'mov r14, rcx'),
    # The list of systems the ship reaches, built into [rsp + 0x50] from the ship.
    ('search', 0x32, 'mov rdx, r9'), ('search', 0x35, 'lea rcx, [rsp + 0x50]'), ('search', 0x3a, 'call EXTE0'),
    # The ship's scope: the plain scope table at [rsp + 0x70], its kind and the ship's id.
    ('search', 0xd5, 'lea rax, [G3]'), ('search', 0xdc, 'mov qword ptr [rsp + 0x70], rax'),
    ('search', 0x21c, 'mov eax, dword ptr [r15 + 0x30]'), ('search', 0x229, 'mov dword ptr [rbp - 0x80], eax'),
    # The country, the fork run, and the stretch to the loop: the entries and their count.
    ('search', 0x234, 'mov rcx, r14'), ('search', 0x237, 'call EXTE9'), ('search', 0x23c, 'mov r12, rax'),
    ('search', 0x23f, 'mov rcx, qword ptr [rbp + 0x130]'), ('search', 0x246, 'lea r13, [rcx + 0x2558]'),
    ('search', 0x24d, 'movsxd rdi, dword ptr [rsp + 0x64]'), ('search', 0x252, 'shl rdi, 4'),
    ('search', 0x256, 'mov rbx, qword ptr [rsp + 0x58]'), ('search', 0x25b, 'add rdi, rbx'),
    ('search', 0x25e, 'cmp rbx, rdi'), ('search', 0x261, 'je +0x2c0'),
    # The loop: the scoring routine's arguments, the call, the step.
    ('search', 0x271, 'mov qword ptr [rsp + 0x48], r13'), ('search', 0x276, 'mov qword ptr [rsp + 0x40], rsi'),
    ('search', 0x27b, 'mov qword ptr [rsp + 0x38], r14'), ('search', 0x280, 'mov qword ptr [rsp + 0x30], r15'),
    ('search', 0x285, 'lea rax, [rbp + 0x128]'), ('search', 0x28c, 'mov qword ptr [rsp + 0x28], rax'),
    ('search', 0x291, 'mov rax, qword ptr [rbx]'), ('search', 0x294, 'mov qword ptr [rsp + 0x20], rax'),
    ('search', 0x299, 'mov r9, r12'), ('search', 0x29c, 'lea r8, [rsp + 0x70]'), ('search', 0x2a1, 'mov rdx, rcx'),
    ('search', 0x2a4, 'mov rcx, qword ptr [rbp + 0x120]'), ('search', 0x2ab, 'call EXTE10'),
    ('search', 0x2b0, 'add rbx, 0x10'), ('search', 0x2b4, 'cmp rbx, rdi'),
    ('search', 0x2b7, 'mov rcx, qword ptr [rbp + 0x130]'), ('search', 0x2be, 'jne +0x271'),
    # The scoring routine: its arguments kept, then the three asks.
    ('score', 0x25, 'mov rsi, r9'), ('score', 0x28, 'mov rbx, rdx'), ('score', 0x2b, 'mov r12, rcx'),
    ('score', 0x2e, 'xor r13d, r13d'), ('score', 0x31, 'mov qword ptr [rsp + 0x20], r13'), ('score', 0x36, 'mov r9, r8'),
    ('score', 0x39, 'mov rdi, qword ptr [rbp + 0x90]'), ('score', 0x40, 'mov r8, rdi'), ('score', 0x43, 'mov rdx, rsi'),
    ('score', 0x46, 'mov rcx, rbx'), ('score', 0x49, 'call EXTE0'), ('score', 0x4e, 'test al, al'),
    ('score', 0x50, 'je +0x451'),
    ('score', 0x56, 'mov byte ptr [rsp + 0x20], r13b'), ('score', 0x5b, 'xor r9d, r9d'), ('score', 0x5e, 'mov r8, rdi'),
    ('score', 0x61, 'mov rdx, rsi'), ('score', 0x64, 'mov rcx, rbx'), ('score', 0x67, 'call EXTE1'),
    ('score', 0x6c, 'test al, al'), ('score', 0x6e, 'je +0x451'),
    ('score', 0x74, 'mov r15, qword ptr [rbx + 0x2d8]'), ('score', 0x7b, 'mov r9, rdi'), ('score', 0x7e, 'mov r8, rsi'),
    ('score', 0x81, 'lea rdx, [rbp]'), ('score', 0x85, 'mov rcx, rbx'), ('score', 0x88, 'call EXTE2'),
    ('score', 0x8d, 'mov rcx, qword ptr [rbp]'), ('score', 0x91, 'test rcx, rcx'), ('score', 0x94, 'je +0x451'),
    # The three asks: their arguments kept, and the script profiler's flag before their profiler paths.
    ('possible', 0x1f, 'mov r15, r9'), ('possible', 0x22, 'mov rsi, r8'), ('possible', 0x25, 'mov r13, rdx'),
    ('possible', 0x28, 'mov r14, rcx'), ('possible', 0x3b7, 'cmp byte ptr [G7], 0'),
    ('weight', 0x1f, 'mov r15, r9'), ('weight', 0x22, 'mov r13, r8'), ('weight', 0x25, 'mov r14, rdx'),
    ('weight', 0x28, 'mov rsi, rcx'), ('weight', 0x38d, 'cmp byte ptr [G6], r12b'),
    ('weight', 0x4a0, 'lea rcx, [rsi + 0x2520]'), ('weight', 0x4a7, 'lea r8, [rbp - 0x70]'),
    ('weight', 0x4ab, 'mov rdx, r14'), ('weight', 0x626, 'mov rax, r14'),
    ('queue', 0x21, 'mov rbp, r9'), ('queue', 0x24, 'mov r14, r8'), ('queue', 0x27, 'mov rbx, rdx'),
    ('queue', 0x2a, 'mov rsi, rcx'),
)
# The ship scope's bytes the feature compares around every pass (the scope object, up to its last field at +0x168).
SCOPE_BYTES = 0x170


def literal_pair(binary, text_rva, text, first, second):
    return users(binary, text_rva, text, first) & users(binary, text_rva, text, second)


def discover(binary, manifest):
    text_rva, text = text_section(binary)
    mega = manifest.get('mega_afford_cache', {})
    if 'find_best' not in mega or 'evidence' not in mega:
        raise SystemExit('the manifest has no reviewed mega_afford_cache section (find_best)')
    search = int(mega['find_best']['rva'], 16)
    span = binary.enclosing(search)
    if not span or span[0] != search:
        raise SystemExit(f'search {search:#x}: not the start of a routine')
    slines, snames, sins = normalized(binary, search, span[1])
    call = next((i for i in sins if i.address == search + LOOP_CALL), None)
    if call is None or call.mnemonic != 'call':
        raise SystemExit('search: no call at the loop\'s reviewed place')
    score = call.operands[0].imm
    score_end = binary.enclosing(score)[1]
    clines, cnames, cins = normalized(binary, score, score_end)
    if direct_calls(binary, text_rva, text, score) != [search + LOOP_CALL]:
        raise SystemExit('score: called other than once, from the search\'s loop')
    callees = {}
    for key, offset in CALLS.items():
        c = next((i for i in cins if i.address == score + offset), None)
        if c is None or c.mnemonic != 'call':
            raise SystemExit(f'score+{offset:#x}: not a direct call')
        callees[key] = c.operands[0].imm
    spans = {k: binary.enclosing(v) for k, v in callees.items()}
    for k, v in callees.items():
        if not spans[k] or spans[k][0] != v:
            raise SystemExit(f'{k}: {v:#x} is not the start of a routine')
    plines, pnames, _ = normalized(binary, *spans['possible_call'])
    qlines, qnames, _ = normalized(binary, *spans['queue_call'])
    wlines, wnames, wins = normalized(binary, *spans['weight_call'])
    shapes = dict(search=shape(slines)[:16], score=shape(clines)[:16], possible=shape(plines)[:16],
                  queue=shape(qlines)[:16], weight=shape(wlines)[:16])
    reviewed = dict(search=(REVIEWED_SEARCH_SHAPE,), score=(REVIEWED_SCORE_SHAPE,), possible=(REVIEWED_POSSIBLE_SHAPE,),
                    queue=REVIEWED_QUEUE_SHAPES, weight=(REVIEWED_WEIGHT_SHAPE,))
    if any(shapes[k] not in reviewed[k] for k in shapes):
        raise SystemExit(f'the routines do not have the reviewed shape ({shapes}); review tools/mega_scores.py')
    by = dict(search=slines, score=clines, possible=plines, queue=qlines, weight=wlines)
    for routine, offset, expected in REVIEWED_LINES:
        got = by[routine].get(offset)
        if got != expected:
            raise SystemExit(f'{routine}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    # Which routine each ask is: the two that name their script block, and CanQueue from the cache's reviewed chain.
    if spans['possible_call'] not in literal_pair(binary, text_rva, text, b'megastructure.', b'.possible'):
        raise SystemExit('possible: it does not name "megastructure." and ".possible"')
    if spans['weight_call'] not in literal_pair(binary, text_rva, text, b'megastructure.', b'.ai_weight'):
        raise SystemExit('weight: it does not name "megastructure." and ".ai_weight"')
    chain = [int(x, 16) for x in mega['evidence']['call_chain']]
    if chain[:3] != [search, score, callees['queue_call']]:
        raise SystemExit('queue: not CanQueue of the mega_afford_cache section\'s reviewed chain')
    # The profiler's flag both asks test is the one the component weights' section names; the weight's block is the
    # routine the AI weight cache hooks.
    flag = manifest.get('component_weights', {}).get('profiler_flag_global')
    if flag is None or int(flag, 16) != pnames['G7'] or int(flag, 16) != wnames['G6']:
        raise SystemExit('the asks\' profiler flag is not the component weights\' reviewed one')
    block = next(i for i in wins if i.address == spans['weight_call'][0] + 0x4ae)
    factor = manifest.get('ai_weight_cache', {}).get('weight_factor', {}).get('rva')
    if block.mnemonic != 'call' or factor is None or int(factor, 16) != block.operands[0].imm:
        raise SystemExit('weight: its block is not the AI weight cache\'s reviewed weight_factor')
    if snames['G3'] != int(manifest['ai_weight_cache']['scope_table'], 16):
        raise SystemExit('search: the ship\'s scope is not a plain scope object (ai_weight_cache.scope_table)')
    # Every call of the search reaches its loop through the fork: the only branch into the stretch from the fork's end
    # to the loop head is the loop's own step.
    into = [i.address - search for i in sins if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands and
            i.operands[0].type == capstone.CS_OP_IMM and search + FORK_RESUME <= i.operands[0].imm <= search + LOOP_HEAD]
    if into != [LOOP_STEP]:
        raise SystemExit(f'search: the loop is entered other than through the fork and its own step ({into})')
    check_run('search.fork', search, sins, *FORK_RUN)
    result = dict(search=describe(binary, search, span[1] - search), score_system=describe(binary, score, score_end - score),
                  is_possible=describe(binary, spans['possible_call'][0], spans['possible_call'][1] - spans['possible_call'][0]),
                  can_queue=describe(binary, spans['queue_call'][0], spans['queue_call'][1] - spans['queue_call'][0]),
                  ai_weight=describe(binary, spans['weight_call'][0], spans['weight_call'][1] - spans['weight_call'][0]),
                  shape=shapes, profiler_flag_global=hex(pnames['G7']), scope_bytes=hex(SCOPE_BYTES))
    result['fork'] = dict(site=hex(search + FORK_RUN[0]), length=FORK_RUN[1],
                          original=binary.read(search + FORK_RUN[0], FORK_RUN[1]).hex())
    result['fork_resume'] = hex(search + FORK_RESUME)
    for key, offset in CALLS.items():
        result[key] = hex(score + offset)
    return result


def strip_notes(section):
    return {k: v for k, v in (section or {}).items() if k != 'note'}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--write', action='store_true', help='write the manifest section')
    parser.add_argument('--fixture', type=Path, help='write mega_scores.bin into this folder')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary, manifest)
    if args.write:
        manifest[SECTION] = dict(note=NOTE, **found)
        ending = '\r\n' if b'\r\n' in args.manifest.read_bytes()[:4096] else '\n'
        args.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline=ending)
        print(f'{SECTION}: wrote the section into {args.manifest}')
    elif strip_notes(manifest.get(SECTION)) != found:
        raise SystemExit(f'{SECTION}: the manifest differs from the instructions')
    if args.fixture:
        # mega_scores.bin: b'SMTMSC01'; the routine count; per routine (search, score_system, is_possible, can_queue,
        # ai_weight): rva, size, bytes, its function table entry (begin, end, unwind rva), the unwind data's size and
        # bytes, the external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target. The
        # three asks are carried for their hash checks only (the test runs models over them), so their externals are
        # not listed.
        kinds = dict(call=0, jump=1, rip=2, gs=3)
        data = bytearray(b'SMTMSC01')
        blocks = [found['search'], found['score_system']] + [dict(found[k], externals=[]) for k in
                                                              ('is_possible', 'can_queue', 'ai_weight')]
        data += struct.pack('<I', len(blocks))
        for b in blocks:
            rva, size = int(b['rva'], 16), b['size']
            (begin, end, unwind), unwind_bytes = unwind_entry(binary, rva)
            if begin != rva:
                raise SystemExit(f'{rva:#x}: its function table entry begins elsewhere')
            data += struct.pack('<QI', rva, size) + binary.read(rva, size)
            data += struct.pack('<IIII', begin, end, unwind, len(unwind_bytes)) + unwind_bytes
            data += struct.pack('<I', len(b['externals']))
            for e in b['externals']:
                data += struct.pack('<IIQ', kinds[e['kind']], int(e['offset'], 16), int(e['target'], 16))
        args.fixture.mkdir(parents=True, exist_ok=True)
        (args.fixture / 'mega_scores.bin').write_bytes(bytes(data))
        (args.fixture / 'mega_scores_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='mega_scores.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(blocks)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote mega_scores.bin with {len(blocks)} routines; game was not launched')
    print(f'{SECTION}: search {found["search"]["rva"]} ({found["search"]["size"]} bytes), score_system '
          f'{found["score_system"]["rva"]}, asks {found["is_possible"]["rva"]} {found["can_queue"]["rva"]} '
          f'{found["ai_weight"]["rva"]}, profiler flag {found["profiler_flag_global"]}')


if __name__ == '__main__':
    main()
