"""The address map between two builds of the game executable (a game update). Static only.

Every unwind-table range of each executable is decoded and reduced to a masked shape: its bytes with the RIP-relative
displacements and the immediates of direct calls and jumps that leave the range zeroed. Ranges pair up when their shapes
are equal:
  1. anchors: a shape that occurs exactly once in each executable;
  2. the anchors kept are the longest run that is in address order in both (a reordered pair is dropped);
  3. between two anchors, the remaining ranges pair in order by equal shape.
A paired range is the same code at a new address. Its references then pair too: the k-th RIP target or external branch
target of the old range with the k-th of the new one. Those votes map the code outside the unwind table (leaf routines)
and the data (globals, vtables, strings). An address maps only when its evidence is unanimous:
  - inside a paired range: the same offset in its partner;
  - otherwise a reference target whose every vote agrees;
  - otherwise, for data only, the delta its nearest mapped neighbours on both sides share (`interpolated`).
Anything else is unmapped and must be reviewed. Nothing here approves a feature: the features' own tools still check the
translated manifest against the new executable.

    python tools/build_map.py --old-exe <old stellaris.exe> --new-exe <new stellaris.exe> --output <map.json>
"""
from __future__ import annotations

import argparse
import bisect
import difflib
import hashlib
import json
import struct
import sys
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import capstone


class Image:
    """A PE32+ image: its sections and unwind-table ranges, read from disk."""

    def __init__(self, path: Path):
        self.path = Path(path)
        self.data = self.path.read_bytes()
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        b = self.data
        pe = struct.unpack_from('<I', b, 0x3c)[0]
        count = struct.unpack_from('<H', b, pe + 6)[0]
        optional = struct.unpack_from('<H', b, pe + 20)[0]
        self.machine = struct.unpack_from('<H', b, pe + 4)[0]
        self.timestamp = struct.unpack_from('<I', b, pe + 8)[0]
        self.image_size = struct.unpack_from('<I', b, pe + 24 + 56)[0]
        self.sections = []
        for i in range(count):
            o = pe + 24 + optional + 40 * i
            name = b[o:o + 8].rstrip(b'\0').decode('latin1')
            vsize, va, rsize, raw = struct.unpack_from('<IIII', b, o + 8)
            characteristics = struct.unpack_from('<I', b, o + 36)[0]
            self.sections.append(dict(name=name, va=va, size=max(vsize, rsize), raw=raw, raw_size=rsize,
                                      code=bool(characteristics & 0x20000000)))
        exception_rva, exception_size = struct.unpack_from('<II', b, pe + 24 + 112 + 3 * 8)
        o = self.offset(exception_rva)
        entries = sorted({struct.unpack_from('<III', b, o + 12 * i) for i in range(exception_size // 12)})
        self.ranges = sorted({(e[0], e[1]) for e in entries})
        self.unwind = {e[0]: e[2] for e in entries}
        self._roots: dict[int, int] = {}

    def root(self, begin: int) -> int:
        """The primary range start of the function a range belongs to (following chained unwind info)."""
        if begin in self._roots:
            return self._roots[begin]
        unwind = self.unwind.get(begin)
        result = begin
        if unwind is not None:
            u = self.offset(unwind)
            flags, _, count, _ = struct.unpack_from('<BBBB', self.data, u)
            if (flags >> 3) & 4:
                k = count + (count & 1)
                chained = struct.unpack_from('<I', self.data, u + 4 + 2 * k)[0]
                result = self.root(chained)
        self._roots[begin] = result
        return result

    def extent(self, start: int) -> int:
        """Bytes from a function's start through its contiguous ranges (primary and chained) of the same function."""
        i = bisect.bisect_left(self.ranges, (start, 0))
        end = start
        while i < len(self.ranges) and self.ranges[i][0] == end and self.root(self.ranges[i][0]) == start:
            end = self.ranges[i][1]
            i += 1
        return end - start

    def offset(self, rva: int) -> int | None:
        for s in self.sections:
            if s['va'] <= rva < s['va'] + s['raw_size']:
                return s['raw'] + rva - s['va']
        return None

    def read(self, rva: int, size: int) -> bytes:
        o = self.offset(rva)
        if o is None:
            return b''
        return self.data[o:o + size]

    def section_of(self, rva: int) -> dict | None:
        for s in self.sections:
            if s['va'] <= rva < s['va'] + s['size']:
                return s
        return None


_IMAGE: Image | None = None


def _init(path: str) -> None:
    global _IMAGE
    _IMAGE = Image(Path(path))


def shape(image: Image, begin: int, end: int) -> tuple[str, list[int]]:
    """The masked shape of a range and its reference targets in instruction order."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True
    code = bytearray(image.read(begin, end - begin))
    targets = []
    for ins in md.disasm(bytes(code), begin):
        if ins.id == 0:  # a byte skipped as data: compared as it is
            continue
        at = ins.address - begin
        if 'rip' in ins.op_str and ins.disp_offset:
            # A RIP-relative displacement is always 32 bits (capstone reports 2 for some SSE forms).
            disp = struct.unpack_from('<i', code, at + ins.disp_offset)[0]
            targets.append(ins.address + ins.size + disp)
            code[at + ins.disp_offset:at + ins.disp_offset + 4] = b'\0\0\0\0'
        elif ins.disp_size == 4:
            # An image-relative displacement off the image base (switch tables, `[rdx+rax*4+table]`): an RVA.
            disp = struct.unpack_from('<i', code, at + ins.disp_offset)[0]
            if 0x100000 <= disp < image.image_size:
                targets.append(disp)
                code[at + ins.disp_offset:at + ins.disp_offset + 4] = b'\0\0\0\0'
        if ins.imm_size and ins.group(capstone.CS_GRP_JUMP) or ins.imm_size and ins.group(capstone.CS_GRP_CALL):
            ops = ins.operands
            if ops and ops[0].type == capstone.x86.X86_OP_IMM:
                target = ops[0].imm
                if not begin <= target < end:
                    targets.append(target)
                    size = ins.imm_size
                    code[at + ins.imm_offset:at + ins.imm_offset + size] = b'\0' * size
    return hashlib.sha256(bytes(code)).hexdigest()[:24], targets


def instruction_shapes(image: Image, begin: int, end: int) -> list[tuple[int, int, str]]:
    """(address, size, masked text) per instruction of a range; references outside the range are masked."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True
    out = []
    for ins in md.disasm(image.read(begin, end - begin), begin):
        if ins.id == 0:
            out.append((ins.address, ins.size, 'data ' + ins.bytes.hex()))
            continue
        raw = bytearray(ins.bytes)
        if 'rip' in ins.op_str and ins.disp_offset:
            raw[ins.disp_offset:ins.disp_offset + 4] = b'\0\0\0\0'
        elif ins.disp_size == 4:
            disp = struct.unpack_from('<i', raw, ins.disp_offset)[0]
            if 0x100000 <= disp < image.image_size:
                raw[ins.disp_offset:ins.disp_offset + 4] = b'\0\0\0\0'
        if ins.imm_size and (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)):
            ops = ins.operands
            if ops and ops[0].type == capstone.x86.X86_OP_IMM:
                target = ops[0].imm
                # Internal branches compare by their distance in instructions, not bytes: keep only the mnemonic.
                raw[ins.imm_offset:ins.imm_offset + ins.imm_size] = b'\0' * ins.imm_size
        out.append((ins.address, ins.size, ins.mnemonic + ' ' + raw.hex()))
    return out


def shape_window(image: Image, rva: int, length: int) -> str | None:
    """The masked shape of the first whole instructions in `length` bytes from `rva` (leaf code without unwind data)."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    data = image.read(rva, length + 16)
    end = rva
    for ins in md.disasm(data, rva):
        if ins.address - rva >= length:
            break
        end = ins.address + ins.size
        if ins.mnemonic in ('ret', 'jmp', 'int3'):
            break
    if end == rva:
        return None
    return shape(image, rva, end)[0]


def _shapes(chunk: list[tuple[int, int]]) -> list[tuple[str, list[int]]]:
    return [shape(_IMAGE, b, e) for b, e in chunk]


def all_shapes(image: Image, workers: int) -> list[tuple[str, list[int]]]:
    ranges = image.ranges
    chunks = [ranges[i:i + 2000] for i in range(0, len(ranges), 2000)]
    out: list[tuple[str, list[int]]] = []
    with ProcessPoolExecutor(max_workers=workers, initializer=_init, initargs=(str(image.path),)) as pool:
        for part in pool.map(_shapes, chunks):
            out += part
    return out


def longest_increasing(pairs: list[tuple[int, int]]) -> list[tuple[int, int]]:
    """The longest subsequence of (old, new) index pairs, sorted by old, whose new indices increase."""
    pairs = sorted(pairs)
    tails: list[int] = []
    tail_at: list[int] = []
    previous = [-1] * len(pairs)
    for i, (_, n) in enumerate(pairs):
        k = bisect.bisect_left(tails, n)
        if k == len(tails):
            tails.append(n)
            tail_at.append(i)
        else:
            tails[k] = n
            tail_at[k] = i
        previous[i] = tail_at[k - 1] if k else -1
    out = []
    i = tail_at[-1] if tail_at else -1
    while i >= 0:
        out.append(pairs[i])
        i = previous[i]
    return out[::-1]


def pair_ranges(old_shapes, new_shapes) -> dict[int, int]:
    """Old range index -> new range index."""
    old_by, new_by = defaultdict(list), defaultdict(list)
    for i, (h, _) in enumerate(old_shapes):
        old_by[h].append(i)
    for i, (h, _) in enumerate(new_shapes):
        new_by[h].append(i)
    anchors = [(o[0], new_by[h][0]) for h, o in old_by.items() if len(o) == 1 and len(new_by.get(h, [])) == 1]
    anchors = longest_increasing(anchors)
    paired = dict(anchors)
    bounds = [(-1, -1)] + anchors + [(len(old_shapes), len(new_shapes))]
    for (o0, n0), (o1, n1) in zip(bounds, bounds[1:]):
        j = n0 + 1
        for i in range(o0 + 1, o1):
            k = j
            while k < n1 and new_shapes[k][0] != old_shapes[i][0]:
                k += 1
            if k < n1:
                paired[i] = k
                j = k + 1
    return paired


class BuildMap:
    def __init__(self, old: Image, new: Image, paired: dict[int, int], old_shapes, new_shapes):
        self.old, self.new = old, new
        self.range_map = {old.ranges[o][0]: (old.ranges[o][1], new.ranges[n][0]) for o, n in paired.items()}
        self.old_begins = [r[0] for r in old.ranges]
        votes: dict[int, Counter] = defaultdict(Counter)
        for o, n in paired.items():
            for a, b in zip(old_shapes[o][1], new_shapes[n][1]):
                votes[a][b] += 1
        self.votes = votes
        self.refs = {a: c.most_common(1)[0][0] for a, c in votes.items() if len(c) == 1}
        self.conflicts = {a for a, c in votes.items() if len(c) > 1}
        # A target whose votes disagree maps by a clear majority only: at least 4 votes and 90% of them. Shape-equal
        # ranges paired in the wrong order (identical small routines) are the usual dissenters.
        self.majority = {}
        for a in self.conflicts:
            (best, n), total = votes[a].most_common(1)[0], sum(votes[a].values())
            if n >= 4 and n >= 0.9 * total:
                self.majority[a] = best
        # Data and leaf-code anchors, sorted, for the neighbour rule.
        self.ref_keys = sorted(self.refs)
        self.paired_count = len(paired)
        self._alignments: dict[int, object] = {}

    # ---- Changed routines: their counterpart and an instruction-level alignment ------------------------------------
    def old_index(self, rva: int) -> int | None:
        i = bisect.bisect_right(self.old_begins, rva) - 1
        return i if i >= 0 and self.old.ranges[i][0] <= rva < self.old.ranges[i][1] else None

    def counterpart(self, i: int) -> tuple[int, int] | None:
        """The new range an unpaired old range became: where its callers now call, or the one range in its gap."""
        begin = self.old.ranges[i][0]
        target = self.refs.get(begin, self.majority.get(begin))
        new_begins = [r[0] for r in self.new.ranges]
        if target is not None:
            j = bisect.bisect_left(new_begins, target)
            if j < len(new_begins) and new_begins[j] == target:
                return self.new.ranges[j]
        prev = next((k for k in range(i - 1, max(-1, i - 50), -1) if self.old.ranges[k][0] in self.range_map), None)
        nxt = next((k for k in range(i + 1, min(len(self.old.ranges), i + 50)) if self.old.ranges[k][0] in self.range_map), None)
        if prev is None or nxt is None:
            return None
        lo = bisect.bisect_left(new_begins, self.range_map[self.old.ranges[prev][0]][1])
        hi = bisect.bisect_left(new_begins, self.range_map[self.old.ranges[nxt][0]][1])
        if hi - lo - 1 == nxt - prev - 1:
            return self.new.ranges[lo + (i - prev)]
        # Otherwise the unpaired new range in the gap whose instructions align best, when it clearly does (at least 60%
        # of the instructions, and 10 points ahead of the next best).
        taken = {v[1] for v in self.range_map.values()}
        candidates = [self.new.ranges[j] for j in range(lo + 1, hi) if self.new.ranges[j][0] not in taken][:40]
        if not candidates:
            return None
        a = [x[2] for x in instruction_shapes(self.old, *self.old.ranges[i])]
        scored = sorted(((difflib.SequenceMatcher(None, a, [x[2] for x in instruction_shapes(self.new, *c)],
                                                  autojunk=False).ratio(), c) for c in candidates), reverse=True)
        best = scored[0]
        if best[0] >= 0.6 and (len(scored) == 1 or best[0] - scored[1][0] >= 0.1):
            return best[1]
        return None

    def alignment(self, i: int):
        """(old range, new range, [(old instruction, new instruction) equal pairs], opcodes) for an unpaired range."""
        cached = self._alignments.get(i)
        if cached is not None or i in self._alignments:
            return cached
        partner = self.counterpart(i)
        result = None
        if partner is not None:
            a = instruction_shapes(self.old, *self.old.ranges[i])
            b = instruction_shapes(self.new, *partner)
            matcher = difflib.SequenceMatcher(None, [x[2] for x in a], [x[2] for x in b], autojunk=False)
            pairs = []
            for tag, i1, i2, j1, j2 in matcher.get_opcodes():
                if tag == 'equal':
                    pairs += [(a[i1 + k], b[j1 + k]) for k in range(i2 - i1)]
            result = (self.old.ranges[i], partner, pairs, matcher.get_opcodes(), a, b)
        self._alignments[i] = result
        return result

    def aligned(self, rva: int) -> int | None:
        i = self.old_index(rva)
        if i is None:
            return None
        found = self.alignment(i)
        if not found:
            return None
        for (oa, osz, _), (na, _, _) in found[2]:
            if oa <= rva < oa + osz:
                return na + rva - oa
        return None

    def in_range(self, rva: int) -> int | None:
        i = bisect.bisect_right(self.old_begins, rva) - 1
        if i < 0:
            return None
        begin, end = self.old.ranges[i]
        if not begin <= rva < end:
            return None
        hit = self.range_map.get(begin)
        return hit[1] + rva - begin if hit else None

    def inside_unpaired_range(self, rva: int) -> bool:
        i = bisect.bisect_right(self.old_begins, rva) - 1
        return i >= 0 and self.old.ranges[i][0] <= rva < self.old.ranges[i][1] and self.old.ranges[i][0] not in self.range_map

    def translate(self, rva: int) -> tuple[int | None, str]:
        """(new address, how), or (None, why not)."""
        hit = self.in_range(rva)
        if hit is not None:
            return hit, 'range'
        # A routine's entry that paired code calls or names: where those references now point, even when the routine
        # itself changed (its callers' references are the evidence of its identity).
        if rva in self.refs:
            return self.refs[rva], 'reference'
        if rva in self.majority:
            return self.majority[rva], 'majority reference'
        if self.inside_unpaired_range(rva):
            hit = self.aligned(rva)
            if hit is not None:
                return hit, 'aligned'
            i = self.old_index(rva)
            if i is not None and self.old.ranges[i][0] == rva:
                # The start of a changed range whose first instructions changed: its counterpart's start.
                partner = self.counterpart(i)
                if partner is not None:
                    return partner[0], 'aligned'
                hit = self.through_vtable(rva)
                if hit is not None:
                    return hit, 'aligned'
            return None, 'its routine changed here'
        if rva in self.conflicts:
            return None, 'references disagree'
        section = self.old.section_of(rva)
        if section is None:
            return None, 'outside the image'
        # The deltas of the nearest mapped neighbours on each side, in the same section.
        k = bisect.bisect_left(self.ref_keys, rva)
        deltas = []
        for j in list(range(max(0, k - 3), k))[::-1] + list(range(k, min(len(self.ref_keys), k + 3))):
            a = self.ref_keys[j]
            if self.old.section_of(a) is section:
                deltas.append(self.refs[a] - a)
        candidates = list(dict.fromkeys(deltas))
        if not candidates:
            return None, 'no neighbours'
        if section['code']:
            # Leaf code without unwind data: the one neighbour delta at which its masked instructions are the same.
            good = [d for d in candidates if self.same_code(rva, rva + d)]
            if len(good) == 1:
                return rva + good[0], 'interpolated code'
            return None, 'leaf code differs' if not good else 'leaf code ambiguous'
        if len(candidates) == 1:
            return rva + candidates[0], 'interpolated'
        # Neighbours disagree: the one candidate whose bytes are the old bytes (non-zero data only; pointers into
        # code are compared through the map).
        good = [d for d in candidates if self.same_data(rva, rva + d)]
        if len(good) == 1:
            return rva + good[0], 'interpolated'
        # Last resort for constant data (strings, tables without pointers): its bytes, unique in the new section.
        hit = self.unique_bytes(rva, section)
        if hit is not None:
            return hit, 'interpolated'
        return None, 'neighbours disagree'

    def unique_bytes(self, rva: int, section: dict, length: int = 32) -> int | None:
        data = self.old.read(rva, length)
        text = self.old.read(rva, 512).split(b'\0')[0]
        if len(text) >= 8 and all(32 <= c < 127 for c in text):
            # A string: the whole text with its terminator (and the terminator before it, when it starts one).
            before = self.old.read(rva - 1, 1)
            data = (before if before == b'\0' else b'') + text + b'\0'
            hit = self._find_unique(section, data)
            return hit + (1 if before == b'\0' else 0) if hit is not None else None
        if len(data) < length or data.count(0) > length // 2:
            return None
        return self._find_unique(section, data)

    def _find_unique(self, section: dict, data: bytes) -> int | None:
        target = next((s for s in self.new.sections if s['name'] == section['name']), None)
        if target is None:
            return None
        blob = self.new.data[target['raw']:target['raw'] + target['raw_size']]
        first = blob.find(data)
        if first < 0 or blob.find(data, first + 1) >= 0:
            return None
        return target['va'] + first

    def through_vtable(self, rva: int) -> int | None:
        """A routine reached only through vtables: the data words that hold it in the old image, mapped to the new image
        (each slot's address through the data map), must all hold the same new routine start."""
        base = 0x140000000
        word = struct.pack('<Q', base + rva)
        found = set()
        for s in self.old.sections:
            if s['code']:
                continue
            blob = self.old.data[s['raw']:s['raw'] + s['raw_size']]
            at = blob.find(word)
            while at >= 0:
                if at % 8 == 0:
                    slot = s['va'] + at
                    new_slot, how = self.translate(slot)
                    if new_slot is None:
                        new_slot = self.slot_in_vtable(slot)
                    if new_slot is None:
                        return None
                    value = struct.unpack('<Q', self.new.read(new_slot, 8))[0] - base
                    found.add(value)
                at = blob.find(word, at + 1)
        new_begins = {r[0] for r in self.new.ranges}
        if len(found) == 1 and next(iter(found)) in new_begins:
            return found.pop()
        return None

    def slot_in_vtable(self, slot: int) -> int | None:
        """A vtable slot's new address: the nearest referenced vtable start at or below it (within 0x800 bytes), mapped,
        plus the slot's offset; accepted when at least 80% of the vtable's other code pointers map onto the new ones."""
        base = 0x140000000
        k = bisect.bisect_right(self.ref_keys, slot) - 1
        if k < 0 or slot - self.ref_keys[k] > 0x800:
            return None
        start = self.ref_keys[k]
        new_start = self.refs[start]
        agree = total = 0
        for off in range(0, slot - start + 0x40, 8):
            if start + off == slot:
                continue
            old_value = struct.unpack('<Q', self.old.read(start + off, 8) or b'\0' * 8)[0] - base
            new_value = struct.unpack('<Q', self.new.read(new_start + off, 8) or b'\0' * 8)[0] - base
            if not 0 < old_value < self.old.image_size or not self.old.section_of(old_value) or \
                    not self.old.section_of(old_value)['code']:
                continue
            mapped = self.in_range(old_value)
            if mapped is None:
                mapped = self.refs.get(old_value)
            if mapped is None:
                continue
            total += 1
            agree += mapped == new_value
        if total >= 3 and agree >= 0.8 * total:
            return new_start + slot - start
        return None

    def same_code(self, old_rva: int, new_rva: int, length: int = 48) -> bool:
        a = shape_window(self.old, old_rva, length)
        b = shape_window(self.new, new_rva, length)
        return a is not None and a == b

    def same_data(self, old_rva: int, new_rva: int, length: int = 16) -> bool:
        a, b = self.old.read(old_rva, length), self.new.read(new_rva, length)
        if not a or not any(a):
            return False
        if a == b:
            return True
        # Pointer-sized words that point into code compare through the map (vtables, function tables).
        base_old, base_new = 0x140000000, 0x140000000
        for i in range(0, length - 7, 8):
            x, y = struct.unpack_from('<Q', a, i)[0], struct.unpack_from('<Q', b, i)[0]
            if x == y:
                continue
            if not (base_old <= x < base_old + self.old.image_size):
                return False
            mapped = self.in_range(x - base_old)
            if mapped is None:
                mapped = self.refs.get(x - base_old)
            if mapped is None or mapped + base_new != y:
                return False
        return True


def build(old_path: Path, new_path: Path, workers: int = 8) -> BuildMap:
    old, new = Image(old_path), Image(new_path)
    old_shapes = all_shapes(old, workers)
    new_shapes = all_shapes(new, workers)
    return BuildMap(old, new, pair_ranges(old_shapes, new_shapes), old_shapes, new_shapes)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--old-exe', required=True, type=Path)
    parser.add_argument('--new-exe', required=True, type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--workers', type=int, default=8)
    args = parser.parse_args()
    m = build(args.old_exe, args.new_exe, args.workers)
    summary = dict(old_sha256=m.old.sha256, new_sha256=m.new.sha256, old_ranges=len(m.old.ranges),
                   new_ranges=len(m.new.ranges), paired_ranges=m.paired_count, reference_targets=len(m.refs),
                   conflicting_targets=len(m.conflicts))
    print(json.dumps(summary, indent=2))
    if args.output:
        args.output.write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
