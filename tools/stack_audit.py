"""Stack audit of the shipped DLLs: every large stack frame and what reaches it, every stack probe sized at run time,
every large frame on a call cycle, and every thread the DLLs start with a small stack. Static only; the game is never
started.

    python tools/stack_audit.py <build folder or DLLs...> [--allowlist tests/stack_audit_allowlist.json]
                                [--top 15] [--json <report.json>]

Exits 1 on any finding the allowlist does not cover.

A thread's stack is fixed when the thread starts: 4 MB for the game's main thread (stellaris.exe's header), and as
little as the thread's creator asks for on other threads. A function whose frame is larger than the stack left to it
fails its stack probe (`___chkstk_ms`) with a stack overflow (0xc00000fd) before its first line runs. An early development build's loader did
exactly that: its DllMain took 64 KB, and DllMain runs on every new thread of the process. A DLL with static TLS (both of
ours, through the MinGW C runtime) gets its entry point called on thread attach even after DisableThreadLibraryCalls.
So it ran at the top of a thread that reserved 64 KB, and overflowed. So, on the binaries as built:

- **The frame** of each function is read from its x64 unwind data (`.pdata`): the pushed registers, the stack
  allocation (`sub rsp, n`, including the large ones that go through `___chkstk_ms`), and the return address. This is
  the size the function takes from the stack, exactly as Windows unwinds it. Chained unwind entries are counted with
  the function they belong to.
- **The probes**: each call to `___chkstk_ms` (or `__chkstk`). Its size is static when `mov eax, n` comes right before
  it, and must then agree with the frame. Any other probe is sized at run time (an alloca or a variable-length array),
  which no frame limit bounds, so it is a finding.
- **Names** come from the COFF symbol table the build keeps, demangled with the toolchain's `llvm-cxxfilt` when present.
- **What reaches it**: a call graph of direct calls and tail jumps, from these roots:
  - `export`: the DLL's exported functions;
  - `entry`: the DLL entry point, which runs on every thread the process starts (thread attach, see above);
  - `address-taken`: every function whose address the code or the data takes (`lea r, [rip + f]`, or a relocated
    pointer). That is every detour a hook installs, every thread or task procedure, and every callback;
  - `start-up`: the functions named in STARTUP_ROOTS, known to run once on the game's main thread (the loader's
    detour at WinMain).
  Indirect calls are not followed; address-taken functions are roots instead, so nothing reachable is missed.
- **Threads**: every CreateThread call with a constant stack size. With STACK_SIZE_PARAM_IS_A_RESERVATION the size is
  the whole stack, and it must be at least 256 KB. Without it the size is only the first commit, and the thread
  reserves the executable's 4 MB.

**Limits.**
- **Game-thread code, 64 KB a frame.** Whatever the exports, the entry point or an address-taken function reaches can
  run on any of the game's threads, and some threads have small stacks.
- **Start-up code, 256 KB.** Code only the start-up roots reach.
- **Recursion.** A function on a call cycle with a frame over 4 KB is flagged: every level takes the frame again.
- **Unreached code** is held to the game-thread limit: unknown means any thread.

**The allowlist** (`tests/stack_audit_allowlist.json`) lets a named function past a finding, and every entry must say
why. An entry allows `frame` (up to its `max_bytes`), `dynamic probe` or `recursion`. An entry that no longer matches any
function is reported, so the list stays current.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import struct
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

import capstone
import pefile

ROOT = Path(__file__).resolve().parents[1]
SHIPPED = ('winmm.dll', 'stellaris_mt.dll')
GAME_THREAD_LIMIT = 64 * 1024
STARTUP_LIMIT = 256 * 1024
# A function on a call cycle (direct recursion, or a ring of calls) with a frame above this is flagged: each level of the
# recursion takes the whole frame again.
RECURSION_LIMIT = 4 * 1024
# A thread this project starts with STACK_SIZE_PARAM_IS_A_RESERVATION must reserve at least this much: every DLL with
# static TLS (both of ours, through the C runtime) runs its entry point on the new thread before the thread's own code.
THREAD_STACK_MINIMUM = 256 * 1024
# Start-up roots, by symbol: functions that run once on the game's main thread (its 4 MB stack), with what they alone
# reach. The loader's game_main is the detour at the game's WinMain, which the C runtime calls on the main thread.
STARTUP_ROOTS = {'winmm.dll': ('game_main',)}
PROBES = {'___chkstk_ms', '__chkstk', '___chkstk', '__alloca_probe'}
CREATE_NO_WINDOW = 0x08000000 if sys.platform == 'win32' else 0

# x64 unwind operation codes and the slots each takes.
UWOP_PUSH_NONVOL, UWOP_ALLOC_LARGE, UWOP_ALLOC_SMALL, UWOP_SET_FPREG = 0, 1, 2, 3
UWOP_SAVE_NONVOL, UWOP_SAVE_NONVOL_FAR, UWOP_SAVE_XMM128, UWOP_SAVE_XMM128_FAR, UWOP_PUSH_MACHFRAME = 4, 5, 8, 9, 10
UNW_FLAG_CHAININFO = 0x4


class Binary:
    def __init__(self, path: Path):
        self.path = path
        self.name = path.name.lower()
        self.pe = pefile.PE(str(path), fast_load=True)
        self.pe.parse_data_directories(directories=[
            pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXPORT'],
            pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_BASERELOC']])
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.image = self.pe.get_memory_mapped_image()
        self.text = [s for s in self.pe.sections if s.Characteristics & 0x20000000]  # executable sections

    def u32(self, rva: int) -> int:
        return struct.unpack_from('<I', self.image, rva)[0]

    def is_code(self, rva: int) -> bool:
        return any(s.VirtualAddress <= rva < s.VirtualAddress + s.Misc_VirtualSize for s in self.text)

    # -- functions and frames, from .pdata --------------------------------------------------------------------------
    def unwind_frame(self, info_rva: int, depth: int = 0) -> tuple[int, int | None]:
        """(bytes the prolog takes, the parent function's start when this entry is chained)."""
        header = self.image[info_rva]
        flags = header >> 3
        count = self.image[info_rva + 2]
        codes = [struct.unpack_from('<H', self.image, info_rva + 4 + 2 * i)[0] for i in range(count)]
        size, i = 0, 0
        while i < count:
            op, info = (codes[i] >> 8) & 0xf, codes[i] >> 12
            if op == UWOP_PUSH_NONVOL:
                size += 8
                i += 1
            elif op == UWOP_ALLOC_LARGE:
                if info == 0:
                    size += codes[i + 1] * 8
                    i += 2
                else:
                    size += codes[i + 1] | (codes[i + 2] << 16)
                    i += 3
            elif op == UWOP_ALLOC_SMALL:
                size += info * 8 + 8
                i += 1
            elif op == UWOP_SET_FPREG:
                i += 1
            elif op in (UWOP_SAVE_NONVOL, UWOP_SAVE_XMM128):
                i += 2
            elif op in (UWOP_SAVE_NONVOL_FAR, UWOP_SAVE_XMM128_FAR):
                i += 3
            elif op == UWOP_PUSH_MACHFRAME:
                size += 48 if info else 40
                i += 1
            else:
                raise SystemExit(f'{self.name}: unknown unwind code {op} at {info_rva:#x}')
        parent = None
        if flags & UNW_FLAG_CHAININFO and depth < 32:
            chained = info_rva + 4 + 2 * (count + (count & 1))
            parent = struct.unpack_from('<I', self.image, chained)[0]
            parent_info = struct.unpack_from('<I', self.image, chained + 8)[0]
            more, grand = self.unwind_frame(parent_info, depth + 1)
            size += more
            parent = grand if grand is not None else parent
        return size, parent

    def functions(self) -> dict[int, dict]:
        """start -> {start, ranges, frame}. Chained entries are merged into the function they continue."""
        directory = self.pe.OPTIONAL_HEADER.DATA_DIRECTORY[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']]
        out: dict[int, dict] = {}
        chained = []
        for k in range(directory.Size // 12):
            begin, end, info = struct.unpack_from('<III', self.image, directory.VirtualAddress + 12 * k)
            if info & 1:  # an indirect entry (points at another RUNTIME_FUNCTION): rare, treated as its own range
                info = struct.unpack_from('<I', self.image, (info & ~1) + 8)[0]
            frame, parent = self.unwind_frame(info)
            if parent is not None:
                chained.append((parent, begin, end, frame))
            else:
                out[begin] = dict(start=begin, ranges=[(begin, end)], frame=frame + 8)  # + the return address
        for parent, begin, end, frame in chained:
            owner = out.get(parent)
            if owner is None:
                out[begin] = dict(start=begin, ranges=[(begin, end)], frame=frame + 8)
            else:
                owner['ranges'].append((begin, end))
                owner['frame'] = max(owner['frame'], frame + 8)
        return out

    # -- names ------------------------------------------------------------------------------------------------------
    def symbols(self) -> dict[int, str]:
        """Function symbols from the COFF symbol table, by RVA."""
        header = self.pe.FILE_HEADER
        table, count = header.PointerToSymbolTable, header.NumberOfSymbols
        if not table or not count:
            return {}
        data = bytes(self.pe.__data__)
        strings = table + 18 * count
        names: dict[int, str] = {}
        i = 0
        while i < count:
            raw, value, section, kind, storage, aux = struct.unpack_from('<8sIhHBB', data, table + 18 * i)
            i += 1 + aux
            if section <= 0 or storage not in (2, 3, 6) or section > len(self.pe.sections):
                continue
            if raw[:4] == b'\0\0\0\0':
                offset = struct.unpack_from('<I', raw, 4)[0]
                end = data.index(b'\0', strings + offset)
                name = data[strings + offset:end].decode('utf-8', 'replace')
            else:
                name = raw.rstrip(b'\0').decode('utf-8', 'replace')
            rva = self.pe.sections[section - 1].VirtualAddress + value
            if not self.is_code(rva) or name.startswith('.'):
                continue
            # Prefer an external name over a static one at the same place.
            if rva not in names or storage == 2:
                names[rva] = name
        return names

    # -- the call graph ----------------------------------------------------------------------------------------------
    def graph(self, functions: dict[int, dict]) -> tuple[dict[int, set], set[int], dict[int, list]]:
        """(direct callees per function, address-taken functions, probes per function: [(site, size or None)])."""
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        md.detail = True
        md.skipdata = True
        starts = set(functions)
        owner_of = {}
        for f in functions.values():
            for begin, end in f['ranges']:
                owner_of[(begin, end)] = f['start']
        calls: dict[int, set] = defaultdict(set)
        taken: set[int] = set()
        probes: dict[int, list] = defaultdict(list)
        names = self.symbols()
        probe_targets = {rva for rva, n in names.items() if n.lstrip('_') in {p.lstrip('_') for p in PROBES}}
        for (begin, end), start in owner_of.items():
            code = self.image[begin:end]
            previous = None
            for ins in md.disasm(code, self.base + begin):
                rva = ins.address - self.base
                target = None
                if ins.group(capstone.x86.X86_GRP_CALL) or ins.group(capstone.x86.X86_GRP_JUMP):
                    op = ins.operands[0] if ins.operands else None
                    if op is not None and op.type == capstone.x86.X86_OP_IMM:
                        target = op.imm - self.base
                    if target is not None:
                        if target in probe_targets and ins.group(capstone.x86.X86_GRP_CALL):
                            # The size is static only when `mov eax, n` (or rax) is the instruction right before the
                            # probe; anything else (an alloca, a variable-length array) is a size computed at run time.
                            size = None
                            if previous is not None and previous.mnemonic == 'mov' and len(previous.operands) == 2 \
                                    and previous.operands[0].type == capstone.x86.X86_OP_REG \
                                    and previous.reg_name(previous.operands[0].reg) in ('eax', 'rax') \
                                    and previous.operands[1].type == capstone.x86.X86_OP_IMM:
                                size = previous.operands[1].imm
                            probes[start].append((rva, size))
                        elif target in starts:
                            calls[start].add(target)
                for op in ins.operands:
                    if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                        addr = ins.address + ins.size + op.mem.disp - self.base
                        if addr in starts and ins.mnemonic == 'lea':
                            taken.add(addr)
                previous = ins
        # Pointers in the data: every relocated 64-bit value that is a function's start.
        for block in getattr(self.pe, 'DIRECTORY_ENTRY_BASERELOC', []):
            for entry in block.entries:
                if entry.type == 10:  # IMAGE_REL_BASED_DIR64
                    value = struct.unpack_from('<Q', self.image, entry.rva)[0] - self.base
                    if value in starts:
                        taken.add(value)
        return calls, taken, probes

    def thread_stacks(self, functions: dict[int, dict]) -> list[dict]:
        """Every CreateThread call with a constant stack size: (caller, site, size, reserved). With
        STACK_SIZE_PARAM_IS_A_RESERVATION (0x10000) in the flags the size is the whole stack; without it, it is only
        the first commit and the thread reserves the executable's default."""
        self.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
        slots = {imp.address - self.base for entry in getattr(self.pe, 'DIRECTORY_ENTRY_IMPORT', [])
                 for imp in entry.imports if imp.name == b'CreateThread'}
        if not slots:
            return []
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        found = []
        for f in functions.values():
            for begin, end in f['ranges']:
                size = flags = None
                for ins in md.disasm(self.image[begin:end], self.base + begin):
                    text = f'{ins.mnemonic} {ins.op_str}'
                    m = re.fullmatch(r'mov (?:edx|rdx), (0x[0-9a-f]+|\d+)', text)
                    if m:
                        size = int(m.group(1), 0)
                    elif re.fullmatch(r'xor edx, edx', text):
                        size = 0
                    m = re.fullmatch(r'mov dword ptr \[rsp \+ 0x20\], (0x[0-9a-f]+|\d+)', text)
                    if m:
                        flags = int(m.group(1), 0)
                    m = re.fullmatch(r'call qword ptr \[rip \+ (0x[0-9a-f]+)\]', text)
                    if m and ins.address + ins.size + int(m.group(1), 16) - self.base in slots:
                        found.append(dict(caller=f['start'], site=ins.address - self.base, size=size,
                                          reserved=bool(flags is not None and flags & 0x10000)))
                        size = flags = None
        return found

    def exports(self) -> set[int]:
        found = set()
        for sym in getattr(getattr(self.pe, 'DIRECTORY_ENTRY_EXPORT', None), 'symbols', []) or []:
            if sym.address and not sym.forwarder:
                found.add(sym.address)
        return found


def demangle(names: list[str]) -> dict[str, str]:
    tool = None
    for candidate in sorted((ROOT / '.tools').glob('*/bin/llvm-cxxfilt.exe')) + [Path(p) for p in [shutil.which('llvm-cxxfilt') or '']]:
        if candidate and candidate.is_file():
            tool = candidate
            break
    if not tool or not names:
        return {n: n for n in names}
    done = subprocess.run([str(tool)], input='\n'.join(names), capture_output=True, text=True,
                          creationflags=CREATE_NO_WINDOW)
    out = done.stdout.splitlines()
    return {n: (d or n) for n, d in zip(names, out)} if len(out) == len(names) else {n: n for n in names}


def closure(roots: set[int], calls: dict[int, set]) -> set[int]:
    seen, todo = set(roots), list(roots)
    while todo:
        for callee in calls.get(todo.pop(), ()):
            if callee not in seen:
                seen.add(callee)
                todo.append(callee)
    return seen


def deepest(start: int, functions: dict, calls: dict, memo: dict, active: set) -> int:
    """The largest stack a direct-call chain from `start` takes (recursion is cut at the repeated function)."""
    if start in memo:
        return memo[start]
    active.add(start)
    below = 0
    for callee in calls.get(start, ()):
        if callee not in active:
            below = max(below, deepest(callee, functions, calls, memo, active))
    active.discard(start)
    memo[start] = functions[start]['frame'] + below
    return memo[start]


def audit(path: Path, allowlist: list[dict]) -> dict:
    binary = Binary(path)
    functions = binary.functions()
    names = binary.symbols()
    pretty = demangle(sorted({names[s] for s in functions if s in names}))
    calls, taken, probes = binary.graph(functions)
    roots = {
        'export': binary.exports() & set(functions),
        'entry': {binary.pe.OPTIONAL_HEADER.AddressOfEntryPoint} & set(functions),
        'address-taken': taken,
    }
    reached = {kind: closure(r, calls) for kind, r in roots.items()}
    # Start-up roots: functions known to run once, on the game's main thread (4 MB), by name.
    by_name = {names.get(s, ''): s for s in functions}
    startup_roots = {by_name[n] for n in STARTUP_ROOTS.get(binary.name, ()) if n in by_name}
    reached['start-up'] = closure(startup_roots, calls)
    # Everything else can run on any thread: the exports, the entry point (thread attach) and every address-taken
    # function but the start-up roots.
    game_thread = closure(roots['export'] | roots['entry'] | (taken - startup_roots), calls)
    # A function nothing reaches is held to the game-thread limit too: unknown means any thread.
    game_thread |= set(functions) - game_thread - reached['start-up']
    memo: dict = {}
    rows = []
    for start, f in functions.items():
        name = pretty.get(names.get(start, ''), names.get(start)) or f'sub_{start:x}'
        kinds = sorted(k for k, s in reached.items() if start in s)
        limit = GAME_THREAD_LIMIT if start in game_thread else STARTUP_LIMIT
        rows.append(dict(binary=binary.name, rva=f'{start:#x}', name=name, symbol=names.get(start, ''), frame=f['frame'],
                         probes=[dict(site=f'{s:#x}', size=n) for s, n in probes.get(start, [])],
                         reached_from=kinds, limit=limit,
                         class_='game thread' if start in game_thread else 'start-up',
                         deepest_chain=deepest(start, functions, calls, memo, set())))
    flagged = []
    for row in rows:
        start = int(row['rva'], 16)
        problems = []
        if row['frame'] > row['limit']:
            problems.append('frame')
        if any(p['size'] is None for p in row['probes']):
            problems.append('dynamic probe')
        # A large frame on a call cycle: each level of the recursion takes the whole frame again.
        if row['frame'] > RECURSION_LIMIT and start in closure(set(calls.get(start, ())), calls):
            problems.append('recursion')
        if not problems:
            continue
        row['problems'] = problems
        allowed = next((a for a in allowlist if re.fullmatch(a['binary'], row['binary'])
                        and re.fullmatch(a['function'], row['name'])
                        and set(problems) <= set(a.get('allows', ['frame']))
                        and ('frame' not in problems or row['frame'] <= a['max_bytes'])), None)
        row['allowed'] = allowed['reason'] if allowed else None
        flagged.append(row)
    # Probe sizes must agree with the frames (a probe larger than the frame means the unwind data was misread).
    disagree = [r for r in rows for p in r['probes'] if p['size'] and p['size'] > r['frame']]
    # Threads this DLL starts: a reserved stack below the minimum is too small for the frames the limits allow.
    threads = []
    for t in binary.thread_stacks(functions):
        caller = pretty.get(names.get(t['caller'], ''), names.get(t['caller'])) or f"sub_{t['caller']:x}"
        small = t['reserved'] and t['size'] is not None and t['size'] < THREAD_STACK_MINIMUM
        threads.append(dict(caller=caller, site=f"{t['site']:#x}", size=t['size'], reserved=t['reserved'], small=small))
    return dict(binary=binary.name, path=str(path), functions=len(rows), with_symbols=sum(1 for r in rows if r['symbol']),
                address_taken=len(taken), exports=len(roots['export']), flagged=flagged,
                largest=sorted(rows, key=lambda r: -r['frame']), disagree=disagree, threads=threads)


def kb(n: int) -> str:
    return f'{n / 1024:,.1f} KB'


def main() -> int:
    sys.setrecursionlimit(20000)  # deepest() walks call chains recursively
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('inputs', nargs='+', type=Path, help='a build folder, or the DLLs')
    parser.add_argument('--allowlist', type=Path, default=ROOT / 'tests' / 'stack_audit_allowlist.json')
    parser.add_argument('--top', type=int, default=10, help='list the largest frames of each binary')
    parser.add_argument('--json', type=Path, help='write the full report here')
    args = parser.parse_args()
    allowlist = []
    if args.allowlist and args.allowlist.exists():
        allowlist = json.loads(args.allowlist.read_text(encoding='utf-8'))['entries']
        for a in allowlist:
            if not str(a.get('reason', '')).strip() or not a.get('function') or not a.get('binary') or not a.get('max_bytes'):
                print(f'FAIL: allowlist entry without binary, function, max_bytes and a reason: {a}')
                return 1
    paths = []
    for p in args.inputs:
        paths += [p / n for n in SHIPPED if (p / n).exists()] if p.is_dir() else [p]
    if not paths:
        print('FAIL: no DLL found')
        return 1
    reports, failed = [], False
    for path in paths:
        r = audit(path, allowlist)
        reports.append(r)
        print(f"{r['binary']}: {r['functions']} functions ({r['with_symbols']} named), {r['exports']} exports, "
              f"{r['address_taken']} address-taken")
        for row in r['largest'][:args.top]:
            probe = ', probe ' + ', '.join(kb(p['size']) for p in row['probes'] if p['size']) if row['probes'] else ''
            print(f"  {kb(row['frame']):>11}  {row['rva']:>9}  {row['class_']:<11}  {row['name'][:90]}{probe}")
        for row in r['flagged']:
            where = ', '.join(row['reached_from']) or 'no root'
            what = []
            if 'frame' in row['problems']:
                what.append(f"frame {kb(row['frame'])}, over the {row['class_']} limit {kb(row['limit'])}")
            if 'dynamic probe' in row['problems']:
                what.append('a stack probe sized at run time (alloca or a variable-length array)')
            if 'recursion' in row['problems']:
                what.append(f"on a call cycle with a {kb(row['frame'])} frame")
            if row['allowed']:
                print(f"  allowed: {row['name'][:90]} ({', '.join(row['problems'])}): see the allowlist")
            else:
                failed = True
                print(f"  FLAG: {row['name']} at {row['rva']}: {'; '.join(what)} (reached from: {where}; "
                      f"deepest direct chain {kb(row['deepest_chain'])})")
        for t in r['threads']:
            size = 'a size set at run time' if t['size'] is None else (
                f"{kb(t['size'])} {'reserved' if t['reserved'] else 'committed (the default reserve)'}")
            if t['small']:
                failed = True
                print(f"  FLAG: thread started in {t['caller']} at {t['site']}: {size}, below the "
                      f"{kb(THREAD_STACK_MINIMUM)} minimum")
            else:
                print(f"  thread: {t['caller'][:70]} at {t['site']}: {size}")
        for row in r['disagree']:
            failed = True
            print(f"  FAIL: {row['name']}: a stack probe larger than its unwind frame ({row['probes']} vs {row['frame']})")
    names = {r2['name'] for r in reports for r2 in r['largest']}
    binaries = {r['binary'] for r in reports}
    for a in allowlist:
        if any(re.fullmatch(a['binary'], b) for b in binaries) and not any(re.fullmatch(a['function'], n) for n in names):
            print(f"  note: allowlist entry matches no function any more: {a['binary']} {a['function']}")
    if args.json:
        args.json.write_text(json.dumps(reports, indent=1) + '\n', encoding='utf-8')
    print('stack audit: ' + ('FAILED' if failed else 'every frame within its limit'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
