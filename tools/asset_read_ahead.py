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
  close   lea rcx, holder ; call C, the last call before the epilogue
  holder  [holder + 8] = 0 (dword), [holder + 0x28] = 0, [holder + 0x30] = 0xf, byte [holder + 0x18] = 0: an engine
          string after the file handle, which C frees only when its capacity is 16 or more

and that the fifth argument is read from the caller's stack (the routine takes exactly five).
"""
import argparse
import hashlib
import json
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
    if len(lengths) != 2:
        raise SystemExit(f'texture load: {len(lengths)} length calls through the holder (expected the size check and the read)')
    # read: `mov rax, [holder] ; ... ; mov rcx, [rax] ; call READ` after the second length
    reads = [j for j in range(lengths[1], len(code)) if code[j].mnemonic == 'call' and t[j - 1] == 'mov rcx, qword ptr [rax]'
             and t[j - 4] == f'mov rax, qword ptr {slot}']
    if not reads:
        raise SystemExit('texture load: no read through the holder')
    read_rva = int(code[reads[0]].op_str, 16)
    # close: the last direct call, `lea rcx, [holder] ; call CLOSE`
    calls = [j for j in range(len(code)) if code[j].mnemonic == 'call' and code[j].op_str.startswith('0x')]
    last = calls[-1]
    if t[last - 1] != f'lea rcx, {slot}':
        raise SystemExit('texture load: the last call does not close the holder')
    close_rva = int(code[last].op_str, 16)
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
