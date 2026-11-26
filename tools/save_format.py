"""Check the printf thunks of one reviewed build against the executable, and extract their test fixture (Caspar,
feature save_fast_format; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/save_format.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                [--output research/private/<id>/save_format_verification.json]
    python tools/save_format.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The feature hooks two thunks and, for a format it does not write itself, calls the runtime the way the thunk does
(src/save_format.hpp). This tool checks, from the instructions of the reviewed routines:

- sprintf_thunk (buffer, format, ...) calls the options getter, ORs `sprintf_option` into the option word, and calls
  the runtime with an unlimited count, a null locale and its own argument list; a negative result becomes -1;
- snprintf_thunk (buffer, count, format, ...) passes its argument list to vsnprintf, which does the same with
  `snprintf_option` and the caller's count;
- the options getter returns the address of one global and does nothing else;
- every format the DLL writes itself is passed to one of the two thunks at a call site of the executable.

The report written with --output lists the format literal at every call site of the two thunks (the evidence for
the last fact).
"""
import argparse
import collections
import hashlib
import json
import re
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records, text_section
from extract_test_kernels import externals

ROUTINES = ('sprintf_thunk', 'snprintf_thunk', 'vsnprintf', 'options_getter', 'runtime')
FIXTURE_ROUTINES = ('sprintf_thunk', 'snprintf_thunk', 'vsnprintf')
# src/save_format.cpp `texts`: the thunk each fast format must reach at least once.
FAST_FORMATS = {'%d': 'sprintf_thunk', '%u': 'sprintf_thunk', '%lld': 'sprintf_thunk', '%llu': 'sprintf_thunk',
                '%s%lld.%0.5d': 'snprintf_thunk', '%0*lld': 'snprintf_thunk', '-%lld': 'snprintf_thunk'}
FORMAT_REGISTER = dict(sprintf_thunk='rdx', snprintf_thunk='r8')


def fail(message):
    raise SystemExit(f'save_format: {message}')


def load(binary, section):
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


def formats_at_call_sites(binary, target, register):
    """The format literal loaded into `register` before each direct call of `target`."""
    text_rva, text = text_section(binary)
    found = collections.Counter()
    for match in re.finditer(rb'(?=(\xe8....))', text, re.S):
        site = text_rva + match.start()
        if site + 5 + struct.unpack_from('<i', match.group(1), 1)[0] != target:
            continue
        span = binary.enclosing(site)
        start = max(span[0] if span else site - 80, site - 120)
        literal = None
        for ins in binary.cs.disasm(binary.read(start, site - start), start):
            if ins.mnemonic == 'lea' and ins.op_str.startswith(register + ',') and 'rip' in ins.op_str:
                literal = binary.read(ins.address + ins.size + ins.operands[1].mem.disp, 80).split(b'\0')[0].decode('latin1')
        found[literal] += 1
    return found


def verify(binary, section):
    codes = load(binary, section)
    rva = {name: int(section[name]['rva'], 16) for name in ROUTINES}
    facts = []

    def has(name, pattern, fact):
        if pattern not in codes[name]:
            fail(f'{name}: {fact} (expected bytes {pattern.hex()})')
        facts.append(f'{name}: {fact}')

    def calls(name, target, fact):
        if not any(e['kind'] == 'call' and int(e['target'], 16) == rva[target] for e in section[name]['externals']):
            fail(f'{name}: {fact}')
        facts.append(f'{name}: {fact}')

    def option_then_runtime(name, option):
        """`mov rcx, [rax] ; or rcx, option ; call runtime`: the option goes into the word the getter returned, and the
        call that takes it is the runtime's entry."""
        pattern = bytes.fromhex('488b08' '4883c9') + bytes([section[option]]) + bytes.fromhex('e8')
        at = codes[name].find(pattern)
        if at < 0 or codes[name].count(pattern) != 1:
            fail(f'{name}: must OR {option} into the option word once, right before a call')
        end = at + len(pattern) + 4
        if rva[name] + end + struct.unpack_from('<i', codes[name], end - 4)[0] != rva['runtime']:
            fail(f'{name}: the call that takes the option word is not the runtime entry')
        facts.append(f'{name}: ORs its option into the option word and hands it to the runtime entry')

    if len(set(rva.values())) != len(rva):
        fail('the five routines must differ')
    for option in ('sprintf_option', 'snprintf_option'):
        if not 0 < section[option] < 0x80:
            fail(f'{option} must be a small option bit')
    calls('sprintf_thunk', 'options_getter', 'calls the options getter')
    calls('sprintf_thunk', 'runtime', 'calls the runtime')
    option_then_runtime('sprintf_thunk', 'sprintf_option')
    has('sprintf_thunk', bytes.fromhex('48c7c3ffffffff'), 'passes an unlimited count')
    has('sprintf_thunk', bytes.fromhex('48c744242000000000'), 'passes a null locale')
    has('sprintf_thunk', bytes.fromhex('488d742460') + bytes.fromhex('488bf9'), 'passes its own argument list')
    has('sprintf_thunk', bytes.fromhex('85c0' '0f48c3'), 'turns a negative result into -1')
    calls('snprintf_thunk', 'vsnprintf', 'passes on to vsnprintf')
    has('snprintf_thunk', bytes.fromhex('4c8d4c2448' 'e8'), 'passes its own argument list')
    if len(section['snprintf_thunk']['externals']) != 1:
        fail('snprintf_thunk: must do nothing but call vsnprintf')
    calls('vsnprintf', 'options_getter', 'calls the options getter')
    calls('vsnprintf', 'runtime', 'calls the runtime')
    option_then_runtime('vsnprintf', 'snprintf_option')
    has('vsnprintf', bytes.fromhex('498bd9' '498bf8' '488bf2' '488be9'), 'keeps buffer, count, format and argument list')
    has('vsnprintf', bytes.fromhex('48895c2428' '4c8bcf' '4c8bc6' '48c744242000000000' '488bd5'), 'passes them on with a null locale')
    has('vsnprintf', bytes.fromhex('b9ffffffff') , 'turns a negative result into -1')
    getter = codes['options_getter']
    if not (getter[:3] == bytes.fromhex('488d05') and getter[7:8] == b'\xc3' and len(section['options_getter']['externals']) == 1):
        fail('options_getter: must be `lea rax, [global] ; ret`')
    facts.append('options_getter: returns the address of one global')
    seen = {name: formats_at_call_sites(binary, rva[name], FORMAT_REGISTER[name]) for name in ('sprintf_thunk', 'snprintf_thunk')}
    for literal, thunk in FAST_FORMATS.items():
        if not seen[thunk][literal]:
            fail(f'{literal!r} is not passed to {thunk} at any call site')
    facts.append(f'each of the {len(FAST_FORMATS)} fast formats is passed to its thunk at a call site')
    return facts, {name: dict(sorted((str(k), v) for k, v in counter.items())) for name, counter in seen.items()}


def fixture(binary, manifest, output):
    """save_format.bin: b'SMTSVF01', the routine count; per routine in FIXTURE_ROUTINES order: rva, size, external
    count, the bytes, then (kind, offset, displacement offset, target) per external."""
    section = manifest['save_format']
    codes = load(binary, section)
    data = bytearray(b'SMTSVF01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        rva = int(section[name]['rva'], 16)
        records = external_records(binary, codes[name], rva)
        data += struct.pack('<QII', rva, len(codes[name]), len(records)) + codes[name]
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'save_format.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='save_format.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(FIXTURE_ROUTINES))
    (output / 'save_format_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Wrote save_format.bin with {len(FIXTURE_ROUTINES)} routines; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return
    facts, formats = verify(binary, manifest['save_format'])
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts, formats_at_call_sites=formats)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'save_format: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
