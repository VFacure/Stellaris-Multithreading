"""Which of the engine's own worker passes build script scopes? Static only; never runs the game.

    python tools/map_script_scopes.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                      --tasks research/private/<id>/parallel_tasks.json
                                      --output research/private/<id>/script_scopes_on_workers.json

Game code that evaluates script builds a scope object first, inline, by storing the scope class's vtable into a
local. That store is a fixed signature (`lea reg, [rip + scope_vtable]`). This tool lists every function holding it
and intersects them with the direct-call subtree (depth `--depth`) of each parallel-for kernel the engine itself
runs on its workers (tools/map_parallel_tasks.py). A hit shows that the developers evaluate script from a worker
thread in that pass. It is a lower bound: virtual calls are not followed, so passes that reach script only through
them are not counted.
"""
import argparse
import json
from pathlib import Path

import capstone

from binary_query import Binary

# Reviewed per build. 4.6.0: the vtable stored at the head of the scope local in CCountry::DailyUpdate (0x7bdfee),
# just before the edict trigger checks receive that local as their scope argument.
SCOPE_VTABLE = {'4_6_0_6b23d65a': 0x25488c8}


def direct_targets(binary, start, cache):
    if start not in cache:
        span = binary.enclosing(start)
        targets = []
        if span and span[0] == start:
            for ins in binary.cs.disasm(binary.read(start, span[1] - start), start):
                if ins.mnemonic in ('call', 'jmp') and ins.operands and ins.operands[0].type == capstone.CS_OP_IMM:
                    if not span[0] <= ins.operands[0].imm < span[1]:
                        targets.append(ins.operands[0].imm)
        cache[start] = targets
    return cache[start]


def subtree(binary, root, depth, cache):
    """Function start -> shortest direct-call path from the root."""
    paths, frontier = {}, [(root, [root])]
    for _ in range(depth + 1):
        following = []
        for target, path in frontier:
            span = binary.enclosing(target)
            if not span or span[0] in paths:
                continue
            paths[span[0]] = path
            following += [(t, path + [t]) for t in direct_targets(binary, span[0], cache)]
        frontier = following
    return paths


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--tasks', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--depth', type=int, default=6)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as exc:
        parser.exit(2, f'{exc}\n')
    vtable = SCOPE_VTABLE.get(manifest['build_id'])
    if vtable is None:
        parser.exit(3, f'No reviewed scope vtable for {manifest["build_id"]}\n')
    builders = {int(r['function'][0], 16) for r in binary.address_refs(vtable)
                if r['kind'] == 'rip_candidate' and r['function']}
    cache, kernels = {}, []
    tasks = json.loads(args.tasks.read_text(encoding='utf-8'))
    for task in tasks:
        kernel = task.get('kernel_rva') or task.get('invoke_rva')
        if not kernel:
            continue
        paths = subtree(binary, int(kernel, 16), args.depth, cache)
        hits = [f for f in paths if f in builders]
        if hits:
            nearest = min(hits, key=lambda f: len(paths[f]))
            kernels.append(dict(kernel=kernel, type=task['type'], scope_building_functions=len(hits),
                                nearest_path=[hex(p) for p in paths[nearest]], subtree_functions=len(paths)))
    result = dict(build_id=manifest['build_id'], scope_vtable=hex(vtable), depth=args.depth,
                  scope_building_functions=len(builders), parallel_kernels=len(tasks),
                  kernels_building_scopes=kernels,
                  limits='Lower bound: direct calls only, bounded depth. A kernel that reaches script through a '
                         'virtual call is not listed. No game execution.')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(f'{len(builders)} functions build a script scope; {len(kernels)} of {len(tasks)} engine worker kernels '
          f'reach one through direct calls (depth {args.depth})')
    for k in kernels:
        print(f'  {k["kernel"]}: {" -> ".join(k["nearest_path"])}')


if __name__ == '__main__':
    main()
