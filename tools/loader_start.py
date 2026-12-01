"""Where the loader starts the extension (src/loader/game_start.hpp; an earlier change, backlog I10). Static only; the game is never
launched.

    python tools/loader_start.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--fixture <dir>]

It checks, from the executable alone, the two facts the I10 fix rests on, and exits 1 when either does not hold:

- The start-up shape. The entry point is Microsoft's static runtime stub (sub rsp,28h; call; add rsp,28h; jmp), and the
  common main it jumps to holds exactly one `lea rcx,[__ImageBase]` directly followed by a call: the call to WinMain,
  made after the runtime has started. The loader finds WinMain the same way (in C++); this script finds it from the
  same rules, written again in Python, and reports the RVA.
- The runtime heap. The manifest's `mimalloc_heap.crt_heap` is the global that `_malloc_base` (hash-checked in the
  manifest) passes to HeapAlloc as its heap, and that global lies past the file's raw data, so it is zero until the
  runtime stores the heap into it. That is the null heap the old loader's start met in RtlAllocateHeap, and the value
  SMT_Initialize now checks before it starts any feature (status runtime_not_started).

With --fixture it writes loader_start.bin (the headers, the stub, the common main's window and WinMain's first bytes,
at their RVAs) and loader_start_fixture.json into that folder, for tests/game_start_test.cpp.
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

import pefile

WINDOW = 0x400        # src/loader/game_start.hpp: game_start_window
JUMP_SIZE = 14        # src/loader/game_start.hpp: game_start_jump_size
STUB = 18


def section_of(pe, rva):
    for s in pe.sections:
        if s.VirtualAddress <= rva < s.VirtualAddress + s.Misc_VirtualSize:
            return s
    return None


def is_code(section):
    return bool(section.Characteristics & (0x20000000 | 0x00000020))  # IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE


def read(pe, rva, size):
    return pe.get_data(rva, size)


def decode_start(pe):
    """The entry, the cookie routine, the common main, the scanned window, the call's offset and WinMain's RVA."""
    entry = pe.OPTIONAL_HEADER.AddressOfEntryPoint
    stub = read(pe, entry, STUB)
    if stub[0:4] != b'\x48\x83\xec\x28' or stub[4] != 0xE8 or stub[9:13] != b'\x48\x83\xc4\x28' or stub[13] != 0xE9:
        raise SystemExit(f'entry {entry:#x} is not the runtime stub: {stub.hex()}')
    cookie = entry + 9 + struct.unpack_from('<i', stub, 5)[0]
    common = entry + STUB + struct.unpack_from('<i', stub, 14)[0]
    section = section_of(pe, common)
    if not section or not is_code(section):
        raise SystemExit(f'common main {common:#x} is not in a code section')
    window = min(WINDOW, section.VirtualAddress + section.Misc_VirtualSize - common)
    code = read(pe, common, window)
    hits = []
    for i in range(window - 11):
        if code[i:i + 3] == b'\x48\x8d\x0d' and code[i + 7] == 0xE8:
            lea_target = common + i + 7 + struct.unpack_from('<i', code, i + 3)[0]
            if lea_target == 0:
                hits.append((i, common + i + 12 + struct.unpack_from('<i', code, i + 8)[0]))
    if len(hits) != 1:
        raise SystemExit(f'expected one lea rcx,[__ImageBase]; call in the common main, found {len(hits)}')
    offset, winmain = hits[0]
    target_section = section_of(pe, winmain)
    if not target_section or not is_code(target_section):
        raise SystemExit(f'WinMain {winmain:#x} is not in a code section')
    return entry, cookie, common, window, offset, winmain


def check_heap(pe, manifest):
    heap = manifest.get('mimalloc_heap')
    if not heap or 'crt_heap' not in heap:
        return None
    crt_heap = int(heap['crt_heap'], 16)
    malloc = heap['malloc_base']
    rva, size = int(malloc['rva'], 16), malloc['size']
    code = read(pe, rva, size)
    if hashlib.sha256(code).hexdigest() != malloc['sha256']:
        raise SystemExit('_malloc_base differs from the manifest')
    # mov rcx,[rip+x] ; mov r8,rbx ; xor edx,edx ; call [rip+HeapAlloc]: the heap argument is the global.
    loads = [i for i in range(size - 6) if code[i:i + 3] == b'\x48\x8b\x0d'
             and rva + i + 7 + struct.unpack_from('<i', code, i + 3)[0] == crt_heap]
    if len(loads) != 1:
        raise SystemExit(f'_malloc_base does not load the runtime heap {crt_heap:#x} into rcx once')
    after = code[loads[0] + 7:]
    call = after.find(b'\xff\x15')
    if call < 0:
        raise SystemExit('_malloc_base has no indirect call after the heap load')
    iat = rva + loads[0] + 7 + call + 6 + struct.unpack_from('<i', after, call + 2)[0]
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
    named = {i.address - pe.OPTIONAL_HEADER.ImageBase: (d.dll.decode(), (i.name or b'').decode())
             for d in pe.DIRECTORY_ENTRY_IMPORT for i in d.imports}
    if named.get(iat) != ('KERNEL32.dll', 'HeapAlloc'):
        raise SystemExit(f'_malloc_base calls {named.get(iat)} after the heap load, not HeapAlloc')
    section = section_of(pe, crt_heap)
    if not section or crt_heap + 8 > section.VirtualAddress + section.SizeOfRawData:
        zero_until_runtime = True
    else:
        zero_until_runtime = read(pe, crt_heap, 8) == b'\0' * 8
    if not zero_until_runtime:
        raise SystemExit('the runtime heap global is not zero in the file')
    return {'crt_heap': f'{crt_heap:#x}', 'malloc_base': f'{rva:#x}', 'heap_alloc_import': f'{iat:#x}',
            'zero_until_runtime_start': True}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True)
    parser.add_argument('--fixture')
    args = parser.parse_args()
    exe = Path(args.exe)
    data = exe.read_bytes()
    sha = hashlib.sha256(data).hexdigest()
    manifest = json.loads(Path(args.manifest).read_text(encoding='utf-8'))
    if manifest.get('executable', {}).get('sha256') != sha:
        raise SystemExit('the executable is not the manifest build')
    pe = pefile.PE(data=data, fast_load=True)
    entry, cookie, common, window, offset, winmain = decode_start(pe)
    heap = check_heap(pe, manifest)
    result = {'build_id': manifest.get('build_id'), 'executable_sha256': sha, 'game_launched': False,
              'entry': f'{entry:#x}', 'security_init_cookie': f'{cookie:#x}', 'common_main': f'{common:#x}',
              'winmain_call_offset': f'{offset + 7:#x}', 'winmain': f'{winmain:#x}', 'runtime_heap': heap}
    print(json.dumps(result, indent=2))
    if args.fixture:
        folder = Path(args.fixture)
        headers = pe.OPTIONAL_HEADER.SizeOfHeaders
        chunks = [(0, read(pe, 0, headers)), (entry, read(pe, entry, STUB)), (common, read(pe, common, window)),
                  (winmain, read(pe, winmain, JUMP_SIZE))]
        blob = b'SMTGST01' + struct.pack('<III', pe.OPTIONAL_HEADER.SizeOfImage, winmain, len(chunks))
        for rva, chunk in chunks:
            blob += struct.pack('<II', rva, len(chunk)) + chunk
        (folder / 'loader_start.bin').write_bytes(blob)
        (folder / 'loader_start_fixture.json').write_text(json.dumps(
            {**result, 'fixture': 'loader_start.bin', 'sha256': hashlib.sha256(blob).hexdigest()}, indent=2) + '\n',
            encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
