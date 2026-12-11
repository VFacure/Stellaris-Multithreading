"""The whole stable start on a build found by self-location writes what the start on the known build writes.

tests/start_all_test.exe starts the stable set (save_fast_format aside: a test image cannot run the game's runtime) on
this build's real executable mapped into the test, twice: as the known build (--stable-set), and as an executable no
release knows (--self-locate: the build self-location finds in it). Each start dumps every run of bytes it changed in
the image. The two must be the same: the same runs at the same places, and in them the same instructions, once each
call or jump into the DLL's own code and each pointer to it (which the loader places anew in every process) is read as
"outside the image".

Then the moved-only copy of the executable (tests/moved_exe.py; made by tests/test_self_locate.py) starts the same way:
self-location finds every row in it, and the start returns ok.

Usage: test_self_locate_start.py <build id> <stellaris.exe> <start_all_test.exe> <stellaris_mt.dll> <settings .ini> <work folder>
"""
import subprocess
import sys
from pathlib import Path

import capstone

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import build_map  # noqa: E402

NO_WINDOW = 0x08000000


def fail(message):
    print(f'FAIL: {message}', file=sys.stderr)
    sys.exit(1)


def start(test_exe, args, mode, dump):
    done = subprocess.run([str(test_exe), *args, mode, '--dump', str(dump)], capture_output=True, text=True,
                          creationflags=NO_WINDOW)
    if done.returncode:
        fail(f'start_all_test {mode} failed:\n{done.stdout[-3000:]}\n{done.stderr[-1000:]}')
    lines = dump.read_text(encoding='utf-8').splitlines()
    base, size = int(lines[0].split()[1], 16), int(lines[0].split()[2])
    runs = []
    for line in lines[1:]:
        _, rva, data = line.split()
        runs.append((int(rva, 16), bytes.fromhex(data)))
    return base, size, runs, done.stdout


def normalised(image, base, size, runs):
    """Each run in code as the instructions covering it (decoded from the start of the routine holding it, in the image
    with every run applied), a target outside the image read as OUT; a run in data as its bytes, 8-byte values pointing
    into the image read by offset, and those pointing elsewhere as PTR.

    A run in code is first widened to the whole instructions it touches, and runs that then touch are merged: which
    bytes of a new call or jump into the DLL's code happen to equal the old ones depends on where the loader placed
    that code in this process, so the changed bytes alone do not say where a run starts or ends."""
    patched = {}
    for rva, data in runs:
        for k, b in enumerate(data):
            patched[rva + k] = b
    code = [(s['va'], s['va'] + s['size']) for s in image.sections if s['code']]
    out = []
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True

    def instructions(rva, length):
        """The instructions of the patched image that cover [rva, rva + length)."""
        begin = next((b for b, e in image.ranges if b <= rva < e), rva)
        end = max(rva + length, next((e for b, e in image.ranges if b <= rva < e), rva + length))
        raw = bytearray(image.read(begin, end - begin))
        for k in range(len(raw)):
            raw[k] = patched.get(begin + k, raw[k])
        found = []
        for ins in md.disasm(bytes(raw), begin):
            if ins.address + ins.size <= rva:
                continue
            if ins.address >= rva + length:
                break
            found.append(ins)
        return found

    spans = []
    for rva, data in sorted(runs):
        if any(b <= rva < e for b, e in code):
            covering = instructions(rva, len(data))
            start = min([rva] + [ins.address for ins in covering])
            stop = max([rva + len(data)] + [ins.address + ins.size for ins in covering])
            if spans and spans[-1][0] == 'code' and start <= spans[-1][2]:
                spans[-1][2] = max(spans[-1][2], stop)
            else:
                spans.append(['code', start, stop])
        else:
            spans.append(['data', rva, data])
    for kind, rva, rest in spans:
        if kind == 'code':
            items = []
            for ins in instructions(rva, rest - rva):
                text = f'{ins.address:#x} {ins.mnemonic} {ins.op_str}'
                if ins.operands and ins.operands[0].type == capstone.x86.X86_OP_IMM and \
                        (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)):
                    if not 0 <= ins.operands[0].imm < size:
                        text = f'{ins.address:#x} {ins.mnemonic} OUT'
                if 'rip' in ins.op_str and ins.disp_offset:
                    target = ins.address + ins.size + ins.disp
                    if not 0 <= target < size:
                        text = f'{ins.address:#x} {ins.mnemonic} [OUT]'
                items.append(text)
            out.append((rva, rest - rva, tuple(items)))
        else:
            data = rest
            values = []
            for k in range(0, len(data) - 7, 8):
                v = int.from_bytes(data[k:k + 8], 'little')
                if base <= v < base + size:
                    values.append(f'IMAGE+{v - base:x}')       # the image's own address, wherever it was mapped
                elif v > 0x10000:
                    values.append('PTR')                       # the DLL's, placed anew in every process
                else:
                    values.append(data[k:k + 8].hex())
            values.append(data[len(data) - len(data) % 8:].hex())
            out.append((rva, len(data), tuple(values)))
    return out


def main():
    if len(sys.argv) != 7:
        fail(__doc__.split('Usage: ')[1])
    build, exe, test_exe, dll, ini, work = sys.argv[1:]
    work = Path(work)
    args = [build, exe, dll, ini, str(work)]
    image = build_map.Image(Path(exe))
    known = start(test_exe, args, '--stable-set', work / f'start_{build}_known.txt')
    found = start(test_exe, args, '--self-locate', work / f'start_{build}_located.txt')
    a = normalised(image, *known[:3])
    b = normalised(image, *found[:3])
    if [(r, n) for r, n, _ in a] != [(r, n) for r, n, _ in b]:
        only_a = sorted({(r, n) for r, n, _ in a} - {(r, n) for r, n, _ in b})[:5]
        only_b = sorted({(r, n) for r, n, _ in b} - {(r, n) for r, n, _ in a})[:5]
        fail(f'the starts changed different runs: only the known start {[(hex(r), n) for r, n in only_a]}, '
             f'only the self-located start {[(hex(r), n) for r, n in only_b]}')
    for (r, n, x), (_, _, y) in zip(a, b):
        if x != y:
            fail(f'the run at {r:#x} differs: known {x[:4]}, self-located {y[:4]}')
    log = found[3]
    line = next((l for l in log.splitlines() if 'self-location: the stable set of' in l), '')
    print(f'{build}: the self-located stable start changed the same {len(a)} runs, with the same instructions, as the '
          f'known start ({sum(n for _, n, _ in a)} bytes); {line.strip()}')
    moved = sorted((ROOT / 'research/private/self_locate').glob(f'moved_{build}_*.exe'), key=lambda p: p.stat().st_mtime)
    if not moved:
        fail(f'no moved-only copy of {build} (tests/test_self_locate.py makes it)')
    shifted = start(test_exe, [build, str(moved[-1]), dll, ini, str(work)], '--self-locate', work / f'start_{build}_moved.txt')
    line = next((l for l in shifted[3].splitlines() if 'self-location: the stable set of' in l), '')
    print(f'{build} moved only: the stable start on the build self-location found started ({len(shifted[2])} runs '
          f'changed); {line.strip()}')


if __name__ == '__main__':
    main()
