"""Discovery, manifest check and test fixture for the map end guard (feature map_end_guard). Static only; the game is
never launched.

    python tools/map_end_guard.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]
    python tools/map_end_guard.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                  --output research/private/<id>

The engine keeps small hash sets of 4-byte ids in a Robin Hood table: an array of 8-byte slots whose first byte is the
probe distance plus one (0 = empty), and one more slot past the last probe position whose first byte is 0xff, the end
marker. Its iterations skip empty slots with no bound (`add r, 8 ; cmp byte [r], 0 ; je`) and stop only when they reach
the end pointer, slots + (mask + 1 + extra) * 8, so they rely on that marker. A task that merges these sets in parallel
(the "merge task" below) ran off a table whose marker was 0 and crashed: the guard restores the marker before the
engine iterates.

What this tool proves on an executable, from its instructions:

- The merge task is the one routine with `mov rdi, [r8 + chain]` that also loads the head as [[rcx + context] + head],
  indexes 40-byte records by `lea rbp, [r15 + r15*4]` (the second argument), reads slots, mask and extra at +8, +0x14
  and +0x18 of a record, and computes the end as slots + (mask + 1 + extra) * 8 (`inc eax ; add eax, ecx ; cdqe ;
  lea r, [rdx + rax*8]`). It walks the chain [obj + chain] and then the head, each at the same record index.
- It holds four unbounded skip loops (three over the merged sets, one over the head's), and calls one insert routine.
- The insert routine's grow allocates (extra + 1 + capacity) slots through the table's allocator, zeroes the first
  byte of every slot up to capacity + extra, and writes 0xff to the last one (`mov byte ptr [rcx], 0xff`). So the
  marker is inside the table's own allocation, at index mask + 1 + extra, written by the engine itself.

The routine's extent is its unwind entry and every chained entry that follows it without a gap.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

LAYOUT = {'context': 0x30, 'head': 0x40, 'chain': 0x580, 'stride': 40, 'slots': 0x8, 'mask': 0x14, 'extra': 0x18}
CHAIN_LOAD = re.compile(r'^mov (\w+), qword ptr \[r8 \+ (0x[0-9a-f]+)\]$')


def fail(message: str):
    raise SystemExit(f'map_end_guard: {message}')


def unwind_chunks(binary: Binary):
    """(begin, end, chained) of every unwind entry, sorted."""
    pe = binary.pe
    if not hasattr(pe, 'DIRECTORY_ENTRY_EXCEPTION'):
        import pefile
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
    out = []
    for e in pe.DIRECTORY_ENTRY_EXCEPTION:
        info = e.struct.UnwindData
        flags = binary.read(info, 1)[0] >> 3
        out.append((e.struct.BeginAddress, e.struct.EndAddress, bool(flags & 4)))
    return sorted(out)


def extent(chunks, entry: int) -> int:
    """The routine's size: its entry chunk plus every chained chunk that follows without a gap."""
    i = next((k for k, c in enumerate(chunks) if c[0] == entry), None)
    if i is None or chunks[i][2]:
        fail(f'{entry:#x} is not the start of a primary unwind entry')
    end = chunks[i][1]
    for begin, stop, chained in chunks[i + 1:]:
        if begin != end or not chained:
            break
        end = stop
    return end - entry


def lines(binary: Binary, rva: int, size: int):
    return [(ins.address, f'{ins.mnemonic} {ins.op_str}'.strip()) for ins in binary.cs.disasm(binary.read(rva, size), rva)]


def find_merge_task(binary: Binary, chunks):
    """The one primary routine whose code loads the chain as `mov reg, [r8 + chain]` and matches every rule above."""
    text = next(s for s in binary.pe.sections if s.Name.startswith(b'.text'))
    data = binary.read(text.VirtualAddress, text.Misc_VirtualSize)
    found = []
    for m in re.finditer(rb'\x49\x8b[\x80-\xbf]\x80\x05\x00\x00', data):   # mov r64, [r8 + 0x580]
        at = text.VirtualAddress + m.start()
        primary = [c for c in chunks if c[0] <= at < c[1]]
        if not primary:
            continue
        # walk back over chained chunks to the primary entry
        k = chunks.index(primary[0])
        while chunks[k][2]:
            k -= 1
        entry = chunks[k][0]
        size = extent(chunks, entry)
        if entry + size <= at:
            continue
        if check_merge_task(binary, entry, size, quiet=True):
            found.append((entry, size))
    found = sorted(set(found))
    if len(found) != 1:
        fail(f'expected one merge task, found {[hex(f[0]) for f in found]}')
    return found[0]


def check_merge_task(binary: Binary, entry: int, size: int, quiet: bool = False):
    """Every rule of the module docstring for the routine at entry; returns its insert routine, or None when quiet."""
    code = [t for _, t in lines(binary, entry, size)]
    joined = '\n'.join(code)
    L = LAYOUT
    rules = {
        'head': re.search(rf'mov rax, qword ptr \[rcx \+ {L["context"]:#x}\]\n(?:.*\n)?mov r8, qword ptr \[rax \+ {L["head"]:#x}\]', joined),
        'chain start': re.search(rf'mov rdi, qword ptr \[r8 \+ {L["chain"]:#x}\]', joined),
        'chain next': re.search(rf'mov rdi, qword ptr \[rdi \+ {L["chain"]:#x}\]', joined),
        'record index': re.search(r'lea rbp, \[r15 \+ r15\*4\]', joined),
        'index argument': re.search(r'mov r15d, edx', joined),
        'slots': re.search(rf'mov rdx, qword ptr \[rdi \+ rbp\*8 \+ {L["slots"]}\]', joined),
        'end': re.search(rf'mov eax, dword ptr \[rdi \+ rbp\*8 \+ {L["mask"]:#x}\]\nmovzx ecx, byte ptr \[rdi \+ rbp\*8 \+ {L["extra"]:#x}\]\n'
                         r'inc eax\nadd eax, ecx\ncdqe\nlea rsi, \[rdx \+ rax\*8\]', joined),
        'head end': re.search(rf'mov eax, dword ptr \[r8 \+ r12\*8 \+ {L["mask"]:#x}\]\nmovzx ecx, byte ptr \[r8 \+ r12\*8 \+ {L["extra"]:#x}\]\n'
                              r'inc eax\nadd eax, ecx\ncdqe\nlea rdi, \[r9 \+ rax\*8\]', joined),
    }
    skips = re.findall(r'add (\w+), 8\ncmp byte ptr \[\1\], 0\nje ', joined)
    calls = [int(t.split()[1], 16) for t in code if re.fullmatch(r'call 0x[0-9a-f]+', t)]
    missing = [name for name, ok in rules.items() if not ok]
    if missing or len(skips) != 4 or len(set(calls)) != 2:
        if quiet:
            return None
        fail(f'merge task {entry:#x}: rules not met {missing}, {len(skips)} unbounded skip loops, calls {[hex(c) for c in set(calls)]}')
    # The insert is the call made with the key in the loop: the one that is not the copy routine (memcpy-like, called
    # once with r8 = count * 8). The insert is called right before `add rbx, 8`.
    insert = None
    listing = lines(binary, entry, size)
    for k, (address, t) in enumerate(listing[:-1]):
        if re.fullmatch(r'call 0x[0-9a-f]+', t) and listing[k + 1][1] == 'add rbx, 8':
            insert = int(t.split()[1], 16)
    if insert is None:
        if quiet:
            return None
        fail(f'merge task {entry:#x}: no insert call before the skip loop')
    return insert


def check_marker_contract(binary: Binary, chunks, insert: int):
    """The insert's grow writes 0xff to the last slot of a fresh (extra + 1 + capacity)-slot allocation."""
    size = extent(chunks, insert)
    calls = [int(t.split()[1], 16) for _, t in lines(binary, insert, size) if re.fullmatch(r'call 0x[0-9a-f]+', t)]
    for grow in dict.fromkeys(calls):
        # the grow's first chunk can be short; read the code up to the next primary entry
        nxt = next(c[0] for c in chunks if c[0] > grow and not c[2])
        listing = '\n'.join(t for _, t in lines(binary, grow, nxt - grow))
        sizing = re.search(r'mov byte ptr \[rsi \+ 0x18\], dl\n(?:.*\n){0,12}?lea eax, \[rdx \+ 1\]\nadd eax, ebx\nmovsxd rdx, eax\nshl rdx, 3\ncall r9', listing)
        clear = re.search(r'mov byte ptr \[rax\], 0\nadd rax, 8\ncmp rax, rcx\njne 0x[0-9a-f]+\nmov byte ptr \[rcx\], 0xff', listing)
        if sizing and clear:
            return grow
    fail(f'insert {insert:#x}: no grow routine that allocates extra + 1 + capacity slots and writes the 0xff end marker')


def discover(binary: Binary):
    chunks = unwind_chunks(binary)
    entry, size = find_merge_task(binary, chunks)
    insert = check_merge_task(binary, entry, size)
    grow = check_marker_contract(binary, chunks, insert)
    code = binary.read(entry, size)
    return {
        'merge_task': {'rva': hex(entry), 'size': size, 'sha256': hashlib.sha256(code).hexdigest(),
                       'externals': [dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, entry)]},
        'insert': hex(insert), 'grow': hex(grow),
        'layout': {k: (v if k == 'stride' else hex(v)) for k, v in LAYOUT.items()},
        'note': ('The parallel task that merges per-object Robin Hood id sets into a head object, one record index per '
                 'task item. Its iterations skip empty slots without a bound and stop at slots + (mask + 1 + extra) * 8, '
                 'where the grow routine writes the 0xff end marker. Hooked at entry: a table whose marker is 0 gets it '
                 'back before the engine iterates (src/map_end_guard.hpp).'),
    }


def fixture(binary: Binary, manifest_path: Path, output: Path):
    """map_end_guard.bin: b'SMTMEG01', size, external count, the merge task's bytes, then (kind, offset, displacement
    offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        fail('the manifest names another executable')
    routine = manifest['map_end_guard']['merge_task']
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if hashlib.sha256(code).hexdigest() != routine['sha256']:
        fail('merge task bytes differ from the reviewed manifest')
    records = external_records(binary, code, rva)
    data = bytearray(b'SMTMEG01') + struct.pack('<QII', rva, size, len(records)) + code
    for kind, offset, disp, target in records:
        data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'map_end_guard.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='map_end_guard.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'map_end_guard_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote map_end_guard.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest_path = args.fixture or args.manifest
    if not manifest_path:
        parser.error('supply --manifest or --fixture')
    manifest_text = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(manifest_text)
    binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    if args.fixture:
        if not args.output:
            parser.error('--fixture needs --output')
        fixture(binary, args.fixture, args.output)
        return
    found = discover(binary)
    if args.write:
        manifest['map_end_guard'] = found
        crlf = '\r\n' in manifest_text
        text = json.dumps(manifest, indent=2) + '\n'
        if crlf:
            text = text.replace('\n', '\r\n')
        manifest_path.write_bytes(text.encode('utf-8'))
        print(f'{manifest_path}: map_end_guard written (merge task {found["merge_task"]["rva"]}, {found["merge_task"]["size"]} bytes)')
        return
    if manifest.get('map_end_guard') != found:
        raise SystemExit(f'{manifest_path}: map_end_guard differs from what the executable shows:\n{json.dumps(found, indent=2)}')
    print(f'{manifest_path}: map_end_guard matches')


if __name__ == '__main__':
    main()
