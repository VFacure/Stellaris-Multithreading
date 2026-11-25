"""Static map of the serial stretches of the daily and monthly tick, for one exact build. Never runs the game.

    python tools/map_serial_stretches.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                         --parallel-tasks research/private/<id>/parallel_tasks.json
                                         --output research/private/<id>/serial_stretches.json

For each tick root (an address given below with how it was identified) it lists every direct call in order and, per
callee, a bounded static subtree: the unwind-table functions reachable through direct calls and jumps (depth
`--depth`), their total code bytes, whether the subtree builds any `SPdxParallelFor` callable (a reference to one of
the mapped vtables, meaning that work is already spread over the engine's workers), and the timing category the engine
itself brackets the call with, if any. Code bytes are a proxy for work, not a measurement: a small routine called
for every pop can cost more than a large routine called once. The ranking in research/ combines this with the
loop structure read from the disassembly; only the owner's profile settles real cost.
"""
import argparse
import bisect
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary

# Tick roots of 4.6.0 (6b23d65a). Identified by the std::function callables they build: the RTTI names of their
# lambdas name the function (`DailyUpdate@CGameState`, `MonthlyUpdate@CGameState`, `MonthlyUpdateSerial@CCountry`),
# and following each lambda's constructor up the direct-call chain ends in exactly one large routine.
ROOTS = {
    '4_6_0_6b23d65a': {
        'CGameState::DailyUpdate': 0x2f8660,
        'CGameState::MonthlyUpdate': 0x2fcfc0,
        'CCountry::MonthlyUpdateSerial (caller of its relations parallel-for)': 0x7c1f50,
    },
}


class Graph:
    def __init__(self, binary, parallel_vtables):
        self.b = binary
        self.starts = binary.starts
        self.parallel = parallel_vtables
        self.cache = {}

    def function(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        if i < 0:
            return None
        start, end = self.b.functions[i]
        return (start, end) if start <= rva < end else None

    def scan(self, start):
        """Direct call/jump targets outside the function, and whether it references a parallel-for vtable."""
        if start in self.cache:
            return self.cache[start]
        span = self.function(start)
        if not span:
            self.cache[start] = ([], False, 0)
            return self.cache[start]
        begin, end = span
        targets, parallel = [], False
        for ins in self.b.cs.disasm(self.b.read(begin, end - begin), begin):
            if ins.mnemonic in ('call', 'jmp') and ins.operands and ins.operands[0].type == capstone.CS_OP_IMM:
                t = ins.operands[0].imm
                if not begin <= t < end:
                    targets.append(t)
            for op in ins.operands:
                if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                    if ins.address + ins.size + op.mem.disp in self.parallel:
                        parallel = True
        self.cache[start] = (targets, parallel, end - begin)
        return self.cache[start]

    def subtree(self, root, depth):
        seen, frontier, total, parallel = set(), [root], 0, False
        for _ in range(depth + 1):
            nxt = []
            for f in frontier:
                span = self.function(f)
                if not span or span[0] in seen:
                    continue
                seen.add(span[0])
                targets, par, size = self.scan(span[0])
                total += size
                parallel |= par
                nxt += targets
            frontier = nxt
        return dict(functions=len(seen), code_bytes=total, builds_parallel_for=parallel)


def root_calls(binary, root):
    begin, end = next((s, e) for s, e in binary.functions if s == root)
    calls = []
    for ins in binary.cs.disasm(binary.read(begin, end - begin), begin):
        if ins.mnemonic == 'call' and ins.operands[0].type == capstone.CS_OP_IMM:
            calls.append((ins.address, ins.operands[0].imm))
    return (begin, end), calls


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--parallel-tasks', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--depth', type=int, default=5)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as exc:
        parser.exit(2, f'{exc}\n')
    roots = ROOTS.get(manifest['build_id'])
    if not roots:
        parser.exit(3, f'No reviewed tick roots for {manifest["build_id"]}\n')
    vtables = {int(t['vtable_rva'], 16) for t in json.loads(args.parallel_tasks.read_text(encoding='utf-8'))}
    graph = Graph(binary, vtables)
    result = dict(build_id=manifest['build_id'], depth=args.depth, roots=[],
                  limits='Static, bounded direct-call reach; indirect and virtual calls are not followed. '
                         'Code bytes are not time. No game execution.')
    for name, rva in roots.items():
        span, calls = root_calls(binary, rva)
        entries = []
        for site, target in calls:
            tree = graph.subtree(target, args.depth)
            entries.append(dict(site=hex(site), callee=hex(target), **tree))
        result['roots'].append(dict(name=name, rva=hex(rva), size=span[1] - span[0], calls=entries))
        big = sorted((e for e in entries if not e['builds_parallel_for']), key=lambda e: -e['code_bytes'])[:15]
        print(f'{name} {hex(rva)}: {len(entries)} direct calls; largest serial-only subtrees:')
        for e in big:
            print(f'  {e["site"]} -> {e["callee"]}: {e["code_bytes"]} bytes in {e["functions"]} functions')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    main()
