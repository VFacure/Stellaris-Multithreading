"""Inspect x64 string references and unwind-delimited routines; addresses are RVAs.

RIP candidates are byte-scanned then instruction-decoded. A match is evidence for
manual investigation, not proof of an instruction boundary or function semantics.
"""
import argparse
import bisect
import hashlib
import json
import re
import struct
from pathlib import Path
import capstone
import pefile


SUPPORTED_SHA256 = 'bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a'


class Binary:
    def __init__(self, path, *, expected_sha256=SUPPORTED_SHA256):
        self.data = Path(path).read_bytes()
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        if not re.fullmatch(r'[0-9a-fA-F]{64}', expected_sha256):
            raise ValueError('Expected SHA-256 must contain exactly 64 hexadecimal characters')
        if self.sha256 != expected_sha256.lower():
            raise ValueError(f'Executable SHA-256 mismatch: expected {expected_sha256.lower()}, '
                             f'found {self.sha256}. No addresses inspected. '
                             'For a separate build investigation, supply its explicit expected hash.')
        self.pe = pefile.PE(data=self.data, fast_load=True)
        self.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
        self.functions = [(x.struct.BeginAddress, x.struct.EndAddress) for x in self.pe.DIRECTORY_ENTRY_EXCEPTION]
        self.starts = [x[0] for x in self.functions]
        self.cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.cs.detail = True

    def enclosing(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        return self.functions[i] if i >= 0 and rva < self.functions[i][1] else None

    def read(self, rva, size):
        off = self.pe.get_offset_from_rva(rva)
        return self.data[off:off+size]

    def disasm(self, rva, count):
        for ins in self.cs.disasm(self.read(rva, count), rva):
            annotation = ''
            for op in ins.operands:
                if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                    target = ins.address + ins.size + op.mem.disp
                    annotation += f' ; -> {target:#x}'
                    try:
                        raw = self.read(target, 160).split(b'\0')[0]
                        if len(raw) >= 4 and all(32 <= c < 127 for c in raw):
                            annotation += ' ' + repr(raw.decode())
                    except pefile.PEFormatError:
                        pass
            yield f'{ins.address:08x}  {ins.bytes.hex():24s} {ins.mnemonic:8s} {ins.op_str}{annotation}'

    def refs(self, pattern):
        strings = {}
        for m in re.finditer(rb'[\x20-\x7e]{4,}', self.data):
            s = m.group().decode()
            if len(s) < 2000 and re.search(pattern, s, re.I):
                strings[self.pe.get_rva_from_offset(m.start())] = s
        found = []
        # Common RIP-relative LEA/MOV forms used to load literal addresses.
        regex = rb'[\x48\x4c][\x8d\x8b][\x05\x0d\x15\x1d\x25\x2d\x35\x3d]....'
        for sec in self.pe.sections:
            if not sec.Characteristics & 0x20000000:
                continue
            code = sec.get_data()
            for probe in re.finditer(b'(?=('+regex+b'))', code, re.S):
                m = probe
                rva = sec.VirtualAddress + m.start()
                target = rva + 7 + struct.unpack_from('<i', m.group(1), 3)[0]
                if target not in strings:
                    continue
                ins = next(self.cs.disasm(m.group(1), rva), None)
                if ins and ins.size == 7:
                    fn = self.enclosing(rva)
                    found.append(dict(string=strings[target], string_rva=hex(target),
                                      instruction_rva=hex(rva), function=[hex(v) for v in fn] if fn else None))
        return found

    def address_refs(self, target):
        found = []
        for sec in self.pe.sections:
            if not sec.Characteristics & 0x20000000:
                continue
            code = sec.get_data()
            for m in re.finditer(rb'(?=([\x48\x4c][\x8d\x8b][\x05\x0d\x15\x1d\x25\x2d\x35\x3d]....))', code, re.S):
                rva = sec.VirtualAddress + m.start()
                if rva + 7 + struct.unpack_from('<i', m.group(1), 3)[0] == target:
                    fn = self.enclosing(rva)
                    found.append(dict(kind='rip_candidate', rva=hex(rva), function=[hex(x) for x in fn] if fn else None))
            for m in re.finditer(rb'(?=([\xe8\xe9]....))', code, re.S):
                rva = sec.VirtualAddress + m.start()
                if rva + 5 + struct.unpack_from('<i', m.group(1), 1)[0] == target:
                    fn = self.enclosing(rva)
                    found.append(dict(kind='branch_candidate', rva=hex(rva), function=[hex(x) for x in fn] if fn else None))
        return found


if __name__ == '__main__':
    p = argparse.ArgumentParser()
    p.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    p.add_argument('--expected-sha256', default=SUPPORTED_SHA256,
                   help='Exact input hash; defaults to supported 4.4.6. An override does not enable runtime support.')
    p.add_argument('--refs')
    p.add_argument('--address-refs', type=lambda v: int(v, 0))
    p.add_argument('--disasm', type=lambda v: int(v, 0))
    p.add_argument('--bytes', type=lambda v: int(v, 0), default=512)
    p.add_argument('--function', action='store_true')
    p.add_argument('--output', type=Path)
    args = p.parse_args()
    try:
        binary = Binary(args.exe, expected_sha256=args.expected_sha256)
    except ValueError as exc:
        p.exit(2, f'{exc}\n')
    if args.refs:
        result = json.dumps(binary.refs(args.refs), indent=2)
    elif args.address_refs is not None:
        result = json.dumps(binary.address_refs(args.address_refs), indent=2)
    elif args.disasm is not None:
        start, end = (args.disasm, args.disasm + args.bytes)
        if args.function:
            span = binary.enclosing(args.disasm)
            if not span:
                raise SystemExit('No unwind entry contains this RVA')
            start, end = span
        result = '\n'.join(binary.disasm(start, end-start))
    else:
        p.error('Supply --refs or --disasm')
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(result, encoding='utf-8')
        print(f'Wrote {args.output}')
    else:
        print(result)
