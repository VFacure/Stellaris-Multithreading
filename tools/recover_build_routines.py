"""Locate the supported build's hooked routines in another executable by instruction shape. Static only.

Reads the reviewed old-build routine bytes from the private fixtures (each checked against its recorded
SHA-256), then searches every unwind-table function start of the target executable for a routine whose
decoded instructions have the same encodings after masking only:
  * RIP-relative displacement fields, and
  * immediate fields of direct calls and jumps whose target lies outside the routine.
Internal branch encodings, all other immediates and all memory offsets must match. A routine is
"recovered" only when exactly one start matches; zero or several matches are reported as failures.

The result is a discovery record, never an approval: it does not change any allowlist or hook. Every
external target of a match is mapped to the new address it now points at, so dependency identity can
be reviewed (for example, the string-equality call must land on the recovered comparator).

    python tools/recover_build_routines.py --exe <stellaris.exe> --expected-sha256 <hash> --output <dir>
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary

OLD_BUILD = Path('research/build_4_4_6.json')
OLD_TRACE = Path('research/trace_targets_4_4_6.json')
FIXTURES = Path('research/private')


def old_routines():
    """(name, old_rva, bytes, expected_sha256) for every routine the extension hooks or depends on."""
    build = json.loads(OLD_BUILD.read_text(encoding='utf-8'))['routines']
    trace = json.loads(OLD_TRACE.read_text(encoding='utf-8'))
    rows = []
    raw = (FIXTURES / 'kernels.bin').read_bytes()
    assert raw[:8] == b'SMTFIX01'
    n_cmp, n_eq = struct.unpack_from('<II', raw, 8)
    rows.append(('byte_compare', raw[16:16 + n_cmp]))
    rows.append(('string_equal', raw[16 + n_cmp:16 + n_cmp + n_eq]))
    for name, fixture, magic in (('economic_container_pass', 'economic_kernel.bin', b'SMTECO01'),
                                 ('resource_scale', 'resource_scale_kernel.bin', b'SMTRSC01'),
                                 ('task_context_getter', 'task_context_kernel.bin', b'SMTTLS01'),
                                 ('modifier_scratch_getter', 'modifier_scratch_kernel.bin', b'SMTSCR01')):
        data = (FIXTURES / fixture).read_bytes()
        assert data[:8] == magic, fixture
        rows.append((name, data[8:]))
    out = [(name, int(build[name]['rva'], 16), body, build[name]['sha256']) for name, body in rows]
    data = (FIXTURES / 'trace_entries.bin').read_bytes()
    assert data[:8] == b'SMTTRC01'
    count = struct.unpack_from('<I', data, 8)[0]
    assert count == len(trace['targets'])
    slices, offset = {}, 12
    for target in trace['targets']:
        size = struct.unpack_from('<I', data, offset)[0]
        slices[int(target['rva'], 16)] = data[offset + 4:offset + 4 + size]
        out.append(('trace_' + target['name'], int(target['rva'], 16), slices[int(target['rva'], 16)][:target['size']],
                    target['sha256']))
        offset += 4 + size
    for dependency in trace['dependencies']:
        # A dependency body is stored inside the fixture slice of the trace entry that precedes it.
        rva = int(dependency['rva'], 16)
        base = max(r for r in slices if r <= rva)
        body = slices[base][rva - base:rva - base + dependency['size']]
        out.append(('trace_' + dependency['name'], rva, body, dependency['sha256']))
    for name, _, body, sha in out:
        if hashlib.sha256(body).hexdigest() != sha:
            raise SystemExit(f'Fixture bytes for {name} do not match the reviewed 4.4.6 record')
    return out


def shape(cs, body, rva):
    """Masked encoding per instruction and the external targets, or None if the body does not decode fully."""
    ins = list(cs.disasm(body, rva))
    if sum(i.size for i in ins) != len(body):
        return None
    end = rva + len(body)
    masked, externals = [], []
    for i in ins:
        b = bytearray(i.bytes)
        if i.disp_offset and any(op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP for op in i.operands):
            b[i.disp_offset:i.disp_offset + i.disp_size] = b'\0' * i.disp_size
            target = next(i.address + i.size + op.mem.disp for op in i.operands
                          if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP)
            externals.append(('rip', i.address - rva, target))
        if (i.mnemonic == 'call' or i.mnemonic.startswith('j')) and i.operands and i.operands[0].type == capstone.CS_OP_IMM:
            target = i.operands[0].imm
            if not rva <= target < end:
                b[i.imm_offset:i.imm_offset + i.imm_size] = b'\0' * i.imm_size
                externals.append((i.mnemonic, i.address - rva, target))
        masked.append(bytes(b))
    return masked, externals


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256', required=True)
    parser.add_argument('--output', required=True)
    args = parser.parse_args()
    try:
        binary = Binary(args.exe, expected_sha256=args.expected_sha256)
    except ValueError as error:
        raise SystemExit(str(error))
    cs = binary.cs
    text = {s.Name.rstrip(b'\0'): s for s in binary.pe.sections}[b'.text']
    text_lo, text_hi = text.VirtualAddress, text.VirtualAddress + text.Misc_VirtualSize
    starts = sorted({s for s in binary.starts if text_lo <= s < text_hi})
    results = []
    for name, old_rva, body, sha in old_routines():
        old_masked, old_ext = shape(cs, body, old_rva)
        prefix = body[:len(old_masked[0])]
        unmasked_prefix = prefix == old_masked[0]
        matches = []
        for start in starts:
            # Fast reject: a first instruction with nothing masked must match byte for byte.
            if unmasked_prefix and binary.read(start, len(prefix)) != prefix:
                continue
            new_body = binary.read(start, len(body))
            candidate = shape(cs, new_body, start)
            if candidate and candidate[0] == old_masked:
                matches.append((start, new_body, candidate[1]))
        row = dict(name=name, old_rva=hex(old_rva), size=len(body), old_sha256=sha,
                   instruction_count=len(old_masked), matches=len(matches))
        if len(matches) == 1:
            start, new_body, new_ext = matches[0]
            row.update(status='recovered', new_rva=hex(start), new_sha256=hashlib.sha256(new_body).hexdigest(),
                       external_targets=[dict(kind=k, offset=hex(o), old=hex(ot), new=hex(nt))
                                         for (k, o, ot), (_, _, nt) in zip(old_ext, new_ext)])
        else:
            row.update(status='not recovered' if not matches else 'ambiguous',
                       candidates=[hex(m[0]) for m in matches[:10]])
        results.append(row)
        print(f'{name:40s} {row["status"]:14s} {row.get("new_rva", "")}')
    out = Path(args.output)
    out.mkdir(parents=True, exist_ok=True)
    report = dict(executable_sha256=binary.sha256, method=__doc__.split('\n\n')[1].replace('\n', ' '),
                  game_launched=False, routines=results)
    (out / 'routine_recovery.json').write_text(json.dumps(report, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
