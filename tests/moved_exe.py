"""A moved-only executable, for the self-location proof that a build whose code only moved starts (tests/
test_self_locate.py, tests/test_self_locate_start.py): adjacent pairs of functions swapped in place, one of each pair a
routine the stable set needs, and everything that points at them or out of them pointed again, so every byte of code is
the reviewed build's except where it says where something is. Written to research/private (never committed).

A pair (A, B) is two whole functions in a row (their unwind ranges with the padding up to the next): each a primary
range without exception handler, chained unwind data, switch table or relocated pointer inside, holding whole every
reviewed span it touches, with no short branch that would leave its block. After the swap B starts where A started and
A follows it. Re-pointed: every call, jump and RIP-relative operand elsewhere that reaches either block (confirmed by
disassembling the routine holding it, or, in code no unwind range holds, the one instruction it belongs to), every
relative field inside either block that reaches outside it, every relocated pointer to either block, and the two unwind
entries (the table sorted again).

    python tests/moved_exe.py <build id> <stellaris.exe> <out.exe> [--pairs 24]   prints the address map as JSON
"""
import argparse
import bisect
import json
import struct
import sys
from pathlib import Path

import capstone
from capstone import x86

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import self_locate  # noqa: E402


def unwind_flags(exe, rva):
    info = exe.image.unwind.get(rva)
    head = exe.read(info, 1) if info is not None else b''
    return head[0] >> 3 if head else 0xff


def decode(exe, begin, end):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    return list(md.disasm(exe.read(begin, end - begin), begin))


def rel_fields(ins):
    """(field offset in the instruction, width, target) of the instruction's relative operand, if any."""
    out = []
    if 'rip' in ins.op_str and ins.disp_offset:
        out.append((ins.disp_offset, 4, ins.address + ins.size + ins.disp))
    if ins.imm_size and (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)) and ins.operands and \
            ins.operands[0].type == x86.X86_OP_IMM:
        out.append((ins.imm_offset, ins.imm_size, ins.operands[0].imm))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('build')
    ap.add_argument('exe')
    ap.add_argument('out')
    ap.add_argument('--pairs', type=int, default=24)
    a = ap.parse_args()
    exe = self_locate.Exe(a.exe)
    plan = self_locate.read_plan(a.build)
    needed = sorted({int(plan['fingerprints'][i]['rva'], 16) for row in plan['rows'].values() for i in row['routines']})
    begins = exe.begins
    ranges = exe.ranges
    slots = sorted(exe.ptr)

    def block(k):
        """The block of range k: from its start to the next range's start (its padding included)."""
        return ranges[k][0], (ranges[k + 1][0] if k + 1 < len(ranges) else ranges[k][1])

    spans = [(int(f['rva'], 16), int(f['rva'], 16) + f['size']) for f in plan['fingerprints']]

    def clean(k):
        b, e = block(k)
        if ranges[k][1] > e or unwind_flags(exe, ranges[k][0]) != 0:
            return None
        if any(s < e and b < t and not (b <= s and t <= e) for s, t in spans):
            return None                                            # a reviewed span reaching past the block: not a move
        if bisect.bisect_left(slots, b) != bisect.bisect_left(slots, e):
            return None                                            # a relocated pointer inside
        ins = decode(exe, b, ranges[k][1])
        if sum(i.size for i in ins) != ranges[k][1] - b:
            return None
        for i in ins:
            if i.disp_size == 4 and 'rip' not in i.op_str and 0x100000 <= i.disp < exe.image.image_size:
                return None                                        # a switch table: image-relative entries
            for off, width, target in rel_fields(i):
                if width == 1 and not b <= target < e:
                    return None                                    # a short branch out of the block
        return ins

    chosen, used = [], set()
    for rva in needed:
        k = bisect.bisect_left(begins, rva)
        if k >= len(ranges) - 2 or begins[k] != rva or k in used or k + 1 in used or k - 1 in used or k + 2 in used:
            continue
        ia, ib = clean(k), clean(k + 1)
        if ia is None or ib is None:
            continue
        chosen.append((k, ia, ib))
        used |= {k, k + 1}
        if len(chosen) == a.pairs:
            break
    # The address map.
    moves = []                                                     # (old begin, old end, delta)
    for k, _, _ in chosen:
        (ab, ae), (bb, be) = block(k), block(k + 1)
        moves.append((ab, ae, be - ae))                            # A moves up by |B|
        moves.append((bb, be, ab - bb))                            # B moves down to A's start
    moves.sort()
    move_begins = [m[0] for m in moves]

    def moved(x):
        i = bisect.bisect_right(move_begins, x) - 1
        return x + moves[i][2] if i >= 0 and x < moves[i][1] else x

    def block_of(x):
        i = bisect.bisect_right(move_begins, x) - 1
        return i if i >= 0 and x < moves[i][1] else None

    data = bytearray(exe.data)
    image = exe.image

    def put(rva, raw):
        o = image.offset(rva)
        data[o:o + len(raw)] = raw

    # References from outside the blocks into them: candidates by byte pattern, confirmed by disassembling the routine
    # holding them; in code no unwind range holds (a thunk), by decoding the one instruction the field would belong to.
    every_target = set()
    for b, e, _ in moves:
        every_target |= set(range(b, e))
    calls = exe.branch_sites(every_target)
    rips = exe.rip_fields_to(every_target)
    candidates = {f for fs in list(calls.values()) + list(rips.values()) for f in fs if block_of(f) is None}
    holders, fixed = {}, 0
    for f in sorted(candidates):
        h = exe.holder(f)
        if h is not None:
            holders.setdefault(h, []).append(f)
            continue
        for start in (f - 1, f - 2, f - 3, f - 4):
            ins = decode(exe, start, start + 15)[:1]
            hit = [(off, w, t) for i in ins for off, w, t in rel_fields(i) if i.address + off == f and w == 4]
            if hit and block_of(hit[0][2]) is not None:
                put(f, struct.pack('<i', moved(hit[0][2]) - (ins[0].address + ins[0].size)))
                fixed += 1
                break
    for (hb, he), fields_ in holders.items():
        want = set(fields_)
        for ins in decode(exe, hb, he):
            for off, width, target in rel_fields(ins):
                at = ins.address + off
                if at in want and width == 4 and block_of(target) is not None:
                    new = moved(target) - (ins.address + ins.size)
                    put(at, struct.pack('<i', new))
                    fixed += 1
    # The blocks themselves: copied to their new place, their relative fields reaching outside pointed again.
    originals = {b: bytes(exe.read(b, e - b)) for b, e, _ in moves}
    for b, e, delta in moves:
        put(b + delta, originals[b])
    for k, ia, ib in chosen:
        for ins_list in (ia, ib):
            for ins in ins_list:
                for off, width, target in rel_fields(ins):
                    home = block_of(ins.address)
                    if block_of(target) == home and target != moves[home][1]:
                        continue                                   # inside its own block: moves with it
                    new_end = moved(ins.address) + ins.size
                    value = moved(target) - new_end
                    if width == 4:
                        put(moved(ins.address) + off, struct.pack('<i', value))
                    else:
                        sys.exit(f'{ins.address:#x}: a short branch out of its block')
    # Relocated pointers to the blocks.
    for slot, value in exe.ptr.items():
        if block_of(value) is not None:
            put(slot, struct.pack('<Q', moved(value) + exe.base))
    # The unwind table: the two entries of each pair, then sorted again.
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    ex_rva, ex_size = struct.unpack_from('<II', data, pe + 24 + 112 + 3 * 8)
    o = image.offset(ex_rva)
    entries = [list(struct.unpack_from('<III', data, o + 12 * i)) for i in range(ex_size // 12)]
    for entry in entries:
        if block_of(entry[0]) is not None:
            delta = moved(entry[0]) - entry[0]
            entry[0] += delta
            entry[1] += delta
    entries.sort()
    for i, entry in enumerate(entries):
        struct.pack_into('<III', data, o + 12 * i, *entry)
    Path(a.out).write_bytes(bytes(data))
    print(json.dumps(dict(pairs=len(chosen), references=fixed, moves=[[hex(b), hex(e), d] for b, e, d in moves])))


if __name__ == '__main__':
    main()
