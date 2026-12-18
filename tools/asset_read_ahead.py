"""Discovery report for the feature asset_read_ahead: the engine's texture file load and the file calls it makes. Static
only; the game is never launched.

    python tools/asset_read_ahead.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/asset_read_ahead.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output <dir>

The texture file load (texturehandler.cpp; the routine that logs "Failed to load texture larger than MAX_TEXTURE_SIZE")
takes five arguments: the handler, the texture record, the file entry (its path, an std::string at +0x10), the load
options and an optional pixel sink. It opens the file through the engine's virtual file system (PhysFS underneath),
asks its length, reads it whole into a per-thread buffer, decodes it and creates the device texture, then closes the
file. The report proves each step from the instructions:

  open    call F with rcx = the path's characters, edx = 0; the result is stored at holder + 0
  length  io = [[holder]] ; call [io + 0x30] with rcx = io                     (io->length(io), the PhysFS layout)
  read    mov rcx, [rax] after rax = [holder]; rdx = buffer; r8d = length; call R
  close   lea rcx, holder ; call C: the one direct call that takes the holder alone (the last call on 4.6.0 and 4.6.1)

On 4.6.0 and 4.6.1 the size check's length and the read's length and read are all in the texture load. 4.6.2 moved the
read's part into a helper, `mov rdx, buffer ; lea rcx, holder ; call H`: H keeps the holder and the buffer, asks the
length the same way ([[holder]], [io + 0x30]), sizes the buffer, then reads with rax = [holder], rcx = [rax],
rdx = the buffer's data (+8), r8d = the length, call R. Either way R is read(io, data, length).
  holder  [holder + 8] = 0 (dword), [holder + 0x28] = 0, [holder + 0x30] = 0xf, byte [holder + 0x18] = 0: an engine
          string after the file handle, which C frees only when its capacity is 16 or more

and that the fifth argument is read from the caller's stack (the routine takes exactly five).
"""
import argparse
import hashlib
import json
import re
from pathlib import Path

from binary_query import Binary
from ship_daily import routine_size

MESSAGE = b'Failed to load texture larger than MAX_TEXTURE_SIZE: %s\0'


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'.strip()


def routine(binary, rva):
    size = routine_size(binary, rva) if rva in binary.starts else binary.enclosing(rva)[1] - rva
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(binary.read(rva, size)).hexdigest())


def find_texture_load(binary):
    found = []
    for x in binary.refs(r'^Failed to load texture larger than MAX_TEXTURE_SIZE: %s$'):
        if x['function']:
            found.append(int(x['function'][0], 16))
    found = sorted(set(found))
    if len(found) != 1:
        raise SystemExit(f'expected one texture file load, found {[hex(f) for f in found]}')
    return found[0]


def rbp_slot(op):
    """'qword ptr [rbp - 0x11]' -> -0x11."""
    inner = op.split('[', 1)[1].rstrip(']').replace(' ', '')
    if not inner.startswith('rbp'):
        return None
    rest = inner[3:]
    return int(rest, 16) if rest else 0


def read_through_helper(binary, helper):
    """4.6.2's read helper (holder, buffer): it keeps both, asks io->length through [[holder]] as the texture load does,
    and reads with rax = [holder], rcx = [rax], rdx = the buffer's data, r8d = the length. Returns the read routine."""
    span = binary.enclosing(helper)
    if not span or span[0] != helper:
        raise SystemExit('read helper: not a routine start')
    code = list(binary.cs.disasm(binary.read(helper, span[1] - helper), helper))
    t = [text(x) for x in code]
    kept = lambda source: next((x.split(', ')[0][4:] for x in t[:12] if re.fullmatch(rf'mov r\w+, {source}', x)), None)
    holder, buffer = kept('rcx'), kept('rdx')
    if holder is None or buffer is None:
        raise SystemExit('read helper: the holder and the buffer are not kept')
    chain = ['mov rax, qword ptr [rcx]', 'mov r8, qword ptr [rax]', 'mov rcx, qword ptr [r8]',
             'mov rax, qword ptr [rcx + 0x30]', 'call rax']
    at = next((j for j in range(len(t)) if [x for x in t[j:j + 7] if x in chain] == chain), None)
    if at is None or any(re.fullmatch(r'(mov|lea) rcx, .*', x) for x in t[:at]):
        raise SystemExit('read helper: the length is not asked through [[holder]] with the entry rcx')
    reads = [j for j in range(at + 7, len(code)) if code[j].mnemonic == 'call' and code[j].op_str.startswith('0x')
             and t[j - 1] == 'mov rcx, qword ptr [rax]' and f'mov rax, qword ptr [{holder}]' in t[j - 4:j - 1]
             and f'mov rdx, qword ptr [{buffer} + 8]' in t[j - 4:j - 1] and any(x.startswith('mov r8d, ') for x in t[j - 4:j - 1])]
    if len(reads) != 1:
        raise SystemExit(f'read helper: {len(reads)} reads through the holder into the buffer (expected 1)')
    return int(code[reads[0]].op_str, 16)


def discover(binary):
    load = find_texture_load(binary)
    size = routine_size(binary, load)
    code = list(binary.cs.disasm(binary.read(load, size), load))
    t = [text(x) for x in code]
    # Five arguments: the prologue's frame base and the read of the fifth from the caller's stack.
    pushes = 0
    frame = None
    for x in code[:16]:
        if x.mnemonic == 'push':
            pushes += 1
        if x.mnemonic == 'lea' and x.op_str.startswith('rbp, [rsp'):
            frame = -int(x.op_str.split('-')[1].rstrip(']'), 16) if '-' in x.op_str else 0
    if frame is None:
        raise SystemExit('texture load: no rbp frame')
    fifth = 8 * pushes + 0x28 - frame   # entry rsp + 0x28, relative to rbp
    if not any(i.mnemonic == 'mov' and i.op_str.endswith(f'[rbp + {hex(fifth)}]') for i in code):
        raise SystemExit('texture load: the fifth argument is not read')
    # open: `xor edx, edx ; call OPEN ; mov [rbp + H], rax`
    opens = [k for k in range(1, len(code) - 1) if t[k - 1] == 'xor edx, edx' and code[k].mnemonic == 'call'
             and t[k + 1].startswith('mov qword ptr [rbp') and t[k + 1].endswith(', rax')]
    if len(opens) != 1:
        raise SystemExit(f'texture load: {len(opens)} open calls')
    k = opens[0]
    open_rva = int(code[k].op_str, 16)
    holder = rbp_slot(t[k + 1].split(', ')[0])
    # length: through [holder]
    slot = f'[rbp - {-holder if -holder < 10 else hex(-holder)}]' if holder < 0 else \
        f'[rbp + {holder if holder < 10 else hex(holder)}]'
    # io = **holder, then io->length(io): the open's result is still in rax the first time, reloaded the second.
    first = ['mov rax, qword ptr [rax]', 'mov rcx, qword ptr [rax]', 'mov rax, qword ptr [rcx + 0x30]', 'call rax']
    second = [f'mov rax, qword ptr {slot}', 'mov rcx, qword ptr [rax]', 'mov rcx, qword ptr [rcx]',
              'mov rax, qword ptr [rcx + 0x30]', 'call rax']
    lengths = [j for j in range(len(code) - 5) if t[j:j + 4] == first or t[j:j + 5] == second]
    helper = None
    if len(lengths) == 2:
        # 4.6.0, 4.6.1: read: `mov rax, [holder] ; ... ; mov rcx, [rax] ; call READ` after the second length
        reads = [j for j in range(lengths[1], len(code)) if code[j].mnemonic == 'call' and t[j - 1] == 'mov rcx, qword ptr [rax]'
                 and t[j - 4] == f'mov rax, qword ptr {slot}']
        if not reads:
            raise SystemExit('texture load: no read through the holder')
        read_rva = int(code[reads[0]].op_str, 16)
    elif len(lengths) == 1:
        # 4.6.2: after the size check, `mov rdx, buffer ; lea rcx, [holder] ; call HELPER`, which reads.
        helpers = [j for j in range(lengths[0], len(code)) if code[j].mnemonic == 'call' and code[j].op_str.startswith('0x')
                   and t[j - 1] == f'lea rcx, {slot}' and re.fullmatch(r'mov rdx, r\w+', t[j - 2])]
        if len(helpers) != 1:
            raise SystemExit(f'texture load: {len(helpers)} read helpers given the holder and a buffer (expected 1)')
        helper = int(code[helpers[0]].op_str, 16)
        read_rva = read_through_helper(binary, helper)
    else:
        raise SystemExit(f'texture load: {len(lengths)} length calls through the holder (expected the size check and the read)')
    # close: the one direct callee given the holder alone, `lea rcx, [holder] ; call CLOSE`
    closes = {int(code[j].op_str, 16) for j in range(1, len(code)) if code[j].mnemonic == 'call'
              and code[j].op_str.startswith('0x') and t[j - 1] == f'lea rcx, {slot}'} - {helper}
    if len(closes) != 1:
        raise SystemExit(f'texture load: {len(closes)} routines are given the holder alone (expected the close)')
    close_rva = closes.pop()
    # the holder's string: zeroed at +8, +0x10..+0x1f, +0x28; capacity 0xf at +0x30; byte 0 at +0x18
    def number(v):  # capstone prints displacements below 10 in decimal
        return str(v) if v < 10 else hex(v)

    def at(off):
        v = holder + off
        return f'[rbp - {number(-v)}]' if v < 0 else f'[rbp + {number(v)}]'
    want = [f'dword ptr {at(8)}', f'qword ptr {at(0x28)}', f'byte ptr {at(0x18)}']
    for w in want:
        if not any(x.startswith(f'mov {w}, ') for x in t):
            raise SystemExit(f'texture load: holder field {w} not initialised')
    if f'mov qword ptr {at(0x30)}, 0xf' not in t:
        raise SystemExit('texture load: holder string capacity not 0xf')
    # close frees the string only when its capacity is 16 or more and its kind is not 1
    close_code = [text(x) for x in binary.cs.disasm(binary.read(close_rva, 0x90), close_rva)]
    if 'cmp qword ptr [rbx + 0x30], 0x10' not in close_code or 'cmp dword ptr [rbx + 8], 1' not in close_code:
        raise SystemExit('close: not the holder layout')
    return dict(texture_load=routine(binary, load), file_open=routine(binary, open_rva), file_read=routine(binary, read_rva),
                file_close=routine(binary, close_rva), holder_offset=holder, fifth_argument_offset=fifth)


def fixture(binary, manifest_path, output):
    """asset_read_ahead.bin: b'SMTARA01', routine count; per routine: rva u64, size u32, bytes."""
    import struct
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    section = manifest['asset_read_ahead']
    data = bytearray(b'SMTARA01') + struct.pack('<I', 4)
    for key in ('texture_load', 'file_open', 'file_read', 'file_close'):
        r = section[key]
        rva, size = int(r['rva'], 16), r['size']
        code = binary.read(rva, size)
        if hashlib.sha256(code).hexdigest() != r['sha256']:
            raise SystemExit(f'{key}: bytes differ from the reviewed manifest')
        data += struct.pack('<QI', rva, size) + code
    output.mkdir(parents=True, exist_ok=True)
    (output / 'asset_read_ahead.bin').write_bytes(bytes(data))
    print('Wrote asset_read_ahead.bin (4 routines); game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    source = args.fixture or args.manifest
    if not source:
        parser.error('supply --manifest or --fixture')
    manifest = json.loads(source.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    found = discover(binary)
    if 'asset_read_ahead' in manifest:
        reviewed = {k: v for k, v in manifest['asset_read_ahead'].items() if k != 'note'}
        if reviewed != found:
            raise SystemExit('the reviewed manifest differs from discovery')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(dict(executable_sha256=binary.sha256, game_launched=False,
                                           asset_read_ahead=found), indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'texture load {found["texture_load"]["rva"]}, open {found["file_open"]["rva"]}, read {found["file_read"]["rva"]}, '
          f'close {found["file_close"]["rva"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
