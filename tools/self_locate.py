"""Self-location: finding a reviewed build's stable set in a game build the extension has never seen.

A stable release names, per reviewed game build, the routines, call sites and globals of its fixed feature set
(research/builds/<id>/manifest.json). On an executable whose hash no release knows, the extension looks for the same
code instead of refusing at once. Every routine the stable set relies on must be found with its bytes identical to the
reviewed build's except in fields that only say where something is, and every such field must point, consistently,
at the counterparts of what it pointed at before. If every feature's routines and addresses are found that way, the
stable set starts on the new build with the addresses found; if any is not, nothing starts (all or nothing).

Fields (`fields`): what may differ in an unchanged routine of another build.
  rip       a RIP-relative displacement (target = start + end of the instruction + disp32)
  branch    the target of a direct call or jump that leaves the routine (target = start + end + rel)
  imagerel  an image-relative displacement off the image base (a switch table's rva)
  abs       a 64-bit absolute pointer the base relocations list (the loader rebases it)
  tls       a thread-local slot offset. Proven by a forward dataflow over the routine's own control flow (`Flow`):
            gs:[0x58] is the thread's TLS array, [array] this module's block (an executable's TLS index is always 0),
            and the immediate meets the block in a [x+y] operand, an `add x, y` or an `add x, [array]` (or is the
            displacement of [block+disp]). One old offset maps to one new across every located routine.
  line      a source line passed to the engine's diagnostics: the immediate in the line position of a call to a callee
            whose convention (`convention`) is proven over all its call sites in the build: one argument is a source
            path at >= 90% of at least 20 sites, and the line is the one immediate argument whose value differs between
            sites (or, when several differ, the one whose (file, value) pairs are unique at >= 75% of sites while every
            other stays below 25%). Any value.

A fingerprint is a routine reduced to what a build that never saw it can check: its length, the length of the unwind
range that starts it (0: leaf code without one), hashes of its bytes with every field zeroed, and its fields (offset,
width, kind, instruction end, the source value). The extension carries hashes and offsets, never code bytes.

The plan (`build_plan`, written to research/builds/<id>/self_locate.json.gz): the fingerprints, the source pointer tables
they sit in, the hashes of the strings they reference, and per stable feature the routines it needs verified and the
addresses its adapter holds. `locate(plan, exe)` is the reference matcher; src/self_locate.cpp does the same at start.

Rules, applied to a fixed point (every acceptance also requires agreement: the candidate's referenced targets equal
every old->new pair already known, and a referenced string hashes the same unless it is a build checksum):
  1. unique match: the one target range of the fingerprint's unwind length whose masked bytes hash the same;
  2. through the map: the map (located starts, the targets of located fields, vtables paired by RTTI class, the
     slots of a mapped table pairing in order) names the routine's new start, and the bytes there hash the same;
  3. identical copies: of several candidates, the one whose references agree with the map;
  4. elimination: the source has as many copies of the shape as the target has candidates, every other copy located
     at a distinct one;
  5. tables: a sibling slot of the routine's source table whose routine is located in exactly one target slot fixes
     the table; a located routine in one slot in both fixes its table's start when that start is code-referenced in
     the target too, with no start between;
  6. reverse: a call or jump field of the routine whose source target is mapped: every e8/e9 in the target reaching
     the new target is a candidate field (at most 64 candidates unless the candidates are already hash-checked);
  7. strings: leaf code that references a string is looked for at the RIP references to strings with that hash.
Then the final check: every located routine's fields re-derived (a target with two new addresses, or two old ones with
one new, is a clash; so is a TLS offset that maps two ways); the routines behind a clash and those map entries are
unusable. A feature resolves when each routine it needs is located and usable and each address it holds resolves.

    python tools/self_locate.py plan --build 4_6_1_9b78ebc2 --exe <its stellaris.exe>     writes the plan
    python tools/self_locate.py locate --build 4_6_1_9b78ebc2 --exe <any stellaris.exe> [--truth <build id>]
    python tools/self_locate.py fields --exe <stellaris.exe> --rva 0x34f6f0 --size 548
"""
from __future__ import annotations

import argparse
import bisect
import collections
import hashlib
import json
import pickle
import re
import struct
import sys
from dataclasses import dataclass, field as dc_field
from pathlib import Path

import capstone
from capstone import x86

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import build_map  # noqa: E402

FULL = {}
for _full, _parts in {'rax': 'eax ax al ah', 'rbx': 'ebx bx bl bh', 'rcx': 'ecx cx cl ch', 'rdx': 'edx dx dl dh',
                      'rsi': 'esi si sil', 'rdi': 'edi di dil', 'rbp': 'ebp bp bpl', 'rsp': 'esp sp spl'}.items():
    FULL[_full] = _full
    for _p in _parts.split():
        FULL[_p] = _full
for _n in range(8, 16):
    for _suffix in ('', 'd', 'w', 'b'):
        FULL[f'r{_n}{_suffix}'] = f'r{_n}'
VOLATILE = ('rax', 'rcx', 'rdx', 'r8', 'r9', 'r10', 'r11')
ARG_REGS = ('rcx', 'rdx', 'r8', 'r9')
FRAME = ('rsp', 'rbp')
SOURCE_PATH = re.compile(rb'^[ -~]*\\[ -~]*\.(cpp|h|hpp|inl)$', re.I)
RELATIVE = ('rip', 'branch')
TARGETS = ('rip', 'branch', 'imagerel', 'abs')        # fields that name an address
PREFIX = 16                                           # bytes the quick hash covers
BLOCK = 16                                            # bytes per block hash (the first difference's resolution)
FNV_OFFSET, FNV_PRIME = 0xcbf29ce484222325, 0x100000001b3
REVERSE_LIMIT = 64
CACHE = ROOT / 'research/private/self_locate'
HEX = re.compile(r'0x[0-9a-f]+')
FLOOR = 0x100000
SKIP_KEYS = ('note', 'evidence', 'sha256', 'original', 'patched', 'bytes')
GUARD = 'multiplayer_flag'                            # the build guard's row: needed by every start
# Manifest values that are TLS slot offsets (the adapter reads the engine's thread-local data at them): the record and
# its keys. Each value must be a TLS field of that record's own routine (tools/self_locate_header.py proves it); in a
# self-located build they follow the TLS map.
TLS_KEYS = {'routines.task_context_getter': ('flags_offset', 'pointer_offset'),
            'routines.modifier_scratch_getter': ('flags_offset', 'entries_offset'),
            'country_write_watch.thread_scratch': ('tls_slot_offset',)}
# Manifest values that are source lines the engine passes to a routine a feature calls the same way: the record and its
# keys. The value must be a proven line field of the record's own routines; in a self-located build it is read from
# those fields in the found code.
LINE_KEYS = {'pulse_spread': ('random_line',)}


def record_routines(node):
    """The routine records (rva, size) inside a manifest record, the record itself included."""
    out, stack = [], [node]
    while stack:
        n = stack.pop()
        if isinstance(n, dict):
            if {'rva', 'size'} <= n.keys() and isinstance(n.get('size'), int):
                out.append(n)
            stack.extend(v for k, v in n.items() if k not in SKIP_KEYS and isinstance(v, (dict, list)))
        elif isinstance(n, list):
            stack.extend(n)
    return out


def line_fields(manifest, plan):
    """{old line value: [(fingerprint rva, field offset)]} for each LINE_KEYS value: the proven line fields holding it in
    its record's routines."""
    by_rva = {fp.rva: fp for fp in plan.fingerprints}
    out = {}
    for record_path, keys in LINE_KEYS.items():
        node = manifest
        for part in record_path.split('.'):
            node = node.get(part) if isinstance(node, dict) else None
        if not isinstance(node, dict):
            continue
        fps = [by_rva[int(r['rva'], 16)] for r in record_routines(node) if int(r['rva'], 16) in by_rva]
        for key in keys:
            if key not in node or not fps:
                continue
            value = int(node[key], 16)
            sites = sorted({(fp.rva, f.offset) for fp in fps for f in fp.fields if f.kind == 'line' and f.value == value})
            if not sites:
                raise SystemExit(f'{manifest["build_id"]}: {record_path}.{key} = {node[key]} is no proven line field of its '
                                 'routines')
            out[value] = sites
    return out


def line_value(plan, exe, result, sites):
    """The value the sites' line fields hold in the found code, when every site is located and they agree; else None."""
    index = {fp.rva: i for i, fp in enumerate(plan.fingerprints)}
    values = set()
    for rva, offset in sites:
        i = index[rva]
        if i not in result.located or i in result.unusable:
            return None
        values.add(int.from_bytes(exe.read(result.located[i] + offset, 4), 'little'))
    return values.pop() if len(values) == 1 else None


def fnv64(data: bytes) -> int:
    """FNV-1a, 64 bits: the extension's quick hash of masked bytes and strings (src/self_locate.cpp computes the same)."""
    h = FNV_OFFSET
    for byte in data:
        h = ((h ^ byte) * FNV_PRIME) & 0xffffffffffffffff
    return h


# ----------------------------------------------------------------------------------------------------------------------
# The executable


class Exe:
    """An executable as both sides see it: bytes by rva, sections, unwind ranges, the 64-bit pointers its base
    relocations list (slot rva -> target rva) and the vtables its RTTI names."""

    def __init__(self, path):
        self.image = image = build_map.Image(Path(path))
        self.sha256, self.data, self.sections, self.ranges = image.sha256, image.data, image.sections, image.ranges
        b = image.data
        pe = struct.unpack_from('<I', b, 0x3c)[0]
        self.base = struct.unpack_from('<Q', b, pe + 24 + 24)[0]
        reloc_rva, reloc_size = struct.unpack_from('<II', b, pe + 24 + 112 + 5 * 8)
        self.ptr = {}
        o, end = image.offset(reloc_rva), image.offset(reloc_rva) + reloc_size
        while o + 8 <= end:
            page, size = struct.unpack_from('<II', b, o)
            if size < 8:
                break
            for k in range(8, size, 2):
                entry = struct.unpack_from('<H', b, o + k)[0]
                if entry >> 12 == 10:                                      # IMAGE_REL_BASED_DIR64
                    slot = page + (entry & 0xfff)
                    value = struct.unpack_from('<Q', image.read(slot, 8) or bytes(8))[0] - self.base
                    if 0 <= value < image.image_size:
                        self.ptr[slot] = value
            o += size
        self.slots_of = collections.defaultdict(list)
        for slot, value in self.ptr.items():
            self.slots_of[value].append(slot)
        self.by_len = collections.defaultdict(list)
        self.range_end = {}
        for s, e in self.ranges:
            self.by_len[e - s].append(s)
            self.range_end[s] = e
        self.begins = [s for s, _ in self.ranges]
        self.code = [(s['va'], image.data[s['raw']:s['raw'] + s['raw_size']]) for s in self.sections if s['code']]
        self.data_sections = [(s['va'], s['va'] + s['size']) for s in self.sections if not s['code']]
        self._vtables = None

    def read(self, rva, size):
        return self.image.read(rva, size)

    def holder(self, rva):
        i = bisect.bisect_right(self.begins, rva) - 1
        return self.ranges[i] if i >= 0 and rva < self.ranges[i][1] else None

    def is_code(self, rva):
        return any(va <= rva < va + len(blob) for va, blob in self.code)

    def string_hash(self, rva):
        """fnv64 of the printable NUL-terminated string at rva in a data section (4 bytes or more), else None; a build
        checksum (32, 40 or 64 lowercase hex digits) hashes to None too: it is new in every build by design."""
        if not any(b <= rva < e for b, e in self.data_sections):
            return None
        text = self.read(rva, 256).split(bytes(1))[0]
        if len(text) < 4 or not all(32 <= c < 127 for c in text):
            return None
        if len(text) in (32, 40, 64) and all(c in b'0123456789abcdef' for c in text):
            return None
        return fnv64(text + bytes(1))

    def vtables(self):
        """{fnv64 of (mangled class name, locator offset, constructor displacement offset): vtable rva}, for the keys
        with one vtable: the slot before a vtable points at its complete object locator."""
        if self._vtables is None:
            found = collections.defaultdict(list)
            for slot, col in self.ptr.items():
                head = self.read(col, 24)
                if len(head) < 24:
                    continue
                signature, offset, cd, td, _, own = struct.unpack('<IIIIII', head)
                if signature != 1 or own != col:
                    continue
                name = self.read(td + 16, 256).split(bytes(1))[0]
                if name.startswith(b'.?A'):
                    found[fnv64(name + struct.pack('<II', offset, cd))].append(slot + 8)
            self._vtables = {k: v[0] for k, v in found.items() if len(v) == 1}
        return self._vtables

    def is_locator_slot(self, slot):
        col = self.ptr.get(slot)
        head = self.read(col, 24) if col is not None else b''
        return len(head) == 24 and struct.unpack('<I', head[:4])[0] == 1 and struct.unpack('<I', head[20:24])[0] == col

    def rip_referenced(self, targets):
        """The targets a RIP-relative lea or mov (opcode 8d or 8b, modrm mod 00 rm 101) in the code reaches."""
        import numpy as np
        want = np.array(sorted(targets), dtype=np.int64)
        found = set()
        for va, blob in self.code:
            a = np.frombuffer(blob, dtype=np.uint8)
            idx = np.nonzero(((a[1:-4] & 0xc7) == 0x05) & ((a[:-5] == 0x8d) | (a[:-5] == 0x8b)))[0] + 2
            disp = (a[idx].astype(np.int64) | a[idx + 1].astype(np.int64) << 8 | a[idx + 2].astype(np.int64) << 16 |
                    a[idx + 3].astype(np.int64) << 24)
            disp = np.where(disp >= 2 ** 31, disp - 2 ** 32, disp)
            # The instruction ends after the displacement (no immediate follows for lea and mov reg, mem).
            t = va + idx + 4 + disp
            found |= {int(x) for x in t[np.isin(t, want)]}
        return found

    def rip_lea_fields_to(self, targets):
        """Every RIP-relative lea or mov (opcode 8d or 8b, modrm mod 00 rm 101) reaching one of `targets`:
        {target: [field rva]}, in address order."""
        import numpy as np
        want = np.array(sorted(targets), dtype=np.int64)
        out = collections.defaultdict(list)
        for va, blob in self.code:
            a = np.frombuffer(blob, dtype=np.uint8)
            idx = np.nonzero(((a[1:-4] & 0xc7) == 0x05) & ((a[:-5] == 0x8d) | (a[:-5] == 0x8b)))[0] + 2
            disp = (a[idx].astype(np.int64) | a[idx + 1].astype(np.int64) << 8 | a[idx + 2].astype(np.int64) << 16 |
                    a[idx + 3].astype(np.int64) << 24)
            disp = np.where(disp >= 2 ** 31, disp - 2 ** 32, disp)
            t = va + idx + 4 + disp
            for i in np.nonzero(np.isin(t, want))[0]:
                out[int(t[i])].append(va + int(idx[i]))
        return out

    def branch_sites(self, targets):
        """Every e8/e9 rel32 in the code reaching one of `targets`: {target: [field rva]}."""
        import numpy as np
        want = np.array(sorted(targets), dtype=np.int64)
        out = collections.defaultdict(list)
        for va, blob in self.code:
            a = np.frombuffer(blob, dtype=np.uint8)
            idx = np.nonzero((a[:-4] == 0xe8) | (a[:-4] == 0xe9))[0]
            rel = (a[idx + 1].astype(np.int64) | a[idx + 2].astype(np.int64) << 8 | a[idx + 3].astype(np.int64) << 16 |
                   a[idx + 4].astype(np.int64) << 24)
            rel = np.where(rel >= 2 ** 31, rel - 2 ** 32, rel)
            t = va + idx + 5 + rel
            for i in np.nonzero(np.isin(t, want))[0]:
                out[int(t[i])].append(va + int(idx[i]) + 1)
        return out

    def rip_fields_to(self, targets):
        """Every 4-byte window in the code read as a RIP displacement (the instruction ending right after it) that
        reaches one of `targets`: {target: [field rva]}."""
        import numpy as np
        want = np.array(sorted(targets), dtype=np.int64)
        out = collections.defaultdict(list)
        for va, blob in self.code:
            a = np.frombuffer(blob, dtype=np.uint8)
            n = len(a) - 4
            disp = (a[:n].astype(np.int64) | a[1:n + 1].astype(np.int64) << 8 | a[2:n + 2].astype(np.int64) << 16 |
                    a[3:n + 3].astype(np.int64) << 24)
            disp = np.where(disp >= 2 ** 31, disp - 2 ** 32, disp)
            t = va + np.arange(n, dtype=np.int64) + 4 + disp
            for i in np.nonzero(np.isin(t, want))[0]:
                out[int(t[i])].append(va + int(i))
        return out

    def strings_with(self, hashes):
        """{fnv64: [rva]} of the NUL-terminated strings in the data sections hashing to one of `hashes`."""
        out = collections.defaultdict(list)
        for s in self.sections:
            if s['code']:
                continue
            blob = self.data[s['raw']:s['raw'] + s['raw_size']]
            start = 0
            while start < len(blob):
                end = blob.find(bytes(1), start)
                if end < 0:
                    break
                if end - start >= 4:
                    h = fnv64(blob[start:end + 1]) if end - start < 256 else None
                    if h in hashes:
                        out[h].append(s['va'] + start)
                start = end + 1
        return out


# ----------------------------------------------------------------------------------------------------------------------
# Fields and their proofs


def disassembler():
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    cs.detail = True
    return cs


def decode(exe, rva, size):
    return list(disassembler().disasm(exe.read(rva, size), rva))


def regname(ins, r):
    return FULL.get(ins.reg_name(r)) if r else None


def written(ins):
    try:
        _, w = ins.regs_access()
    except capstone.CsError:
        return set()
    return {FULL[ins.reg_name(r)] for r in w if ins.reg_name(r) in FULL}


def is_branch(ins):
    return ins.mnemonic.startswith('j') or ins.group(capstone.CS_GRP_RET)


def source_string(exe, rva):
    s = exe.read(rva, 260).split(bytes(1))[0]
    return s if SOURCE_PATH.match(s or b'') else None


class Flow:
    """A forward must-dataflow over one routine's own control flow. Facts per register and per stack slot ([rsp+d],
    [rbp+d]): 'arr' (gs:[0x58]), 'blk' ([arr]: the module's TLS block), ('imm', k) (instruction k's immediate),
    ('file', X) (a RIP pointer to X, a source path), ('stk', base, d) (the address of a stack slot). Joins keep the
    facts every predecessor agrees on; an instruction no known branch reaches starts with none. Stack slots are dropped
    by any call, by a write through another base (it may alias them) and when their base register changes.
    Results: `tls` (instruction index -> 'imm' or 'disp') and `calls` ((index, callee, {position: fact}) per direct
    call: rcx, rdx, r8, r9, the stack arguments [rsp+0x20...] and the fields of a stack structure passed by address)."""

    def __init__(self, exe, ins_list, begin, end):
        self.exe, self.ins, self.begin, self.end = exe, ins_list, begin, end
        index_of = {i.address: k for k, i in enumerate(ins_list)}
        self.succ = []
        for k, i in enumerate(ins_list):
            out = []
            if not (i.mnemonic in ('jmp', 'int3') or i.group(capstone.CS_GRP_RET)) and k + 1 < len(ins_list):
                out.append(k + 1)
            if is_branch(i) and i.operands and i.operands[0].type == x86.X86_OP_IMM and i.operands[0].imm in index_of:
                out.append(index_of[i.operands[0].imm])
            self.succ.append(out)
        preds = collections.Counter(s for ss in self.succ for s in ss)
        state = [None] * len(ins_list)
        work = []
        for k in range(len(ins_list)):
            if k == 0 or not preds[k]:
                state[k] = {}
                work.append(k)
        while work:
            k = work.pop()
            out = self._transfer(k, state[k], None)
            for s in self.succ[k]:
                if state[s] is None:
                    state[s] = out
                    work.append(s)
                else:
                    merged = {r: t for r, t in state[s].items() if out.get(r) == t}
                    if merged != state[s]:
                        state[s] = merged
                        work.append(s)
        self.tls, self.calls = {}, []
        for k in range(len(ins_list)):                 # uses are recorded once, from the fixed point
            if state[k] is not None:
                self._transfer(k, state[k], self)

    @staticmethod
    def _slot(ins, op):
        b = regname(ins, op.mem.base)
        return (b, op.mem.disp) if b in FRAME and not op.mem.index and not op.mem.segment else None

    def _transfer(self, k, st, record):
        i = self.ins[k]
        st = dict(st)
        ops = i.operands
        tag = st.get
        for op in ops:
            if op.type != x86.X86_OP_MEM or op.mem.segment:
                continue
            b, x = regname(i, op.mem.base), regname(i, op.mem.index)
            if b and x and op.mem.scale == 1 and op.mem.disp == 0:
                for t1, t2 in ((tag(b), tag(x)), (tag(x), tag(b))):
                    if t1 == 'blk' and isinstance(t2, tuple) and t2[0] == 'imm' and record:
                        record.tls[t2[1]] = 'imm'
            elif b and not x and tag(b) == 'blk' and op.mem.disp > 0 and record:
                record.tls[k] = 'disp'
        if i.mnemonic == 'add' and len(ops) == 2 and ops[0].type == x86.X86_OP_REG:
            d = regname(i, ops[0].reg)
            if ops[1].type == x86.X86_OP_REG:
                pair = (tag(d), tag(regname(i, ops[1].reg)))
            elif ops[1].type == x86.X86_OP_MEM and not ops[1].mem.segment and not ops[1].mem.index and \
                    ops[1].mem.disp == 0 and tag(regname(i, ops[1].mem.base)) == 'arr':
                pair = (tag(d), 'blk')
            else:
                pair = (None, None)
            for t1, t2 in (pair, pair[::-1]):
                if t1 == 'blk' and isinstance(t2, tuple) and t2[0] == 'imm' and record:
                    record.tls[t2[1]] = 'imm'
        if i.mnemonic == 'call' and record and ops and ops[0].type == x86.X86_OP_IMM:
            args = {r: tag(r) for r in ARG_REGS if tag(r) is not None}
            for key, t in st.items():
                if isinstance(key, tuple) and key[0] == 'rsp' and key[1] >= 0x20:
                    args[f'[rsp+{key[1]:#x}]'] = t
            for r in ARG_REGS:
                t = tag(r)
                if isinstance(t, tuple) and t[0] == 'stk':
                    for key, ft in st.items():
                        if isinstance(key, tuple) and key[0] == t[1] and 0 <= key[1] - t[2] < 0x40:
                            args[f'{r}->{key[1] - t[2]:#x}'] = ft
            record.calls.append((k, ops[0].imm, args))
        new = []
        if i.mnemonic == 'mov' and len(ops) == 2:
            dst, src = ops
            if dst.type == x86.X86_OP_REG:
                d = regname(i, dst.reg)
                if src.type == x86.X86_OP_MEM and src.mem.segment and i.reg_name(src.mem.segment) == 'gs' and \
                        src.mem.disp == 0x58 and not src.mem.base and not src.mem.index and src.size == 8:
                    new.append((d, 'arr'))
                elif src.type == x86.X86_OP_MEM and not src.mem.segment and tag(regname(i, src.mem.base)) == 'arr' and \
                        not src.mem.index and src.mem.disp == 0 and src.size == 8:
                    new.append((d, 'blk'))
                elif src.type == x86.X86_OP_IMM and i.imm_size == 4 and 0 <= src.imm < 2 ** 31:
                    new.append((d, ('imm', k)))
                elif src.type == x86.X86_OP_REG and tag(regname(i, src.reg)) is not None and (
                        (dst.size == 8 and src.size == 8) or
                        (dst.size == 4 and src.size == 4 and tag(regname(i, src.reg))[0] == 'imm')):   # zero-extends
                    new.append((d, tag(regname(i, src.reg))))
                elif src.type == x86.X86_OP_MEM and self._slot(i, src) in st and src.size == 8:
                    new.append((d, st[self._slot(i, src)]))
            elif dst.type == x86.X86_OP_MEM and self._slot(i, dst):
                key = self._slot(i, dst)
                if src.type == x86.X86_OP_IMM and i.imm_size == 4 and dst.size == 4 and 0 <= src.imm < 2 ** 31:
                    new.append((key, ('imm', k)))
                elif src.type == x86.X86_OP_REG and dst.size == 8 and tag(regname(i, src.reg)) is not None:
                    new.append((key, tag(regname(i, src.reg))))
        if i.mnemonic == 'lea' and len(ops) == 2 and ops[0].type == x86.X86_OP_REG:
            d, m = regname(i, ops[0].reg), ops[1]
            if 'rip' in i.op_str:
                if source_string(self.exe, i.address + i.size + m.mem.disp):
                    new.append((d, ('file', i.address + i.size + m.mem.disp)))
            elif self._slot(i, m):
                new.append((d, ('stk',) + self._slot(i, m)))
        for r in written(i):
            st.pop(r, None)
            if r in FRAME:
                for s in [s for s in st if isinstance(s, tuple) and s[0] == r]:
                    st.pop(s)
        for op in ops:
            if op.type == x86.X86_OP_MEM and op.access & capstone.CS_AC_WRITE:
                key = self._slot(i, op)
                for s in [s for s in st if isinstance(s, tuple) and s[0] in FRAME and
                          (key is None or (s[0] == key[0] and abs(s[1] - key[1]) < 8))]:
                    st.pop(s)
        if i.mnemonic == 'call':
            for r in VOLATILE:
                st.pop(r, None)
            for s in [s for s in st if isinstance(s, tuple) and s[0] in FRAME]:
                st.pop(s)
        for key, t in new:
            st[key] = t
        return st

    def tls_fields(self):
        """[(offset from the routine, width, value)] of the proven TLS slot offsets."""
        out = []
        for k, how in sorted(self.tls.items()):
            i = self.ins[k]
            if how == 'imm':
                out.append((i.address - self.begin + i.imm_offset, 4, i.operands[-1].imm))
            else:
                m = next(op for op in i.operands if op.type == x86.X86_OP_MEM)
                out.append((i.address - self.begin + i.disp_offset, 4, m.mem.disp))
        return out


def convention(exe, callee, cache):
    """((file position, line position), why) of a diagnostics callee, proven over every call site in the build, or
    (None, why). Cached in `cache` by callee."""
    if callee in cache:
        return cache[callee]
    sites = [f - 1 for f in exe.branch_sites({callee}).get(callee, []) if exe.read(f - 1, 1) == b'\xe8']
    flows, events = {}, []
    for site in sites:
        h = exe.holder(site)
        if h is None:
            cache[callee] = (None, f'site {site:#x} outside every unwind range')
            return cache[callee]
        if h[0] not in flows:
            flows[h[0]] = Flow(exe, decode(exe, h[0], h[1] - h[0]), h[0], h[1])
        f = flows[h[0]]
        ev = next((args for k, _, args in f.calls if f.ins[k].address == site), None)
        if ev is None:
            cache[callee] = (None, f'site {site:#x} does not decode as a call')
            return cache[callee]
        events.append((h[0], ev))
    if len(events) < 20:
        cache[callee] = (None, f'{len(events)} call sites, fewer than 20')
        return cache[callee]
    positions = {p for _, ev in events for p in ev}
    share = lambda p, kind: sum(1 for _, ev in events if isinstance(ev.get(p), tuple) and ev[p][0] == kind) / len(events)
    files = [p for p in positions if share(p, 'file') >= 0.9]
    value = lambda b, ev, p: flows[b].ins[ev[p][1]].operands[-1].imm
    imms = [p for p in positions if p not in files and share(p, 'imm') >= 0.9]
    imms = [p for p in imms if len({value(b, ev, p) for b, ev in events
                                    if isinstance(ev.get(p), tuple) and ev[p][0] == 'imm'}) > 1]
    if len(files) != 1:
        cache[callee] = (None, f'{len(events)} sites, source path positions {sorted(files)}')
    elif len(imms) == 1:
        cache[callee] = ((files[0], imms[0]), f'{len(events)} sites; the one differing immediate')
    else:
        shares = {}
        for p in imms:
            pairs = [(ev[files[0]][1], value(b, ev, p)) for b, ev in events
                     if isinstance(ev.get(p), tuple) and ev[p][0] == 'imm' and isinstance(ev.get(files[0]), tuple)]
            count = collections.Counter(pairs)
            shares[p] = sum(1 for pair in pairs if count[pair] == 1) / len(events)
        line = [p for p, s in shares.items() if s >= 0.75]
        text = ', '.join(f'{p} {s:.0%}' for p, s in sorted(shares.items()))
        if len(line) == 1 and all(s < 0.25 for p, s in shares.items() if p != line[0]):
            cache[callee] = ((files[0], line[0]), f'{len(events)} sites; unique (file, value) shares {text}')
        else:
            cache[callee] = (None, f'{len(events)} sites; no single line position (shares {text})')
    return cache[callee]


@dataclass(frozen=True)
class Field:
    offset: int        # from the routine's start
    width: int         # bytes: 1, 4 or 8
    kind: str          # rip, branch, imagerel, abs, tls, line
    end: int           # rip and branch: the instruction's end from the routine's start (target = start + end + value)
    value: int         # the source build's: the target rva (rip, branch, imagerel, abs) or the immediate (tls, line)


def fields(exe, rva, size, conventions):
    """Every field of the routine that may differ in an unchanged routine of another build, in offset order. A
    position two kinds claim keeps the first in the order relocation, abs, tls, line."""
    md = disassembler()
    md.skipdata = True
    found = []
    for ins in md.disasm(exe.read(rva, size), rva):
        if ins.id == 0:
            continue
        at, end = ins.address - rva, ins.address - rva + ins.size
        # A target outside the image is no reference: bytes of data inside the range (a switch table) decoded as an
        # instruction. They stay compared as they are.
        if 'rip' in ins.op_str and ins.disp_offset:
            disp = struct.unpack_from('<i', ins.bytes, ins.disp_offset)[0]
            if 0 <= ins.address + ins.size + disp < exe.image.image_size:
                found.append(Field(at + ins.disp_offset, 4, 'rip', end, ins.address + ins.size + disp))
        elif ins.disp_size == 4:
            disp = struct.unpack_from('<i', ins.bytes, ins.disp_offset)[0]
            if 0x100000 <= disp < exe.image.image_size:
                found.append(Field(at + ins.disp_offset, 4, 'imagerel', 0, disp))
        if ins.imm_size and (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)):
            ops = ins.operands
            if (ops and ops[0].type == x86.X86_OP_IMM and not rva <= ops[0].imm < rva + size
                    and 0 <= ops[0].imm < exe.image.image_size):
                found.append(Field(at + ins.imm_offset, ins.imm_size, 'branch', end, ops[0].imm))
    for slot in range(rva, rva + size):
        if slot in exe.ptr and slot + 8 <= rva + size:
            found.append(Field(slot - rva, 8, 'abs', 0, exe.ptr[slot]))
    flow = Flow(exe, decode(exe, rva, size), rva, rva + size)
    found += [Field(off, w, 'tls', 0, v) for off, w, v in flow.tls_fields()]
    for k, callee, args in flow.calls:
        if not {'file', 'imm'} <= {t[0] for t in args.values() if isinstance(t, tuple)}:
            continue
        conv = convention(exe, callee, conventions)[0]
        if conv:
            t, f = args.get(conv[1]), args.get(conv[0])
            if isinstance(t, tuple) and t[0] == 'imm' and isinstance(f, tuple) and f[0] == 'file':
                i = flow.ins[t[1]]
                found.append(Field(i.address - rva + i.imm_offset, 4, 'line', 0, i.operands[-1].imm))
    taken, out = set(), []
    for f in found:                                  # in the order found: relocations, abs, tls, line
        if not any(p in taken for p in range(f.offset, f.offset + f.width)):
            taken.update(range(f.offset, f.offset + f.width))
            out.append(f)
    return sorted(out, key=lambda f: f.offset)


def masked(data: bytes, fields_) -> bytes:
    code = bytearray(data)
    for f in fields_:
        code[f.offset:f.offset + f.width] = bytes(f.width)
    return bytes(code)


@dataclass
class Fingerprint:
    rva: int
    size: int
    first_len: int                 # the unwind range that starts at rva (0: leaf code without one)
    prefix: int                    # fnv64 of the first min(PREFIX, size) masked bytes
    full: int                      # fnv64 of all masked bytes
    sha: str                       # SHA-256 of all masked bytes, 32 hex digits: the confirmation
    fields: list = dc_field(default_factory=list)
    strings: dict = dc_field(default_factory=dict)   # field index -> fnv64 of the string that field references
    copies: list = dc_field(default_factory=list)    # other plan fingerprints with the same shape in the source
    copy_count: int = 1                              # source ranges with this shape, this one included
    slots: list = dc_field(default_factory=list)     # (table index, slot index) of the source tables holding it
    blocks: list = dc_field(default_factory=list)    # fnv32 of each BLOCK bytes of the masked body

    def references(self):
        return [(k, f) for k, f in enumerate(self.fields) if f.kind in TARGETS]

    def to_json(self):
        return dict(rva=hex(self.rva), size=self.size, first_len=self.first_len, prefix=f'{self.prefix:016x}',
                    full=f'{self.full:016x}', sha=self.sha,
                    fields=pack_fields(self.fields),
                    strings={str(k): f'{v:016x}' for k, v in self.strings.items()}, copies=self.copies,
                    copy_count=self.copy_count, slots=self.slots, blocks=''.join(f'{b:08x}' for b in self.blocks))

    @staticmethod
    def from_json(d):
        return Fingerprint(int(d['rva'], 16), d['size'], d['first_len'], int(d['prefix'], 16), int(d['full'], 16),
                           d['sha'], unpack_fields(d['fields']),
                           {int(k): int(v, 16) for k, v in d['strings'].items()}, d['copies'], d['copy_count'],
                           [tuple(x) for x in d['slots']],
                           [int(d['blocks'][k:k + 8], 16) for k in range(0, len(d.get('blocks', '')), 8)])


LETTER = dict(rip='r', branch='b', imagerel='i', abs='a', tls='t', line='l')
KIND_OF = {v: k for k, v in LETTER.items()}


def pack_fields(fields_):
    """The fields as one string: per field "offset width kind end value" (hex, kind one letter), ';' between fields."""
    return ';'.join(f'{f.offset:x} {f.width} {LETTER[f.kind]} {f.end:x} {f.value:x}' for f in fields_)


def unpack_fields(text):
    out = []
    for item in filter(None, text.split(';')):
        o, w, k, e, v = item.split()
        out.append(Field(int(o, 16), int(w), KIND_OF[k], int(e, 16), int(v, 16)))
    return out


def fingerprint(exe, rva, size, conventions):
    fs = fields(exe, rva, size, conventions)
    body = masked(exe.read(rva, size), fs)
    first_len = exe.range_end[rva] - rva if rva in exe.range_end else 0
    fp = Fingerprint(rva, size, first_len, fnv64(body[:PREFIX]), fnv64(body), hashlib.sha256(body).hexdigest()[:32], fs,
                     blocks=block_hashes(body))
    for k, f in fp.references():
        h = exe.string_hash(f.value)
        if h is not None:
            fp.strings[k] = h
    return fp


def block_hashes(body):
    """fnv32 (the low half of fnv64) of each BLOCK bytes of a masked body, the last block as long as what is left."""
    return [fnv64(body[k:k + BLOCK]) & 0xffffffff for k in range(0, len(body), BLOCK)]


def first_difference(exe, fp, start):
    """The offset of the first BLOCK of the fingerprint's masked bytes that differs at `start` (its fields masked where
    the reviewed build had them), or None when every block hashes the same."""
    data = exe.read(start, fp.size)
    if len(data) < fp.size:
        return len(data) // BLOCK * BLOCK
    for k, h in enumerate(block_hashes(masked(data, fp.fields))):
        if k < len(fp.blocks) and h != fp.blocks[k]:
            return k * BLOCK
    return None


def body_matches(exe, fp, start):
    """True when the bytes at `start` in `exe` equal the fingerprint's with its fields zeroed."""
    data = exe.read(start, fp.size)
    if len(data) != fp.size:
        return False
    return hashlib.sha256(masked(data, fp.fields)).hexdigest()[:32] == fp.sha


def field_value(exe, start, f: Field):
    """What field `f` of the routine at `start` holds in `exe`: the target rva of a relative, image-relative or
    absolute field, the immediate of a normalised one."""
    raw = exe.read(start + f.offset, f.width)
    if len(raw) != f.width:
        return None
    if f.kind == 'abs':
        return int.from_bytes(raw, 'little') - exe.base
    value = int.from_bytes(raw, 'little', signed=f.kind in RELATIVE)
    return start + f.end + value if f.kind in RELATIVE else value


# ----------------------------------------------------------------------------------------------------------------------
# What the stable set needs


def _walk(node, path, addresses, routines):
    if isinstance(node, dict):
        if {'rva', 'size', 'sha256'} <= node.keys() and isinstance(node['size'], int):
            routines[int(node['rva'], 16)] = node['size']
        for k, v in node.items():
            if k in SKIP_KEYS:
                continue
            if isinstance(v, str) and HEX.fullmatch(v) and k != 'offset' and not k.endswith('mask') and int(v, 16) >= FLOOR:
                if not (k == 'target' and 'externals[' in path):
                    addresses.append((f'{path}.{k}', int(v, 16)))
            elif isinstance(v, (dict, list)):
                _walk(v, f'{path}.{k}', addresses, routines)
    elif isinstance(node, list):
        for i, v in enumerate(node):
            if isinstance(v, str) and HEX.fullmatch(v) and int(v, 16) >= FLOOR:
                addresses.append((f'{path}[{i}]', int(v, 16)))
            else:
                _walk(v, f'{path}[{i}]', addresses, routines)


def _evidence(node, out):
    if isinstance(node, dict):
        for k, v in node.items():
            if k == 'evidence':
                stack = [v]
                while stack:
                    x = stack.pop()
                    if isinstance(x, str) and HEX.fullmatch(x) and int(x, 16) >= FLOOR:
                        out.add(int(x, 16))
                    elif isinstance(x, dict):
                        stack.extend(x.values())
                    elif isinstance(x, list):
                        stack.extend(x)
            elif isinstance(v, (dict, list)):
                _evidence(v, out)
    elif isinstance(node, list):
        for v in node:
            _evidence(v, out)


def routine_names(manifest):
    """{rva: the manifest path of the first record naming that routine}, e.g. routines.economic_container_pass."""
    names = {}

    def walk(node, path):
        if isinstance(node, dict):
            if {'rva', 'size', 'sha256'} <= node.keys() and isinstance(node['size'], int):
                names.setdefault(int(node['rva'], 16), path)
            for k, v in node.items():
                if k not in SKIP_KEYS and isinstance(v, (dict, list)):
                    walk(v, f'{path}.{k}' if path else k)
        elif isinstance(node, list):
            for i, v in enumerate(node):
                walk(v, f'{path}[{i}]')
    walk(manifest, '')
    return names


def needs(build):
    """Per row (each stable feature, and the build guard): the reviewed routines its sections name {rva: size} and the
    addresses its generated adapter holds [(manifest path, rva)]; and the addresses its review tools proved their
    chains with (anchors only)."""
    import generate_build_adapters as gba
    import port_new_build
    manifest = json.loads((ROOT / f'research/builds/{build}/manifest.json').read_text(encoding='utf-8'))
    adapter = (ROOT / f'src/adapters/{build}/adapter.generated.hpp').read_text(encoding='utf-8')
    emitted = {int(t, 16) for t in re.findall(r'0x[0-9a-fA-F]+', adapter)}
    rows, proofs = {}, set()
    for name in list(manifest['stable']['features']) + [GUARD]:
        sections = [] if name == GUARD else ([name] if name in manifest else []) + port_new_build.FEATURE_SECTIONS.get(name, [])
        addresses, routines = [], {}
        for s in dict.fromkeys(sections):
            if s == 'routines':
                for r in gba.NEEDS.get(name, []):
                    _walk(manifest['routines'][r], f'routines.{r}', addresses, routines)
            elif s in manifest:
                _walk(manifest[s], s, addresses, routines)
                _evidence(manifest[s], proofs)
        if name == GUARD:
            _walk(manifest['routines'][GUARD], f'routines.{GUARD}', addresses, routines)
        rows[name] = (routines, [(p, v) for p, v in addresses if v in emitted])
    # What the stable adapter holds only because of a feature (the generator asked with and without its bit): its
    # addresses, under the first manifest path naming each, and the routines whose records they start.
    every, records = [], {}
    _walk(manifest, '', every, records)
    first_path = {}
    for p, v in every:
        first_path.setdefault(v, p.lstrip('.'))
    for name, own in own_values(manifest, gba).items():
        routines, addresses = rows[name]
        have = {v for _, v in addresses}
        for v in sorted(own):
            if v in first_path and v not in have:
                addresses.append((first_path[v], v))
                if v in records:
                    routines.setdefault(v, records[v])
    return manifest, rows, proofs


def own_values(manifest, gba):
    """{stable feature: the hex values the stable adapter holds only when that feature is in it}. A feature another
    stable feature needs (the generator refuses the set without it) has none of its own here."""
    import copy as _copy
    stable = list(manifest['stable']['features'])

    def values(names):
        m = _copy.deepcopy(manifest)
        m['stable'] = dict(m['stable'], features=names)
        mask = 0
        for n in names:
            mask |= gba.FEATURES[n]
        _, text = gba.adapter_header(m, mask)
        return {int(t, 16) for t in re.findall(r'0x[0-9a-fA-F]+', text)}
    everything = values(stable)
    out = {}
    for name in stable:
        try:
            out[name] = everything - values([n for n in stable if n != name])
        except SystemExit:
            out[name] = set()
    return out


# ----------------------------------------------------------------------------------------------------------------------
# The plan


@dataclass
class Plan:
    build: str
    exe_sha256: str
    fingerprints: list
    tables: list                    # [{'start': rva, 'slots': [rva...], 'rtti': fnv64 or None}]
    rows: dict                      # name -> {'routines': [fingerprint index], 'addresses': [[path, rva]]}
    conventions: dict = dc_field(default_factory=dict)

    def to_json(self):
        return dict(build=self.build, exe_sha256=self.exe_sha256,
                    fingerprints=[f.to_json() for f in self.fingerprints],
                    tables=[dict(start=hex(t['start']), slots=[hex(s) for s in t['slots']],
                                 rtti=None if t['rtti'] is None else f"{t['rtti']:016x}") for t in self.tables],
                    rows={k: dict(routines=v['routines'], addresses=[[p, hex(a)] for p, a in v['addresses']])
                          for k, v in self.rows.items()},
                    conventions={hex(k): dict(convention=v[0], why=v[1]) for k, v in sorted(self.conventions.items())})

    @staticmethod
    def from_json(d):
        return Plan(d['build'], d['exe_sha256'], [Fingerprint.from_json(f) for f in d['fingerprints']],
                    [dict(start=int(t['start'], 16), slots=[int(s, 16) for s in t['slots']],
                          rtti=None if t['rtti'] is None else int(t['rtti'], 16)) for t in d['tables']],
                    {k: dict(routines=v['routines'], addresses=[(p, int(a, 16)) for p, a in v['addresses']])
                     for k, v in d['rows'].items()})


def _tables_of(exe, rva, starts):
    """(start, slot index, slots) of each source table holding `rva`: the table runs from the code-referenced slot at
    or before the slot to the next start or RTTI locator."""
    out = []
    for slot in exe.slots_of.get(rva, [])[:2]:
        start, k = None, 0
        while k < 512 and slot - 8 * k in exe.ptr:
            if slot - 8 * k in starts:
                start = slot - 8 * k
                break
            k += 1
        if start is None:
            continue
        slots, k = [], 0
        while k < 512 and start + 8 * k in exe.ptr:
            if k and (start + 8 * k in starts or exe.is_locator_slot(start + 8 * k)):
                break
            slots.append(start + 8 * k)
            k += 1
        out.append((start, (slot - start) // 8, slots))
    return out


def build_plan(build, exe, conventions, rounds=8, log=print):
    """The plan for the reviewed `build` from its own executable: the routines every row needs, anchors for every
    needed address no routine holds, the review tools' proof chains, and, round by round, the anchors that tell
    identical copies apart (their callers, their tables, their callees), until every row resolves on the source itself
    or nothing more can be added."""
    manifest, rows, proofs = needs(build)
    wanted = {}
    for routines, _ in rows.values():
        wanted.update(routines)
    covered = lambda v: any(r <= v < r + s for r, s in wanted.items())
    data = []
    for v in sorted({v for _, adds in rows.values() for _, v in adds} | proofs):
        if covered(v):
            continue
        h = exe.holder(v)
        if h:
            wanted.setdefault(h[0], h[1] - h[0])
        elif exe.is_code(v):
            for i in disassembler().disasm(exe.read(v, 64), v):
                if i.mnemonic in ('jmp', 'ret'):
                    wanted.setdefault(v, i.address + i.size - v)
                    break
        else:
            data.append(v)
    # A datum (a global, a vtable, a string): the routines that reference it carry it into the map.
    sites = exe.rip_fields_to(set(data)) if data else {}
    for v in data:
        for f in sites.get(v, [])[:3]:
            h = exe.holder(f)
            if h:
                wanted.setdefault(h[0], h[1] - h[0])
    plan = None
    for r in range(rounds + 1):
        plan = _assemble(build, exe, manifest, rows, wanted, conventions)
        result = locate(plan, exe)
        log(f'plan round {r}: {len(plan.fingerprints)} fingerprints; {result.summary()}')
        if not result.failed or r == rounds:
            break
        before = len(wanted)
        rva_of = {i: fp.rva for i, fp in enumerate(plan.fingerprints)}
        pending = [rva_of[i] for i in result.pending]
        # Who references a pending routine (callers, and the code loading its table), its table's siblings, and what
        # it references (callees and holders: identical template copies differ in a template-specific callee).
        sites = exe.rip_fields_to(set(pending)) if pending else {}
        calls = exe.branch_sites(set(pending)) if pending else {}
        starts = _starts(exe, plan)
        for rva in pending:
            for f in (calls.get(rva, []) + sites.get(rva, []))[:3]:
                h = exe.holder(f)
                if h:
                    wanted.setdefault(h[0], h[1] - h[0])
            for start, _, slots in _tables_of(exe, rva, starts):
                for s in slots:
                    v = exe.ptr[s]
                    if v in exe.range_end:
                        wanted.setdefault(v, exe.range_end[v] - v)
                for f in exe.rip_fields_to({start}).get(start, [])[:2]:
                    h = exe.holder(f)
                    if h:
                        wanted.setdefault(h[0], h[1] - h[0])
            fp = plan.fingerprints[next(i for i, x in rva_of.items() if x == rva)]
            for _, f in fp.references():
                if f.value in exe.range_end:
                    wanted.setdefault(f.value, exe.range_end[f.value] - f.value)
                else:
                    h = exe.holder(f.value)
                    if h:
                        wanted.setdefault(h[0], h[1] - h[0])
        if len(wanted) == before:
            break
    return plan


def _starts(exe, plan):
    """Code-referenced pointer slots: the slots a RIP-relative lea or mov reaches, and vtables by RTTI."""
    return exe.rip_referenced(set(exe.ptr)) | set(exe.vtables().values())


def _assemble(build, exe, manifest, rows, wanted, conventions):
    fps = [fingerprint(exe, rva, size, conventions) for rva, size in sorted(wanted.items())]
    index = {fp.rva: i for i, fp in enumerate(fps)}
    shapes = collections.defaultdict(list)
    for i, fp in enumerate(fps):
        shapes[(fp.first_len, fp.size, fp.sha)].append(i)
    # Copies: how many source ranges of the same unwind length hash the same (all of them, not only the plan's).
    for key, members in shapes.items():
        first_len, size, sha = key
        count = 0
        if first_len:
            for c in exe.by_len[first_len]:
                if body_matches(exe, fps[members[0]], c):
                    count += 1
        for i in members:
            fps[i].copies = [j for j in members if j != i]
            fps[i].copy_count = max(count, len(members))
    starts = _starts(exe, None)
    tables, table_index = [], {}
    rtti = {v: k for k, v in exe.vtables().items()}
    for i, fp in enumerate(fps):
        for start, k, slots in _tables_of(exe, fp.rva, starts):
            if start not in table_index:
                table_index[start] = len(tables)
                tables.append(dict(start=start, slots=[exe.ptr[s] for s in slots], rtti=rtti.get(start)))
            fp.slots.append((table_index[start], k))
    # A needed address that is a vtable: its table, paired by RTTI class.
    for _, addresses in rows.values():
        for _, v in addresses:
            if v in rtti and v not in table_index:
                table_index[v] = len(tables)
                slots, k = [], 0
                while k < 512 and v + 8 * k in exe.ptr and not (k and (v + 8 * k in starts or exe.is_locator_slot(v + 8 * k))):
                    slots.append(exe.ptr[v + 8 * k])
                    k += 1
                tables.append(dict(start=v, slots=slots, rtti=rtti[v]))
    plan_rows = {name: dict(routines=sorted(index[r] for r in routines), addresses=addresses)
                 for name, (routines, addresses) in rows.items()}
    return Plan(build, exe.sha256, fps, tables, plan_rows, conventions)


# ----------------------------------------------------------------------------------------------------------------------
# The reference matcher


@dataclass
class Result:
    located: dict                   # fingerprint index -> new start
    how: dict                       # fingerprint index -> rule name
    pending: list
    mapping: dict                   # old -> new (starts, field targets, tables)
    unusable: set                   # fingerprint indices behind a clash
    bad_targets: set                # old addresses whose new address is not unique
    tls: dict                       # old TLS offset -> new
    normalised: dict                # fingerprint index -> [(kind, old, new)] of normalised fields that changed
    rows: dict                      # name -> (ok, how, reason, first failing routine index or None)
    differs: dict                   # name -> offset of the first differing block of that routine where it should be
    resolved: dict                  # name -> [(path, old, new)]
    clashes: list

    @property
    def failed(self):
        return [n for n, (ok, *_rest) in self.rows.items() if not ok]

    def summary(self):
        ok = sum(1 for r in self.rows.values() if r[0])
        return (f'{len(self.located)} located, {len(self.pending)} pending, {len(self.clashes)} clashes; '
                f'{ok} of {len(self.rows)} rows resolve')


def locate(plan: Plan, exe: Exe, max_rounds=12) -> Result:
    fps = plan.fingerprints
    located, how = {}, {}
    candidates = {}
    for i, fp in enumerate(fps):
        if fp.first_len:
            candidates[i] = [c for c in exe.by_len.get(fp.first_len, []) if body_matches(exe, fp, c)]
        else:
            candidates[i] = None

    def refs_at(fp, start):
        return [field_value(exe, start, f) for _, f in fp.references()]

    def agrees(i, start, known):
        fp = fps[i]
        for (k, f), new in zip(fp.references(), refs_at(fp, start)):
            if new is None:
                return False
            m = known.get(f.value)
            if m is not None and m != new:
                return False
            want = fp.strings.get(k)
            if want is not None and exe.string_hash(new) != want:
                return False
        return True

    def verify(i, start):
        fp = fps[i]
        if fp.first_len and exe.range_end.get(start) != start + fp.first_len:
            return False
        return body_matches(exe, fp, start)

    def accept(i, start, rule):
        located[i] = start
        how[i] = rule

    vt_new = exe.vtables()
    index_of = {fp.rva: i for i, fp in enumerate(fps)}
    table_starts_new = None

    def build_map_():
        known = {}
        for t in plan.tables:
            if t['rtti'] is not None and t['rtti'] in vt_new:
                known.setdefault(t['start'], vt_new[t['rtti']])
        for i, start in located.items():
            known.setdefault(fps[i].rva, start)
        for i, start in located.items():
            for (_, f), new in zip(fps[i].references(), refs_at(fps[i], start)):
                if new is not None:
                    known.setdefault(f.value, new)
        # Tables: a mapped table's slots pair in order while both are pointers (up to the source table's length).
        for t in plan.tables:
            new = known.get(t['start'])
            if new is None:
                continue
            for k, old_value in enumerate(t['slots']):
                v = exe.ptr.get(new + 8 * k)
                if v is None or (k and exe.is_locator_slot(new + 8 * k)):
                    break
                known.setdefault(t['start'] + 8 * k, new + 8 * k)
                known.setdefault(old_value, v)
        # A located routine in one slot in both fixes its table's start, when that start is code-referenced in the
        # target too with no start between.
        for i, start in located.items():
            for ti, k in fps[i].slots:
                t = plan.tables[ti]
                if sum(1 for s in t['slots'] if s == fps[i].rva) != 1:
                    continue
                places = exe.slots_of.get(start, [])
                if len(places) != 1:
                    continue
                new_start = places[0] - 8 * k
                if new_start in referenced_starts(new_start, places[0]):
                    known.setdefault(t['start'], new_start)
        return known

    start_cache = {}

    def referenced_starts(new_start, slot):
        """{new_start} when new_start is code-referenced in the target and no slot after it up to `slot` is."""
        key = (new_start, slot)
        if key not in start_cache:
            span = set(range(new_start, slot + 1, 8))
            hit = exe.rip_referenced(span) | (span & set(vt_new.values()))
            start_cache[key] = {new_start} if hit == {new_start} else set()
        return start_cache[key]

    known = {}
    for _ in range(max_rounds):
        progress = False
        # 1. unique match.
        for i, cands in candidates.items():
            if i not in located and cands is not None and len(cands) == 1 and agrees(i, cands[0], known):
                accept(i, cands[0], 'unique')
                progress = True
        while True:
            known = build_map_()
            settled = []
            for i, fp in enumerate(fps):
                if i in located:
                    continue
                cands = candidates[i]
                n, rule = known.get(fp.rva), 'map'
                if n is None and cands and len(cands) > 1:
                    agree = [c for c in cands if agrees(i, c, known) and any(f.value in known for _, f in fp.references())]
                    if len(agree) == 1:
                        n, rule = agree[0], 'consistent'
                if n is None and cands and fp.copy_count == len(cands) and fp.copies and \
                        all(j in located for j in fp.copies) and len(fp.copies) == fp.copy_count - 1:
                    claimed = {located[j] for j in fp.copies}
                    left = set(cands) - claimed
                    if len(claimed) == len(fp.copies) and len(left) == 1:
                        n, rule = left.pop(), 'elimination'
                if n is None:
                    for ti, k in fp.slots:
                        t = plan.tables[ti]
                        for sk, sib in enumerate(t['slots']):
                            j = index_of.get(sib)
                            places = exe.slots_of.get(located[j], []) if j in located else []
                            if len(places) == 1:
                                n, rule = exe.ptr.get(places[0] - 8 * sk + 8 * k), 'sibling'
                                break
                        if n is not None:
                            break
                if n is None or (cands is not None and n not in cands):
                    continue
                if verify(i, n) and agrees(i, n, known):
                    settled.append((i, n, rule))
            if not settled:
                break
            for i, n, rule in settled:
                accept(i, n, rule)
            progress = True
        # 6. reverse.
        wanted = collections.defaultdict(list)
        for i, fp in enumerate(fps):
            if i in located:
                continue
            for _, f in fp.references():
                if f.kind == 'branch' and f.width == 4 and f.value in known:
                    wanted[known[f.value]].append((i, f))
        if wanted:
            reach = exe.branch_sites(set(wanted))
            for n, users in wanted.items():
                for i, f in users:
                    if i in located:
                        continue
                    cands = {site - f.offset for site in reach.get(n, [])}
                    if candidates[i] is not None:
                        good = cands & set(candidates[i])
                    elif len(cands) <= REVERSE_LIMIT:
                        good = {c for c in cands if verify(i, c)}
                    else:
                        continue
                    good = {c for c in good if agrees(i, c, known)}
                    if len(good) == 1:
                        accept(i, good.pop(), 'reverse')
                        progress = True
        # 7. strings: leaf code referencing a string with a known hash.
        leaf = [(i, k) for i, fp in enumerate(fps) if i not in located and not fp.first_len for k in fp.strings]
        if leaf:
            places = exe.strings_with({fps[i].strings[k] for i, k in leaf})
            all_places = {r for v in places.values() for r in v}
            sites = exe.rip_lea_fields_to(all_places) if all_places else {}
            for i, k in leaf:
                if i in located:
                    continue
                f = fps[i].fields[k]
                if f.kind != 'rip':
                    continue
                cands = {field - f.offset for r in places.get(fps[i].strings[k], []) for field in sites.get(r, [])}
                good = [c for c in cands if verify(i, c) and agrees(i, c, known)]
                if len(good) == 1:
                    accept(i, good[0], 'string')
                    progress = True
        if not progress:
            break
    return _final(plan, exe, located, how, known, candidates)


def _final(plan, exe, located, how, known_tables, candidates):
    fps = plan.fingerprints
    mapping, by = {}, collections.defaultdict(set)
    clashes, bad_targets, unusable = [], set(), set()
    for i, start in located.items():
        mapping[fps[i].rva] = start
        by[fps[i].rva].add(i)
    for i, start in located.items():
        for (_, f), new in zip(fps[i].references(), [field_value(exe, start, f) for _, f in fps[i].references()]):
            by[f.value].add(i)
            if mapping.setdefault(f.value, new) != new:
                clashes.append(f'{f.value:#x} -> {mapping[f.value]:#x} and {new:#x}')
                bad_targets.add(f.value)
    for old, new in known_tables.items():         # table pairs and vtables: consistent with the code's, or a clash
        if mapping.setdefault(old, new) != new:
            clashes.append(f'table {old:#x} -> {mapping[old]:#x} and {new:#x}')
            bad_targets.add(old)
    inverse = collections.defaultdict(set)
    for old, new in mapping.items():
        inverse[new].add(old)
    for new, olds in inverse.items():
        if len(olds) > 1:
            clashes.append(f'{new:#x} <- {len(olds)} old addresses')
            bad_targets |= olds
    tls_new, tls_old, tls_by = {}, {}, collections.defaultdict(set)
    normalised = {}
    for i, start in located.items():
        changes = []
        for f in fps[i].fields:
            if f.kind not in ('tls', 'line'):
                continue
            new = field_value(exe, start, f)
            if new != f.value:
                changes.append((f.kind, f.value, new))
            if f.kind == 'tls':
                tls_by[('old', f.value)].add(i)
                tls_by[('new', new)].add(i)
                if tls_new.setdefault(f.value, new) != new:
                    clashes.append(f'TLS {f.value:#x} -> {tls_new[f.value]:#x} and {new:#x}')
                    unusable |= tls_by[('old', f.value)]
                if tls_old.setdefault(new, f.value) != f.value:
                    clashes.append(f'TLS {tls_old[new]:#x} and {f.value:#x} -> {new:#x}')
                    unusable |= tls_by[('new', new)]
        normalised[i] = changes
    for old in bad_targets:
        unusable |= by.get(old, set())
    unusable_rvas = {fps[i].rva for i in unusable}
    bad_targets |= unusable_rvas
    spans = sorted((fps[i].rva, fps[i].rva + fps[i].size, start) for i, start in located.items() if i not in unusable)
    starts = [s for s, _, _ in spans]

    def resolve(v):
        k = bisect.bisect_right(starts, v) - 1
        while k >= 0 and spans[k][0] <= v:
            if v < spans[k][1]:
                return spans[k][2] + (v - spans[k][0])
            k -= 1
        return None if v in bad_targets else mapping.get(v)

    rows, resolved, differs = {}, {}, {}
    for name, row in plan.rows.items():
        missing = [i for i in row['routines'] if i not in located or i in unusable]
        if missing:
            i = missing[0]
            cands = candidates.get(i)
            if i in unusable:
                why = 'references disagree'
            elif cands is None:
                why = 'no candidate (leaf code not reached)'
            elif not cands:
                why = 'bytes differ'
                # Where the map says the routine now is (a located caller's call, a table slot): its first changed block.
                where = mapping.get(fps[i].rva) if fps[i].rva not in bad_targets else None
                if where is not None:
                    differs[name] = first_difference(exe, fps[i], where)
            else:
                why = f'{len(cands)} candidates'
            rows[name] = (False, 'not_located', why, i)
            continue
        out, lost = [], None
        for path, v in row['addresses']:
            n = resolve(v)
            if n is None:
                lost = path
                break
            out.append((path, v, n))
        if lost:
            rows[name] = (False, 'not_located', f'{lost} unresolved', None)
            continue
        norm = any(normalised.get(i) for i in row['routines'])
        rows[name] = (True, 'self_located_normalised' if norm else 'self_located', '', None)
        resolved[name] = out
    pending = [i for i in range(len(fps)) if i not in located]
    return Result(located, how, pending, mapping, unusable, bad_targets, tls_new, normalised, rows, differs, resolved,
                  clashes)


# ----------------------------------------------------------------------------------------------------------------------
# Command line


def _resolver(plan, result):
    """resolve(old) as the result's final check left it (the spans of usable located routines, then the map)."""
    fps = plan.fingerprints
    spans = sorted((fps[i].rva, fps[i].rva + fps[i].size, s) for i, s in result.located.items() if i not in result.unusable)
    starts = [s for s, _, _ in spans]

    def resolve(v):
        k = bisect.bisect_right(starts, v) - 1
        while k >= 0 and spans[k][0] <= v:
            if v < spans[k][1]:
                return spans[k][2] + (v - spans[k][0])
            k -= 1
        return None if v in result.bad_targets else result.mapping.get(v)
    return resolve


def _truth_at(manifest, path):
    node = manifest
    for part in re.findall(r'[^.\[\]]+|\[\d+\]', path):
        try:
            node = node[int(part[1:-1])] if part.startswith('[') else node[part]
        except (KeyError, IndexError, TypeError):
            return None
    return int(node, 16) if isinstance(node, str) and HEX.fullmatch(node) else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    sub = ap.add_subparsers(dest='command', required=True)
    p = sub.add_parser('plan', help="write a reviewed build's plan from its own executable")
    p.add_argument('--build', required=True)
    p.add_argument('--exe', required=True)
    p.add_argument('--output')
    l = sub.add_parser('locate', help="match a build's plan against an executable")
    l.add_argument('--build', required=True)
    l.add_argument('--exe', required=True)
    l.add_argument('--truth', help='a reviewed build id of that executable: compare every resolved address')
    l.add_argument('--json', help="write the rows and every row address's resolution here (tests/test_self_locate.py)")
    f = sub.add_parser('fields', help="print one routine's fields")
    f.add_argument('--exe', required=True)
    f.add_argument('--rva', required=True)
    f.add_argument('--size', required=True, type=int)
    a = ap.parse_args()
    exe = Exe(a.exe)
    if a.command == 'fields':
        conventions = _load_conventions(exe)
        fp = fingerprint(exe, int(a.rva, 16), a.size, conventions)
        _save_conventions(exe, conventions)
        print(f'{fp.rva:#x}+{fp.size} (unwind range {fp.first_len}): sha {fp.sha}, prefix {fp.prefix:016x}')
        for k, x in enumerate(fp.fields):
            print(f'  +{x.offset:#06x} {x.kind:8s} width {x.width} value {x.value:#x}'
                  + (f'  string {fp.strings[k]:016x}' if k in fp.strings else ''))
        return 0
    if a.command == 'plan':
        conventions = _load_conventions(exe)
        plan = build_plan(a.build, exe, conventions)
        _save_conventions(exe, conventions)
        out = Path(a.output) if a.output else plan_path(a.build)
        write_plan(out, plan.to_json())
        print(f'wrote {out}: {len(plan.fingerprints)} fingerprints, {len(plan.tables)} tables')
        return 0
    plan = Plan.from_json(read_plan(a.build))
    result = locate(plan, exe)
    print(result.summary())
    if a.json:
        resolve = _resolver(plan, result)
        source = json.loads((ROOT / f'research/builds/{plan.build}/manifest.json').read_text(encoding='utf-8'))
        lines = {old: line_value(plan, exe, result, sites) for old, sites in line_fields(source, plan).items()}
        doc = dict(build=plan.build, exe=exe.sha256, located=len(result.located),
                   lines={hex(o): (hex(n) if n is not None else None) for o, n in sorted(lines.items())},
                   tls={hex(o): hex(n) for o, n in sorted(result.tls.items())},
                   rows={name: dict(ok=ok, how=how_, reason=why,
                                    routine=hex(plan.fingerprints[i].rva) if i is not None else None,
                                    first_difference=result.differs.get(name))
                         for name, (ok, how_, why, i) in result.rows.items()},
                   addresses={hex(v): (hex(resolve(v)) if resolve(v) is not None else None)
                              for row in plan.rows.values() for _, v in row['addresses']})
        Path(a.json).write_text(json.dumps(doc, indent=1) + '\n', encoding='utf-8', newline='\n')
    for c in result.clashes[:10]:
        print('  clash', c)
    for name, (ok, how_, why, i) in sorted(result.rows.items()):
        if not ok:
            routine = f' {plan.fingerprints[i].rva:#x}' if i is not None else ''
            at = result.differs.get(name)
            print(f'  {name}: {why}{routine}' + (f', first at +{at:#x}' if at is not None else ''))
    if a.truth:
        truth = json.loads((ROOT / f'research/builds/{a.truth}/manifest.json').read_text(encoding='utf-8'))
        equal, wrong, absent = 0, [], 0
        for name, out in result.resolved.items():
            for path, old, new in out:
                t = _truth_at(truth, path)
                if t is None:
                    absent += 1
                elif t == new:
                    equal += 1
                else:
                    wrong.append(f'{name}: {path} {new:#x}, reviewed {t:#x}')
        print(f'against the reviewed {a.truth}: {equal} equal, {len(wrong)} different, {absent} with no such path')
        for w in wrong[:20]:
            print('  DIFFERENT', w)
        return 1 if wrong else 0
    return 0


def plan_path(build):
    return ROOT / f'research/builds/{build}/self_locate.json.gz'


def read_plan(build):
    """A build's plan as JSON, or None when it has none."""
    import gzip
    path = plan_path(build)
    return json.loads(gzip.decompress(path.read_bytes()).decode('utf-8')) if path.exists() else None


def write_plan(path, doc):
    """The plan gzipped with a fixed header (no name, no time): the same plan, the same bytes."""
    import gzip
    import io
    buffer = io.BytesIO()
    with gzip.GzipFile(filename='', mode='wb', fileobj=buffer, mtime=0, compresslevel=9) as out:
        out.write(_compact(doc).encode('utf-8'))
    Path(path).write_bytes(buffer.getvalue())


def _compact(doc):
    """The plan as JSON with one fingerprint, table or row per line: reviewable diffs at a third of the indented size."""
    lines = ['{']
    keys = list(doc)
    for n, key in enumerate(keys):
        value, tail = doc[key], (',' if n < len(keys) - 1 else '')
        if isinstance(value, list):
            lines.append(f' {json.dumps(key)}: [')
            lines += [f'  {json.dumps(x, separators=(",", ":"))}' + (',' if k < len(value) - 1 else '')
                      for k, x in enumerate(value)]
            lines.append(f' ]{tail}')
        elif isinstance(value, dict) and value and all(isinstance(v, dict) for v in value.values()):
            lines.append(f' {json.dumps(key)}: {{')
            items = list(value.items())
            lines += [f'  {json.dumps(k)}: {json.dumps(v, separators=(",", ":"))}' + (',' if i < len(items) - 1 else '')
                      for i, (k, v) in enumerate(items)]
            lines.append(f' }}{tail}')
        else:
            lines.append(f' {json.dumps(key)}: {json.dumps(value)}{tail}')
    lines.append('}')
    return '\n'.join(lines) + '\n'


def _load_conventions(exe):
    path = CACHE / f'{exe.sha256[:16]}_lines.pkl'
    return pickle.loads(path.read_bytes()) if path.exists() else {}


def _save_conventions(exe, conventions):
    CACHE.mkdir(parents=True, exist_ok=True)
    (CACHE / f'{exe.sha256[:16]}_lines.pkl').write_bytes(pickle.dumps(conventions))


if __name__ == '__main__':
    sys.exit(main())
