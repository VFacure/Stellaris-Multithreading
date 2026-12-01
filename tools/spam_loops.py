"""The spam guard's retry loops: four engine loops that try up to 100 times to make something, each with the run of
instructions that decides whether it tries again. Static only; the game is never started.

    python tools/spam_loops.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]
    python tools/spam_loops.py --exe <stellaris.exe> --manifest <manifest> --fixture <folder>

Without --write it checks the manifest's `spam_guard.loops` against the instructions and exits 1 on a difference; with
--write it puts the derived list there. --fixture writes spam_loops.bin: each loop's whole routine (the test checks
its reviewed hash, then runs the control run and the branch after it, landing at the loop's two exits).

The loops (4.6.0 addresses):
- name_pick, `namelist.cpp` (0x504d90): draws a name from a name list until the name is not empty. Control run at
  0x504fa2: `inc ebx; cmp ebx, 100; jl <next try>`; after 100 tries the routine returns the empty name.
- name_unique, `namelist.cpp` (0x50b7f0): draws a name until no existing one equals it. Control run at 0x50bc12:
  `inc r15d; cmp r15d, 100; mov rbx, [rbp+0x60]`, then `mov esi, 0; jl <next try>`; after 100 duplicates the routine
  returns a default name.
- species_name, `species.cpp` (0x4fce60): draws a species name until no species uses it. Control run at 0x4fcffb:
  `cmp r15d, 100; lea rax, [species.cpp]`, then `jl <next try>`; after 100 used names it keeps the last one drawn.
- species_traits, `species.cpp` (0x4f5580): draws random traits until a set is valid. Control run at the loop's top,
  0x4f59a0: `test ebx, ebx; jle <fallback>` with ebx counting 100 tries down; at 0 it takes its fallback branch.

Each run is replaced by a mid-routine hook (src/mid_hook.hpp) that does the run's work exactly and counts one try. When
the spam guard has cut the loop's call site, the hook leaves through the engine's own exhaustion branch: the state the
engine itself reaches when every try fails. The proof per run: its bytes are whole instructions, no branch of the
routine lands inside it, it does not move rsp, and the instruction it resumes at does not read flags the hook does not
set (the hook sets the flags of the run's compare).

CColonyCarrier::RandomizeDeposits (0xde5940) is not one of them: its loop places the deposits still missing up to
NGameplay.MIN_BLOCKED_DEPOSITS, one per pass, so every pass makes progress (research/Spam Guard.md).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

import capstone

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_map import Image  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
BOUND = 100
# kind: name, byte pattern (the control run and what follows), the source file its routine names, and the run's length.
LOOPS = [
    ('name_pick', rb'\xff\xc3\x83\xfb\x64\x0f\x8c....', 'namelist.cpp'),
    ('name_unique', rb'\x41\xff\xc7\x41\x83\xff\x64\x48\x8b\x5d\x60\xbe\x00\x00\x00\x00\x0f\x8c....', 'namelist.cpp'),
    ('species_name', rb'\x41\x83\xff\x64\x48\x8d\x05....\x0f\x8c....', 'species.cpp'),
    ('species_traits', rb'\xbb\x64\x00\x00\x00(?:\x0f\x1f\x40\x00|\x90|\x66\x90){0,3}\x85\xdb\x0f\x8e....', 'species.cpp'),
]
MAGIC = b'SMTSPL02'


def rel32(image: Image, at: int) -> int:
    return at + 4 + struct.unpack('<i', image.read(at, 4))[0]


def text_blob(image: Image):
    text = next(s for s in image.sections if s['code'])
    return text['va'], image.data[text['raw']:text['raw'] + text['raw_size']]


def routine_of(image: Image, rva: int) -> tuple[int, int]:
    import bisect
    i = bisect.bisect_right([r[0] for r in image.ranges], rva) - 1
    begin, end = image.ranges[i]
    if not begin <= rva < end:
        raise SystemExit(f'{rva:#x} is not inside an unwind-described routine')
    root = image.root(begin)
    return root, image.extent(root)


def names_file(image: Image, start: int, size: int, file: str) -> bool:
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    for ins in md.disasm(image.read(start, size), start):
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                target = ins.address + ins.size + op.mem.disp
                if image.read(target, 120).split(b'\0')[0].endswith(file.encode()):
                    return True
    return False


def branches_into(image: Image, start: int, size: int, site: int, length: int) -> list[int]:
    """Branch targets of the routine that land inside the run past its first byte."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    bad = []
    for ins in md.disasm(image.read(start, size), start):
        if (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)) and ins.operands and \
                ins.operands[0].type == capstone.CS_OP_IMM and site < ins.operands[0].imm < site + length:
            bad.append(ins.address)
    return bad


def reads_flags(image: Image, rva: int) -> bool:
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    ins = next(md.disasm(image.read(rva, 16), rva))
    regs_read, _ = ins.regs_access()
    return capstone.x86.X86_REG_EFLAGS in regs_read or ins.mnemonic.startswith(('j', 'cmov', 'set', 'adc', 'sbb'))


def derive(image: Image) -> tuple[list[dict], list[str]]:
    base, blob = text_blob(image)
    loops, problems = [], []
    for kind, pattern, file in LOOPS:
        hits = [base + m.start() for m in re.finditer(pattern, blob, re.S)]
        if len(hits) != 1:
            problems.append(f'{kind}: {len(hits)} matches of its control run (expected 1)')
            continue
        hit = hits[0]
        lea_target = 0
        if kind == 'name_pick':
            site, length = hit, 11
            again, done = rel32(image, hit + 7), hit + 11
            window = 11
        elif kind == 'name_unique':
            site, length = hit, 11
            again, done = rel32(image, hit + 18), hit + 22
            window = 22
        elif kind == 'species_name':
            site, length = hit, 11
            lea_target = rel32(image, hit + 7)
            again, done = rel32(image, hit + 13), hit + 17
            window = 17
        else:  # species_traits: the run is the `test ebx, ebx; jle` after `mov ebx, 100`
            site = hit + image.read(hit, 16).index(b'\x85\xdb')
            length = 8
            again, done = site + 8, rel32(image, site + 4)
            window = 8
        start, size = routine_of(image, site)
        if not names_file(image, start, size, file):
            problems.append(f'{kind}: the routine {start:#x} does not name {file}')
        inside = branches_into(image, start, size, site, length)
        if inside:
            problems.append(f'{kind}: branches land inside the run at {", ".join(hex(b) for b in inside)}')
        resume = site + length
        if kind in ('name_pick', 'species_traits'):
            for where in (again, done):
                if reads_flags(image, where):
                    problems.append(f'{kind}: {where:#x} reads flags the hook does not keep')
        code = image.read(start, size)
        loops.append(dict(kind=kind, routine=dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest()),
                          site=hex(site), length=length, original=image.read(site, length).hex(), resume=hex(resume),
                          again=hex(again), done=hex(done), window=window, lea_target=hex(lea_target), bound=BOUND))
    return loops, problems


def fixture(image: Image, manifest: dict, folder: Path) -> None:
    loops = manifest['spam_guard']['loops']
    data = bytearray(MAGIC) + struct.pack('<I', len(loops))
    for loop in loops:
        site = int(loop['site'], 16)
        if image.read(site, loop['length']).hex() != loop['original']:
            raise SystemExit(f'{loop["kind"]}: the run differs from the reviewed one')
        start, size = int(loop['routine']['rva'], 16), loop['routine']['size']
        code = image.read(start, size)
        if hashlib.sha256(code).hexdigest() != loop['routine']['sha256']:
            raise SystemExit(f'{loop["kind"]}: the routine differs from the reviewed one')
        kinds = [k for k, _, _ in LOOPS]
        # kind, run length, window length, site, resume, again, done, lea target, routine rva, routine size, its bytes
        data += struct.pack('<IIIQQQQQQI', kinds.index(loop['kind']), loop['length'], loop['window'], site,
                            int(loop['resume'], 16), int(loop['again'], 16), int(loop['done'], 16),
                            int(loop['lea_target'], 16), start, size)
        data += code
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'spam_loops.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=image.sha256, game_launched=False,
                  fixture='spam_loops.bin', sha256=hashlib.sha256(data).hexdigest())
    (folder / 'spam_loops_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Wrote spam_loops.bin ({len(loops)} loops); game was not launched')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--fixture', type=Path)
    args = parser.parse_args()
    raw = args.manifest.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    image = Image(Path(args.exe))
    if image.sha256 != manifest['executable']['sha256']:
        raise SystemExit('The manifest names another executable')
    if args.fixture:
        fixture(image, manifest, args.fixture)
        return 0
    loops, problems = derive(image)
    if not problems and args.write:
        manifest.setdefault('spam_guard', {})['loops'] = loops
        nl = '\r\n' if '\r\n' in raw else '\n'
        args.manifest.write_bytes((json.dumps(manifest, indent=2) + '\n').replace('\n', nl).encode('utf-8'))
    elif not problems and manifest.get('spam_guard', {}).get('loops') != loops:
        problems.append('the manifest spam_guard.loops differ from the instructions')
    for problem in problems:
        print('MISMATCH:', problem)
    if problems:
        return 1
    print('spam_loops: ' + ', '.join(f"{l['kind']} {l['site']} in {l['routine']['rva']}" for l in loops))
    return 0


if __name__ == '__main__':
    sys.exit(main())
