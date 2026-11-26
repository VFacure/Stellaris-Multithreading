"""Call-by-call side-effect map of CCountry::DailyUpdate for one exact build. Never runs the game.

    python tools/map_country_daily.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                      --output research/private/<id>/country_daily_callgraph.json

For every call site in the routine (direct and indirect, in program order) it walks the bounded static subtree of
the callee (direct calls and jumps, depth `--depth`) and records the side-effect classes that decide whether the
call can move to a worker thread:

- `rng`: reaches the engine's main-thread random generator (calls it, or touches its state words directly);
- `message`: reaches the player-message constructor or poster;
- `global_writes`: stores to a fixed address in the image (a static or global). Stores inside an MSVC thread-safe
  local-static initialisation block are counted apart in `static_init_writes`: they run once, under the CRT lock;
- `atomics`: `lock`-prefixed or `xchg` instructions (shared counters, flags or locks);
- `allocates`: reaches the CRT allocator;
- `indirect_calls`: virtual or function-pointer calls in the subtree. These are not followed, so a subtree with any
  is *unproven*, not pure: script triggers and effects run through them.
- `unwound_leaves`: direct targets with no unwind entry (frame-less code this pass does not scan);
- `gamestate_access`: reaches a routine that asserts "Illegal call to AccessCurrentGameState!" (it reads the global
  game state the way only main-thread code is meant to).

A call is a parallel candidate only when its subtree is fully resolved (no indirect calls), draws no random numbers,
posts no message and writes no global. Everything else stays serial. Static and conservative: an unresolved subtree
is never promoted.
"""
import argparse
import bisect
import json
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary

# Reviewed anchors of 4.6.0 (6b23d65a). Each is identified by the string or structure named beside it.
ANCHORS = {
    '4_6_0_6b23d65a': dict(
        root=0x7bdd90,             # CCountry::DailyUpdate: the per-country call of the daily loop at 0x2fa6d9
        rng_entry=0x1c2df80,       # asserts 'Calling random outside of the main thread!', then steps the state
        rng_state=(0x334de08, 0x334de0c),  # the two state words the generator reads and advances
        message_post=0x3c2620,     # the only user of 'Failed to post message type %s (%i).'
        message_create=0x3c2510,   # builds a message from a key such as 'COUNTRY_EDICT_EXPIRED' and posts it
        allocator=(0x21da170, 0x21da1ac),  # operator new / operator delete (sized), called with byte counts
        # MSVC thread-safe local statics: _Init_thread_header compares the TLS epoch with the guard and takes the CRT
        # lock; _Init_thread_footer bumps the epoch 0x2a1bb0c under that lock. A store between the two calls
        # initialises a function-local static exactly once, so it is not a race between daily workers.
        static_init=(0x21da698, 0x21da638),
    ),
}

GAMESTATE_ASSERT = 'Illegal call to AccessCurrentGameState!'


class Walker:
    def __init__(self, binary, anchors, gamestate_functions):
        self.b = binary
        self.a = anchors
        self.gamestate = gamestate_functions
        self.cache = {}

    def span(self, rva):
        i = bisect.bisect_right(self.b.starts, rva) - 1
        if i < 0:
            return None
        start, end = self.b.functions[i]
        return (start, end) if start <= rva < end else None

    def scan(self, start):
        """Facts about one function: direct targets outside it, and its own side-effect evidence."""
        if start in self.cache:
            return self.cache[start]
        span = self.span(start)
        facts = dict(targets=[], indirect=0, global_writes=set(), static_init_writes=set(), atomics=0,
                     rng_state=False, size=0)
        if span:
            begin, end = span
            facts['size'] = end - begin
            in_init = False
            for ins in self.b.cs.disasm(self.b.read(begin, end - begin), begin):
                ops = ins.operands
                if ins.mnemonic in ('call', 'jmp') and ops:
                    if ops[0].type == capstone.CS_OP_IMM:
                        t = ops[0].imm
                        if not begin <= t < end:
                            facts['targets'].append(t)
                        if ins.mnemonic == 'call' and t == self.a['static_init'][0]:
                            in_init = True
                        elif ins.mnemonic == 'call' and t == self.a['static_init'][1]:
                            in_init = False
                    elif ins.mnemonic == 'call' or ops[0].type == capstone.CS_OP_MEM:
                        facts['indirect'] += 1
                if ins.prefix[0] == x86.X86_PREFIX_LOCK or (ins.mnemonic == 'xchg' and any(
                        o.type == capstone.CS_OP_MEM for o in ops)):
                    facts['atomics'] += 1
                for i, op in enumerate(ops):
                    if op.type != capstone.CS_OP_MEM or op.mem.base != x86.X86_REG_RIP:
                        continue
                    target = ins.address + ins.size + op.mem.disp
                    if target in self.a['rng_state']:
                        facts['rng_state'] = True
                    written = i == 0 and ins.mnemonic not in ('cmp', 'test', 'push', 'call', 'jmp', 'lea') \
                        and not ins.mnemonic.startswith(('ucomis', 'comis', 'bt'))
                    if written or ins.mnemonic in ('bts', 'btr', 'btc'):
                        if op.access & capstone.CS_AC_WRITE:
                            facts['static_init_writes' if in_init else 'global_writes'].add(target)
        self.cache[start] = facts
        return facts

    def subtree(self, root, depth):
        seen, frontier = set(), [root]
        out = dict(functions=0, code_bytes=0, rng=False, message=False, allocates=False, indirect_calls=0,
                   atomics=0, global_writes=set(), gamestate_access=False, depth_limited=False,
                   unwound_leaves=0, static_init_writes=set())
        for level in range(depth + 1):
            nxt = []
            for f in frontier:
                if f == self.a['rng_entry']:
                    out['rng'] = True
                if f in (self.a['message_post'], self.a['message_create']):
                    out['message'] = True
                if f in self.a['allocator']:
                    out['allocates'] = True
                if f in self.a['static_init']:
                    continue  # CRT guard routines: lock-protected, see ANCHORS
                span = self.span(f)
                if not span:
                    if f not in self.a['allocator']:
                        out['unwound_leaves'] += 1  # frame-less code with no unwind entry: not scanned
                    continue
                if span[0] in seen:
                    continue
                if span[0] in self.gamestate:
                    out['gamestate_access'] = True
                seen.add(span[0])
                facts = self.scan(span[0])
                out['functions'] += 1
                out['code_bytes'] += facts['size']
                out['indirect_calls'] += facts['indirect']
                out['atomics'] += facts['atomics']
                out['global_writes'] |= facts['global_writes']
                out['static_init_writes'] |= facts['static_init_writes']
                out['rng'] |= facts['rng_state']
                nxt += facts['targets']
            if level == depth and nxt:
                out['depth_limited'] = any(self.span(t) and self.span(t)[0] not in seen for t in nxt)
            frontier = nxt
        out['global_writes'] = sorted(hex(g) for g in out['global_writes'])
        out['static_init_writes'] = len(out['static_init_writes'])
        return out


def classify(tree):
    if tree['rng'] or tree['message']:
        return 'serial: draws random numbers or posts messages'
    if tree['global_writes']:
        return 'serial: writes a global'
    if tree['indirect_calls'] or tree['depth_limited'] or tree['unwound_leaves']:
        return 'unproven: indirect calls, unscanned leaves or depth limit'
    return 'parallel candidate'


def call_sites(binary, root):
    begin, end = next((s, e) for s, e in binary.functions if s == root)
    sites = []
    for ins in binary.cs.disasm(binary.read(begin, end - begin), begin):
        if ins.mnemonic != 'call':
            continue
        op = ins.operands[0]
        if op.type == capstone.CS_OP_IMM:
            sites.append((ins.address, op.imm, None))
        else:
            sites.append((ins.address, None, ins.op_str))
    return (begin, end), sites


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--depth', type=int, default=6)
    parser.add_argument('--root', type=lambda v: int(v, 16),
                        help='Map this callee instead of the reviewed root (hex RVA), to go one level down')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as exc:
        parser.exit(2, f'{exc}\n')
    anchors = ANCHORS.get(manifest['build_id'])
    if not anchors:
        parser.exit(3, f'No reviewed anchors for {manifest["build_id"]}\n')
    gamestate = {int(r['function'][0], 16) for r in binary.refs(GAMESTATE_ASSERT) if r['function']}
    walker = Walker(binary, anchors, gamestate)
    root = args.root if args.root is not None else anchors['root']
    span, sites = call_sites(binary, root)
    calls = []
    for site, target, indirect in sites:
        if target is None:
            calls.append(dict(site=hex(site), indirect=indirect, verdict='unproven: indirect call site'))
            continue
        tree = walker.subtree(target, args.depth)
        calls.append(dict(site=hex(site), callee=hex(target), verdict=classify(tree), **tree))
    summary = {}
    for c in calls:
        summary[c['verdict']] = summary.get(c['verdict'], 0) + 1
    result = dict(build_id=manifest['build_id'], root=hex(root), size=span[1] - span[0],
                  depth=args.depth, gamestate_assert_functions=len(gamestate), summary=summary, calls=calls,
                  limits='Static and bounded: indirect calls are counted, not followed, so a subtree with any is '
                         'unproven. Global writes are RIP-relative stores only; writes through pointers to shared '
                         'objects (other countries, the galaxy) are not visible to this pass. No game execution.')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(f'{hex(root)}: {len(calls)} call sites, depth {args.depth}')
    for verdict, n in sorted(summary.items()):
        print(f'  {n:3d}  {verdict}')
    for c in calls:
        if c['verdict'] == 'parallel candidate':
            print(f'  candidate {c["site"]} -> {c["callee"]}: {c["code_bytes"]} bytes, {c["functions"]} functions')


if __name__ == '__main__':
    main()
