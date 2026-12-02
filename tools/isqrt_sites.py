"""Discovery report for the feature isqrt_exact: every inlined integer square root loop in the executable. Static
only; the game is never launched.

    python tools/isqrt_sites.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>

The engine inlines floor(sqrt(n)) as Newton's method from n/2 with a 64-bit idiv per step (research/Exact Square Root.md).
A site is the loop, found by its exact shape, with the guard and the start value before it:

    cmp N, 1 ; jle SKIP                       n <= 1 passes through untouched
    mov rax, N ; cqo ; sub rax, rdx ; sar rax, 1 ; mov X, rax          X = n / 2
  LOOP:                                       the replayed body: these instructions, in the site's own order
    mov rax, N ; mov P, X ; cqo ; idiv X ; add rax, X ; cqo ; sub rax, rdx ; sar rax, 1 ; mov X, rax ; cmp rax, P
    jl LOOP
  EXIT:

Newton from n/2 >= floor(sqrt(n)) decreases until the first step that does not, and that last step starts from
s = floor(sqrt(n)) for every n >= 2. So setting X = s and running the body once leaves every register and flag as the
loop leaves them. The runtime (src/isqrt_exact.cpp) builds that thunk per site.

For each site the report records: the enclosing routine (rva, size, sha256), the loop's first and exit addresses, the
registers N, X and P (x64 numbers, never rax or rdx), the body's length (its bytes stay in the game: the DLL reads them
after the routine's hash check), and how many bytes of whole instructions at
LOOP the 5-byte jump covers. It proves that no branch of the routine lands inside that covered run except at LOOP.
"""
import argparse
import hashlib
import json
from pathlib import Path

from binary_query import Binary
from code_patches import text_section
from ship_daily import routine_size

REGS = {'rax': 0, 'rcx': 1, 'rdx': 2, 'rbx': 3, 'rsp': 4, 'rbp': 5, 'rsi': 6, 'rdi': 7, 'r8': 8, 'r9': 9, 'r10': 10,
        'r11': 11, 'r12': 12, 'r13': 13, 'r14': 14, 'r15': 15}


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'.strip()


def match_loop(code, i):
    """code[i] is `idiv X`. Returns the site dict or None."""
    if i < 3 or i + 7 >= len(code):
        return None
    idiv = code[i]
    xr = idiv.op_str
    if xr not in REGS or xr in ('rax', 'rdx', 'rsp'):
        return None
    after = [text(x) for x in code[i + 1:i + 8]]
    if after[:5] != [f'add rax, {xr}', 'cqo', 'sub rax, rdx', 'sar rax, 1', f'mov {xr}, rax']:
        return None
    if not after[5].startswith('cmp rax, ') or not after[6].startswith('jl '):
        return None
    pr = after[5].split(', ')[1]
    if pr not in REGS or pr in ('rax', 'rdx', 'rsp', xr):
        return None
    jl = code[i + 7]
    loop = int(jl.op_str, 16)
    # The body before idiv: exactly {mov rax, N ; mov P, X ; cqo} in some order, starting at LOOP.
    start = next((k for k in range(i - 1, max(i - 6, -1), -1) if code[k].address == loop), None)
    if start is None:
        return None
    head = [text(x) for x in code[start:i]]
    movs = [h for h in head if h.startswith('mov rax, ')]
    if sorted(head) != sorted([movs[0] if movs else '', f'mov {pr}, {xr}', 'cqo']) or len(movs) != 1 or head[-1] != 'cqo':
        return None
    nr = movs[0].split(', ')[1]
    if nr not in REGS or nr in ('rax', 'rdx', 'rsp', xr, pr):
        return None
    # The guard and the start value before LOOP (alignment nops between them and LOOP are skipped).
    before = [x for x in code[:start] if x.mnemonic != 'nop']
    pre_ins = before[-7:]
    pre = [text(x) for x in pre_ins]
    want = [f'cmp {nr}, 1', None, f'mov rax, {nr}', 'cqo', 'sub rax, rdx', 'sar rax, 1', f'mov {xr}, rax']
    if len(pre) != 7 or pre[0] != want[0] or not pre[1].startswith('jle ') or pre[2:] != want[2:]:
        return None
    # Only nops between the start value and LOOP.
    if any(x.mnemonic != 'nop' for x in code[:start] if x.address > pre_ins[-1].address):
        return None
    covered, length = 0, 0
    for x in code[start:]:
        length += x.size
        covered += 1
        if length >= 5:
            break
    return dict(loop=loop, exit=jl.address + jl.size, n=REGS[nr], x=REGS[xr], p=REGS[pr],
                body_length=sum(x.size for x in code[start:i + 7]), cover=length,
                guard=pre_ins[0].address)


def discover(binary):
    text_rva, text_code = text_section(binary)
    sites, seen = [], set()
    # Candidate idivs: REX.W F7 /7 with a register operand.
    pos = 0
    while True:
        pos = text_code.find(b'\xf7', pos + 1)
        if pos < 0:
            break
        if pos < 1 or text_code[pos - 1] & 0xf8 != 0x48 or (text_code[pos + 1] & 0xf8) != 0xf8:
            continue
        idiv_rva = text_rva + pos - 1
        enclosing = binary.enclosing(idiv_rva)
        if not enclosing:
            continue
        lo = enclosing[0]  # disassemble from the chunk's start: an instruction boundary
        code = list(binary.cs.disasm(binary.read(lo, idiv_rva - lo + 0x40), lo))
        k = next((j for j, x in enumerate(code) if x.address == idiv_rva and x.mnemonic == 'idiv'), None)
        if k is None:
            continue
        site = match_loop(code, k)
        if not site or site['loop'] in seen:
            continue
        seen.add(site['loop'])
        start = enclosing[0]
        size = routine_size(binary, start) if start in binary.starts else enclosing[1] - start
        rcode = list(binary.cs.disasm(binary.read(start, size), start))
        # No branch of the routine may land inside the covered run except at LOOP itself.
        inside = [x.address for x in rcode if (x.mnemonic.startswith('j') or x.mnemonic == 'call') and x.op_str.startswith('0x')
                  and site['loop'] < int(x.op_str, 16) < site['loop'] + site['cover']]
        if inside:
            raise SystemExit(f'site {site["loop"]:#x}: a branch lands inside the patched run: {[hex(a) for a in inside]}')
        if not start <= site['guard'] < site['exit'] <= start + size:
            raise SystemExit(f'site {site["loop"]:#x}: not inside one routine')
        sites.append(dict(routine=dict(rva=hex(start), size=size, sha256=hashlib.sha256(binary.read(start, size)).hexdigest()),
                          loop=hex(site['loop']), exit=hex(site['exit']), n=site['n'], x=site['x'], p=site['p'],
                          cover=site['cover'], body_length=site['body_length']))
    sites.sort(key=lambda s: int(s['loop'], 16))
    return dict(sites=sites, routines=len({s['routine']['rva'] for s in sites}))


def fixture(binary, manifest_path, output):
    """isqrt_exact.bin: b'SMTSQR01', routine count; per distinct routine of the reviewed sites: rva, size, bytes."""
    import struct
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    routines = {}
    for s in manifest['isqrt_exact']['sites']:
        routines[s['routine']['rva']] = s['routine']
    data = bytearray(b'SMTSQR01') + struct.pack('<I', len(routines))
    for r in sorted(routines.values(), key=lambda r: int(r['rva'], 16)):
        rva, size = int(r['rva'], 16), r['size']
        code = binary.read(rva, size)
        if hashlib.sha256(code).hexdigest() != r['sha256']:
            raise SystemExit(f"{r['rva']}: bytes differ from the reviewed manifest")
        data += struct.pack('<QI', rva, size) + code
    output.mkdir(parents=True, exist_ok=True)
    (output / 'isqrt_exact.bin').write_bytes(bytes(data))
    print(f'Wrote isqrt_exact.bin ({len(routines)} routines); game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    source = args.fixture or args.manifest
    if not source:
        parser.error('supply --manifest or --fixture')
    manifest = json.loads(source.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    found = discover(binary)
    if 'isqrt_exact' in manifest:
        reviewed = {k: v for k, v in manifest['isqrt_exact'].items() if k != 'note'}
        if reviewed != found:
            raise SystemExit('the reviewed manifest differs from discovery')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(dict(executable_sha256=binary.sha256, game_launched=False,
                                           isqrt_exact=found), indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'{len(found["sites"])} square root loops in {found["routines"]} routines; wrote {args.output}')


if __name__ == '__main__':
    main()
