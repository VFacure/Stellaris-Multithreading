"""Check the save-writer routines of one reviewed build against the executable, and extract their test fixture
(Caspar, feature save_fast_writer; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/save_writer.py --exe <stellaris.exe> --describe <rva>:<size> ...
    python tools/save_writer.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                [--output research/private/<id>/save_writer_verification.json]
    python tools/save_writer.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

--describe prints a routine's hash and decoded external references for a reviewer to copy into the manifest; it needs
--expected-sha256. The second form checks every fact the DLL relies on (src/save_writer.hpp) from the instructions of
the reviewed routines, and exits 1 with the first fact that does not hold. The third writes save_writer.bin.

The facts:

memory file
- write_text is exactly: strlen of the argument, then a tail call through the file's data-write slot.
- get_size returns the blob's size when the file has a blob.
- write_data tests the blob field, asks the size through the size slot, appends through blob_append and advances the
  position by the count.
- blob_append sets the new size, copies at the old end, and calls blob_grow, which does nothing when the new size
  fits the capacity.
- every virtual table that holds write_data in the data-write slot holds write_text in the text-write slot.

writer
- write_token, write_indent and write_key build a temporary token from an engine string (text at string_text, its
  32-bit size 0x10 further) and pass it on; write_token and write_indent first rebuild the token table when the id is
  not below the built count and the counts differ.
- write_token_value, write_many and write_raw write a text-mode token through the file's text-write slot, except the
  fixed-point token.
- write_indent does nothing for a binary writer or a depth below one, and writes the indent token `depth` times.
- write_string writes a quote, the string with backslashes and quotes escaped, a quote, and the end-of-line token
  through write_token unless told not to; unquoted, the string as it is.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

# The order of the fixture, and of the DLL's SaveWriterLayout.
ROUTINES = ('write_data', 'get_size', 'write_text', 'blob_append', 'blob_grow', 'write_token', 'write_indent',
            'write_key', 'write_string', 'write_token_value', 'write_many', 'write_raw', 'lexer_table', 'lexer_rebuild')
OFFSETS = ('file_blob', 'file_position', 'blob_data', 'blob_capacity', 'blob_size', 'writer_depth', 'writer_file',
           'writer_binary', 'lexer_entries', 'lexer_built', 'lexer_wanted', 'lexer_entry_size', 'string_text',
           'slot_write_text', 'slot_write_data', 'slot_get_size')
TOKENS = ('token_end_of_line', 'token_indent', 'token_fixed_point')
LITERALS = dict(quote_rva=b'"\0', escaped_backslash_rva=b'\\\\\0', escaped_quote_rva=b'\\"\0')
STRING_SIZE = 0x10  # an engine string's size field, after its text field


def fail(message):
    raise SystemExit(f'save_writer: {message}')


def b8(value):
    if not 0 <= value < 0x80:
        fail(f'{value:#x} does not fit an 8-bit displacement')
    return bytes([value])


def b32(value):
    return struct.pack('<I', value)


def describe(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def load(binary, section):
    """The reviewed routines' bytes, each checked against its hash and external references."""
    codes = {}
    for name in ROUTINES:
        routine = section[name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            fail(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            fail(f'{name}: external references differ from the manifest')
        codes[name] = code
    return codes


def verify(binary, section):
    codes = load(binary, section)
    v = {key: int(section[key], 16) for key in OFFSETS + TOKENS}
    rva = {name: int(section[name]['rva'], 16) for name in ROUTINES}
    facts = []

    def has(name, pattern, fact):
        if pattern not in codes[name]:
            fail(f'{name}: {fact} (expected bytes {pattern.hex()})')
        facts.append(f'{name}: {fact}')

    def calls(name, target, fact, kind='call'):
        if not any(e['kind'] == kind and int(e['target'], 16) == rva[target] for e in section[name]['externals']):
            fail(f'{name}: {fact}')
        facts.append(f'{name}: {fact}')

    if v['token_fixed_point'] in (v['token_end_of_line'], v['token_indent']):
        fail('the end-of-line and indent tokens must not be the fixed-point token')
    text, size_field = v['string_text'], v['string_text'] + STRING_SIZE

    # memory file
    strlen_then_data_write = (bytes.fromhex('488b01' '49c7c0ffffffff' '660f1f440000' '49ffc0' '42803c0200' '75f6' '48ff60')
                              + b8(v['slot_write_data']))
    if not codes['write_text'].startswith(strlen_then_data_write) or codes['write_text'].strip(b'\xcc') != strlen_then_data_write:
        fail('write_text is not exactly strlen then a tail call through the data-write slot')
    facts.append('write_text: strlen, then a tail call through the data-write slot')
    blob_size_or = bytes.fromhex('488b81') + b32(v['file_blob']) + bytes.fromhex('4885c0' '7404' '8b40') + b8(v['blob_size']) + b'\xc3'
    if not codes['get_size'].startswith(blob_size_or):
        fail('get_size does not return the blob size when the file has a blob')
    facts.append('get_size: the blob size when the file has a blob')
    has('write_data', bytes.fromhex('4883b9') + b32(v['file_blob']) + b'\x00', 'tests the blob field')
    has('write_data', bytes.fromhex('ff90') + b32(v['slot_get_size']), 'asks the size through the size slot')
    has('write_data', bytes.fromhex('48638b') + b32(v['file_position']), 'reads the position')
    has('write_data', bytes.fromhex('480348') + b8(v['blob_data']), 'overwrites at the blob data plus position')
    has('write_data', bytes.fromhex('01bb') + b32(v['file_position']), 'advances the position by the count')
    calls('write_data', 'blob_append', 'appends through blob_append')
    has('blob_append', bytes.fromhex('4c6371') + b8(v['blob_size']), 'reads the old size')
    has('blob_append', bytes.fromhex('8973') + b8(v['blob_size']), 'stores the new size')
    has('blob_append', bytes.fromhex('48034b') + b8(v['blob_data']), 'copies at the data plus the old size')
    calls('blob_append', 'blob_grow', 'calls blob_grow')
    has('blob_grow', bytes.fromhex('8b41') + b8(v['blob_capacity']) + bytes.fromhex('8bf2' '488bf9' '3bd0' '7e'),
        'returns at once when the new size fits the capacity')

    # virtual tables
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    tables = []
    for sec in binary.pe.sections:
        if sec.Characteristics & 0x20000000:
            continue
        raw = sec.get_data()
        needle = struct.pack('<Q', base + rva['write_data'])
        at = raw.find(needle)
        while at >= 0:
            if at % 8 == 0 and at >= v['slot_write_data']:
                start = at - v['slot_write_data']
                entry = lambda slot: struct.unpack_from('<Q', raw, start + slot)[0] - base
                if entry(v['slot_write_text']) != rva['write_text']:
                    fail(f'virtual table {sec.VirtualAddress + start:#x} holds write_data without write_text')
                tables.append(dict(rva=hex(sec.VirtualAddress + start), plain_get_size=entry(v['slot_get_size']) == rva['get_size']))
            at = raw.find(needle, at + 1)
    if not any(t['plain_get_size'] for t in tables):
        fail('no virtual table pairs write_data with get_size')
    facts.append(f'{len(tables)} virtual tables hold write_data, each with write_text in the text-write slot')

    # writer
    if v['lexer_entry_size'] != 0x30:
        fail('the token routines index entries of 0x30 bytes')
    has('write_token', bytes.fromhex('8b40') + b8(v['lexer_built']) + bytes.fromhex('3bf8' '7c0d' '3b83') + b32(v['lexer_wanted']) + bytes.fromhex('7405' 'e8'),
        'rebuilds the table when the id is not below the built count and the counts differ')
    has('write_token', bytes.fromhex('488d0c7f' '48c1e104' '48034b') + b8(v['lexer_entries']), 'indexes the entries by id')
    has('write_token', bytes.fromhex('448b71') + b8(size_field) + bytes.fromhex('488d71') + b8(text), 'reads the entry text and its 32-bit size')
    for target in ('lexer_table', 'lexer_rebuild', 'write_token_value'):
        calls('write_token', target, f'calls {target}')
    has('write_indent', bytes.fromhex('8079') + b8(v['writer_binary']) + bytes.fromhex('00' '0f85'), 'does nothing for a binary writer')
    has('write_indent', bytes.fromhex('8b69') + b8(v['writer_depth']) + bytes.fromhex('85ed' '0f8e'), 'does nothing below depth one')
    has('write_indent', bytes.fromhex('8b40') + b8(v['lexer_built']) + bytes.fromhex('83f8') + b8(v['token_indent']) + bytes.fromhex('7f0d' '3b83') + b32(v['lexer_wanted']) + bytes.fromhex('7405' 'e8'),
        'rebuilds the table when the indent id is not below the built count and the counts differ')
    entry = v['token_indent'] * v['lexer_entry_size']
    has('write_indent', bytes.fromhex('488b43') + b8(v['lexer_entries']), 'reads the entries')
    has('write_indent', bytes.fromhex('448bb8') + b32(entry + size_field) + bytes.fromhex('488db0') + b32(entry + text), 'reads the indent entry text and size')
    has('write_indent', bytes.fromhex('c7442420') + b32(v['token_indent']), 'builds the indent token')
    has('write_indent', bytes.fromhex('448bc5' '488d542420' '488bcf' 'e8'), 'passes the depth as the count')
    for target in ('lexer_table', 'lexer_rebuild', 'write_many'):
        calls('write_indent', target, f'calls {target}')
    has('write_key', bytes.fromhex('8b6a') + b8(size_field) + bytes.fromhex('488d7a') + b8(text), 'reads the key text and its 32-bit size')
    calls('write_key', 'write_token_value', 'calls write_token_value')
    has('write_token_value', bytes.fromhex('8079') + b8(v['writer_binary']) + b'\x00', 'tests the binary flag')
    has('write_token_value', bytes.fromhex('81fb') + b32(v['token_fixed_point']), 'singles out the fixed-point token')
    has('write_token_value', bytes.fromhex('488b49') + b8(v['writer_file']) + bytes.fromhex('488b5210' '488b01' '488b5c2478' '4883c450' '5f5e5d' '48ff60') + b8(v['slot_write_text']),
        'a text token goes to the text-write slot')
    has('write_many', bytes.fromhex('807b') + b8(v['writer_binary']) + b'\x00', 'tests the binary flag')
    has('write_many', bytes.fromhex('81ff') + b32(v['token_fixed_point']), 'singles out the fixed-point token')
    has('write_many', bytes.fromhex('488b4b') + b8(v['writer_file']) + bytes.fromhex('488b01' '488b5610' 'ff50') + b8(v['slot_write_text']),
        'a text token goes to the text-write slot')
    has('write_many', bytes.fromhex('41ffce'), 'counts down')
    has('write_raw', bytes.fromhex('488b49') + b8(v['writer_file']) + bytes.fromhex('807f') + b8(v['writer_binary']) + bytes.fromhex('00' '74'), 'tests the binary flag')
    has('write_raw', bytes.fromhex('488b01' 'ff50') + b8(v['slot_write_text']), 'text goes to the text-write slot')
    has('write_string', bytes.fromhex('8079') + b8(v['writer_binary']) + bytes.fromhex('00' '7505' '4584c9' '740a' 'e8'), 'binary or unquoted goes to write_raw')
    has('write_string', bytes.fromhex('488b49') + b8(v['writer_file']) + bytes.fromhex('488b01' '488d15'), 'writes the opening quote to the file')
    has('write_string', bytes.fromhex('ba5c000000'), 'searches for backslashes')
    has('write_string', bytes.fromhex('ba22000000'), 'searches for quotes')
    has('write_string', bytes.fromhex('ba') + b32(v['token_end_of_line']) + bytes.fromhex('498bcd' 'e8'), 'ends the line with the end-of-line token')
    for target in ('write_raw', 'write_token'):
        calls('write_string', target, f'calls {target}')
    rips = [int(e['target'], 16) for e in section['write_string']['externals'] if e['kind'] == 'rip']
    for key, literal in LITERALS.items():
        at = int(section['evidence'][key], 16)
        if at not in rips or binary.read(at, len(literal)) != literal:
            fail(f'write_string: {key} is not the literal {literal!r} it loads')
    facts.append('write_string: the quote and the two escapes are the literals it loads')
    calls('lexer_rebuild', 'lexer_table', 'calls lexer_table')
    return facts, tables


def fixture(binary, manifest, output):
    """save_writer.bin: b'SMTSVW01', the routine count; per routine in ROUTINES order: rva, size, external count, the
    bytes, then (kind, offset, displacement offset, target) per external."""
    section = manifest['save_writer']
    codes = load(binary, section)
    data = bytearray(b'SMTSVW01' + struct.pack('<I', len(ROUTINES)))
    for name in ROUTINES:
        rva = int(section[name]['rva'], 16)
        records = external_records(binary, codes[name], rva)
        data += struct.pack('<QII', rva, len(codes[name]), len(records)) + codes[name]
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'save_writer.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='save_writer.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(ROUTINES))
    (output / 'save_writer_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Wrote save_writer.bin with {len(ROUTINES)} routines; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--describe', nargs='+')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8')) if args.manifest else None
    expected = manifest['executable']['sha256'] if manifest else args.expected_sha256
    if not expected:
        parser.error('supply --manifest or --expected-sha256')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.describe:
        for item in args.describe:
            rva, size = item.split(':')
            print(json.dumps(describe(binary, int(rva, 16), int(size)), indent=1))
        return
    if not manifest:
        parser.error('supply --manifest')
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return
    facts, tables = verify(binary, manifest['save_writer'])
    report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False, status='passed',
                  facts=facts, virtual_tables=tables)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'save_writer: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
