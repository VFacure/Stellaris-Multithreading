"""Check the pop-job node batch of one reviewed build against the executable, and extract the test fixture (Caspar,
feature pop_jobs_node_batch; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/pop_jobs_node_batch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                        [--output research/private/<id>/pop_jobs_node_batch_verification.json]
    python tools/pop_jobs_node_batch.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The feature skips the two node rebuilds the job assignment's promotion routine forces after it moved pops into a pop
group it had to create (src/colony_batch.hpp). This tool checks, from the promotion routine's instructions:

- `source_site` and `created_site` are `call_length`-byte calls of the rebuild routine, back to back, each for the
  node at `group_node` of an object, and the two objects differ;
- just before them the routine makes two move calls with the second object as the destination and the first as the
  source, and the destination is the result of a call made on that path: the pop group it created;
- the same two move calls are made earlier for a destination that already existed, and that path jumps past both
  sites, so a move into an existing pop group makes no rebuild;
- `fixture_entry` is where the two paths part, and `fixture_exit` is the first call after the sites, with no return
  between: the test enters and leaves the routine there.

Exit code 0 when every fact holds, 1 with the first that does not. The fixture pop_jobs_node_batch.bin holds the
rebuild and promotion routines with their external references, and the two fixture addresses.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('rebuild', 'promotions')


def fail(message):
    raise SystemExit(f'pop_jobs_node_batch: {message}')


def number(section, key):
    return int(section[key], 16)


def load_routine(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        fail(f'{name}: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
        fail(f'{name}: external references differ from the manifest')
    return rva, code


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def direct_target(ins):
    return ins.operands[0].imm if ins.operands and ins.operands[0].type == capstone.CS_OP_IMM else None


def verify(binary, section):
    facts = []
    rebuild, _ = load_routine(binary, 'rebuild', section['rebuild'])
    rva, code = load_routine(binary, 'promotions', section['promotions'])
    listing = list(binary.cs.disasm(code, rva))
    index = {ins.address: n for n, ins in enumerate(listing)}
    length, group = section['call_length'], number(section, 'group_node')

    def site(key):
        at = number(section, key)
        n = index.get(at)
        if n is None or listing[n].mnemonic != 'call' or direct_target(listing[n]) != rebuild or listing[n].size != length:
            fail(f'{key}: not a {length}-byte call of the rebuild routine')
        match = re.fullmatch(rf'lea rcx, \[(r\w+) \+ {group:#x}\]', text(listing[n - 1]))
        if not match:
            fail(f'{key}: the node rebuilt is not the one at {group:#x} of an object')
        return n, match.group(1)

    source_at, source = site('source_site')
    created_at, created = site('created_site')
    if created_at != source_at + 2 or source == created:
        fail('the two sites are not back to back rebuilds of two different objects')
    facts.append(f'sites {section["source_site"]} and {section["created_site"]}: back to back rebuilds of the nodes at '
                 f'{group:#x} of {source} (the source) and {created} (the destination)')

    # The two move calls just before the sites, with the destination in rcx and the source in rdx.
    before = listing[source_at - 11:source_at - 1]
    moves = [n for n, ins in enumerate(before) if ins.mnemonic == 'call' and direct_target(ins) is not None]
    if len(moves) != 2:
        fail('two move calls are expected just before the sites')
    targets = [direct_target(before[n]) for n in moves]
    for n in moves:
        arguments = [text(i) for i in before[max(0, n - 4):n]]
        if f'mov rcx, {created}' not in arguments or f'mov rdx, {source}' not in arguments:
            fail('a move call before the sites does not move from the source into the destination')
    # The destination is what a call on this path returned.
    path = listing[source_at - 22:source_at - 11]
    made = [n for n, ins in enumerate(path) if ins.mnemonic == 'call' and direct_target(ins) is not None]
    if not made or text(path[made[-1] + 1]) != f'mov {created}, rax':
        fail('the destination is not the result of a call made on the path to the sites')
    create = direct_target(path[made[-1]])
    facts.append(f'the destination is the pop group {create:#x} returned; moved into by {targets[0]:#x} and {targets[1]:#x}')

    # The same two moves for a destination that already existed, then a jump past both sites.
    after_sites = listing[created_at + 1].address
    while listing[index[after_sites]].mnemonic == 'nop':
        after_sites = listing[index[after_sites] + 1].address
    earlier = [n for n, ins in enumerate(listing[:source_at - 22]) if ins.mnemonic == 'call' and direct_target(ins) == targets[1]]
    existing = [n for n in earlier if listing[n + 1].mnemonic == 'jmp' and direct_target(listing[n + 1]) == after_sites and
                any(i.mnemonic == 'call' and direct_target(i) == targets[0] for i in listing[n - 6:n])]
    if len(existing) != 1:
        fail('no earlier path makes the two moves and jumps past both sites')
    facts.append(f'a move into an existing pop group jumps from {listing[existing[0] + 1].address:#x} past both sites')

    entry, leave = number(section, 'fixture_entry'), number(section, 'fixture_exit')
    if entry not in index or not re.fullmatch(rf'lea rcx, \[{created} \+ 8\]', text(listing[index[entry]])) or \
            not index[entry] < existing[0] - 6:
        fail('fixture_entry is not the validity test of the destination, before the two paths part')
    between = listing[index[entry]:existing[0] - 6]
    if any(i.mnemonic == 'call' and direct_target(i) is not None for i in between) or \
            not any(i.mnemonic == 'je' and direct_target(i) == path[0].address or
                    i.mnemonic == 'je' and path[0].address <= (direct_target(i) or 0) <= path[made[-1]].address for i in between):
        fail('fixture_entry does not lead to both paths')
    if leave not in index or index[leave] <= created_at or listing[index[leave]].mnemonic != 'call' or direct_target(listing[index[leave]]) is None:
        fail('fixture_exit is not a direct call after the sites')
    span = listing[created_at + 1:index[leave]]
    if any(i.mnemonic == 'ret' for i in span) or sum(i.mnemonic == 'call' and direct_target(i) == direct_target(listing[index[leave]]) for i in span):
        fail('fixture_exit is not the first call of its routine after the sites')
    facts.append(f'fixture: entered at {entry:#x}, left at the call {leave:#x}')
    return facts


def fixture(binary, manifest, output):
    """pop_jobs_node_batch.bin: b'SMTPJN01', the fixture entry and exit addresses, a routine count, then per routine:
    rva, size, external count, the bytes, and (kind, offset, displacement offset, target) per external. The routines
    in ROUTINES order."""
    section = manifest['pop_jobs_node_batch']
    data = bytearray(b'SMTPJN01' + struct.pack('<QQI', number(section, 'fixture_entry'), number(section, 'fixture_exit'), len(ROUTINES)))
    for name in ROUTINES:
        rva, code = load_routine(binary, name, section[name])
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'pop_jobs_node_batch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='pop_jobs_node_batch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'pop_jobs_node_batch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote pop_jobs_node_batch.bin; game was not launched')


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
    facts = verify(binary, manifest['pop_jobs_node_batch'])
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'pop_jobs_node_batch: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
