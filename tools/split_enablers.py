"""Check the split enablers and the country pieces of one reviewed build against the executable (A7 option 1,
Feature2::piece_*). Static only; never runs the game.

    python tools/split_enablers.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                   [--output research/private/<id>/split_enablers_discovery.json]

src/split_enablers.hpp hooks the message build, the post and the post-or-destroy wrapper, and gives a worker its own
null message; it hooks the random generator, its batch form and the scoped-seed routine. src/country_pieces.hpp runs
the write watch's candidates ahead for the AI empires. This tool checks, from the instructions, every fact those hooks
rely on:

Messages
- every reviewed routine holds its reviewed bytes;
- the build calls slot 1 on the recipient's object at +0x18 and, when that answers false, returns the shared null
  message (its one load of the shared pointer); otherwise it allocates `message_size` bytes;
- the post calls the message's slot 7 first and returns al;
- the wrapper calls the post, and destroys a message it did not post (slot 0, flag 1) only when it is not the shared one;
- the one-time initialiser zeroes `message_size` bytes, runs the default constructor and stores the null message's two
  vtables; the null message's slot 7 answers false at once; its slot 0 is the null destructor, which clears the shared
  pointer (so a worker's own null message needs the ordinary destructor); the ordinary message's slot 0 is the
  ordinary deleting destructor and its secondary slot 1 a thunk to it; the null message's secondary slot 1 a thunk to
  the null destructor;
- every direct caller of the post that tests its result destroys a refused message only when it is not the shared one
  (or ignores the result), so ownership after a deferred post ends where it ends serially;
- every reference to the shared pointer in the image is listed, with the routine that holds it.

Random numbers
- every routine that touches the generator's words is listed and classified; the generator, its batch form and the
  scoped-seed routine are the hooked ones; the scoped-seed routine zeroes the words at its start and puts them back at
  its end; which of them each piece reaches by direct calls.

Pieces and the loop
- each piece is called from the country daily update with the country plus its offset in rcx, and the diplomacy piece
  with the daily update's own second argument (the game date) in rdx;
- the kill predicate and the alive check it calls store nothing but their stack frames.

Exit code 0 when every fact holds, 1 with the first fact that does not.
"""
import argparse
import bisect
import hashlib
import json
import struct
from pathlib import Path

import capstone
import numpy
import pefile
from capstone import x86

ENABLER_ROUTINES = ('build', 'post', 'post_or_destroy', 'scratch_init', 'default_constructor', 'null_destructor',
                    'base_deleting_destructor', 'operator_new', 'generator', 'batch_generator', 'scoped_seed',
                    'kill_check', 'alive_check')
# The main random generator's counter and seed words and the counter's copy: the manifest's write-watch globals
# `random_state` (counter, then seed 4 bytes on) and `random_last`. Set from the manifest in main (4.6.0 values here).
SEED_WORD, COUNTER_WORD, COUNTER_COPY = 0x334de0c, 0x334de08, 0x3381b78


class Facts(Exception):
    pass


def need(ok, why):
    if not ok:
        raise Facts(why)


class Image:
    def __init__(self, path, sha256):
        self.data = Path(path).read_bytes()
        need(hashlib.sha256(self.data).hexdigest() == sha256, 'the executable is the reviewed build')
        self.pe = pefile.PE(data=self.data, fast_load=True)
        self.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.functions = sorted({(x.struct.BeginAddress, x.struct.EndAddress) for x in self.pe.DIRECTORY_ENTRY_EXCEPTION})
        self.starts = [f[0] for f in self.functions]
        self.ends = dict(self.functions)
        self.cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.cs.detail = True
        self.text = [s for s in self.pe.sections if s.Characteristics & 0x20000000]

    def read(self, rva, size):
        offset = self.pe.get_offset_from_rva(rva)
        return self.data[offset:offset + size]

    def qword(self, rva):
        return struct.unpack('<Q', self.read(rva, 8))[0] - self.base

    def enclosing(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        return self.functions[i] if i >= 0 and rva < self.functions[i][1] else None

    def code(self, rva, size):
        return list(self.cs.disasm(self.read(rva, size), rva))

    def routine(self, rva):
        f = self.enclosing(rva)
        need(f and f[0] == rva, f'{rva:#x} starts an unwind-delimited routine')
        return self.code(f[0], f[1] - f[0])

    @staticmethod
    def rip(ins):
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                return ins.address + ins.size + op.mem.disp
        return None

    def rip_references(self, target):
        """Every instruction whose RIP-relative operand is `target`: a disp32 match decoded back from the few lengths a
        memory operand can sit at."""
        found = []
        for section in self.text:
            raw = numpy.frombuffer(section.get_data(), dtype=numpy.uint8)
            count = len(raw) - 4
            disp = (raw[:count].astype(numpy.int64) | raw[1:count + 1].astype(numpy.int64) << 8 |
                    raw[2:count + 2].astype(numpy.int64) << 16 | raw[3:count + 3].astype(numpy.int64) << 24)
            disp = numpy.where(disp >= 2**31, disp - 2**32, disp)
            positions = section.VirtualAddress + numpy.arange(count, dtype=numpy.int64)
            for tail in range(0, 5):
                for at in numpy.nonzero(positions + 4 + tail + disp == target)[0]:
                    rva = int(positions[at])
                    for back in range(2, 8):
                        ins = next(iter(self.code(rva - back, 16)), None)
                        if ins and ins.size == back + 4 + tail and self.rip(ins) == target:
                            found.append(ins)
                            break
        unique = {ins.address: ins for ins in found}
        return [unique[a] for a in sorted(unique)]


def call_target(ins):
    if ins.mnemonic in ('call', 'jmp') and ins.operands and ins.operands[0].type == capstone.CS_OP_IMM:
        return ins.operands[0].imm
    return None


def stores(instructions):
    """Memory operands written by each instruction (stack frames excluded)."""
    out = []
    for ins in instructions:
        if ins.mnemonic in ('cmp', 'test', 'push', 'call', 'lea', 'nop') or ins.mnemonic.startswith('j'):
            continue
        if not ins.operands or ins.operands[0].type != capstone.CS_OP_MEM:
            continue
        if ins.operands[0].mem.base in (x86.X86_REG_RSP, x86.X86_REG_RBP):
            continue
        out.append(f'{ins.address:#x} {ins.mnemonic} {ins.op_str}')
    return out


def check_messages(image, e, report):
    scratch = int(e['scratch_global_rva'], 16)
    size = int(e['message_size'], 16)
    rv = {k: int(e[k]['rva'], 16) for k in ENABLER_ROUTINES}
    build = image.routine(rv['build'])
    loads = [i for i in build if image.rip(i) == scratch]
    need(len(loads) == 1 and loads[0].mnemonic == 'mov', 'the build loads the shared null message once')
    slot1 = next(i for i in build if i.mnemonic == 'call' and i.op_str == 'qword ptr [rax + 8]')
    need(slot1.address < loads[0].address, 'the build asks the recipient (slot 1) before choosing the shared message')
    need(any(i.mnemonic == 'mov' and i.op_str == f'ecx, {size:#x}' for i in build), 'the build allocates message_size bytes')
    post = image.routine(rv['post'])
    first_call = next(i for i in post if i.mnemonic == 'call')
    need(first_call.op_str == 'qword ptr [rax + 0x38]', "the post's first call is the message's slot 7")
    wrapper = image.routine(rv['post_or_destroy'])
    calls = [i for i in wrapper if i.mnemonic == 'call']
    need(call_target(calls[0]) == rv['post'], 'the wrapper calls the post')
    compare = next(i for i in wrapper if image.rip(i) == scratch)
    destroy = calls[-1]
    need(compare.mnemonic == 'cmp' and compare.address < destroy.address and destroy.op_str == 'qword ptr [rax]',
         'the wrapper destroys a message it did not post only after comparing it with the shared one')
    need(any(i.mnemonic == 'mov' and i.op_str == 'edx, 1' and compare.address < i.address < destroy.address for i in wrapper),
         'the wrapper destroys with the deleting flag')
    init = image.routine(rv['scratch_init'])
    init_calls = [call_target(i) for i in init if i.mnemonic == 'call']
    need(rv['default_constructor'] in init_calls, 'the initialiser runs the default constructor')
    need(any(i.op_str == f'r8d, {size:#x}' for i in init), 'the initialiser zeroes message_size bytes')
    vtables = [image.rip(i) for i in init if i.mnemonic == 'lea' and image.rip(i)]
    need(int(e['null_vtable_rva'], 16) in vtables and int(e['null_secondary_vtable_rva'], 16) in vtables,
         'the initialiser stores the null message vtables')
    null_primary, null_secondary = int(e['null_vtable_rva'], 16), int(e['null_secondary_vtable_rva'], 16)
    base_primary, base_secondary = int(e['base_vtable_rva'], 16), int(e['base_secondary_vtable_rva'], 16)
    need(null_secondary - null_primary == 8 * e['primary_slots'], 'the null primary vtable is primary_slots long')
    need(base_primary - base_secondary == 8 * e['secondary_slots'], 'the ordinary secondary vtable is secondary_slots long')
    slot7 = image.qword(null_primary + 0x38)
    need([(i.mnemonic, i.op_str) for i in image.code(slot7, 3)] == [('xor', 'al, al'), ('ret', '')],
         "the null message's slot 7 answers false")
    need(image.qword(null_primary) == rv['null_destructor'], "the null message's slot 0 is the null destructor")
    null_dtor = image.routine(rv['null_destructor'])
    need(any(image.rip(i) == scratch and i.mnemonic == 'mov' and i.operands[0].type == capstone.CS_OP_MEM for i in null_dtor),
         'the null destructor clears the shared pointer (why a worker null message needs another destructor)')
    need(image.qword(base_primary) == rv['base_deleting_destructor'], "the ordinary message's slot 0 is its deleting destructor")
    base_dtor = image.code(rv['base_deleting_destructor'], e['base_deleting_destructor']['size'])
    need(any(i.op_str == f'edx, {size:#x}' for i in base_dtor), 'the ordinary deleting destructor frees message_size bytes')
    for name, table, target in (('ordinary', base_secondary, rv['base_deleting_destructor']),
                                ('null', null_secondary, rv['null_destructor'])):
        thunk = image.code(image.qword(table + 8), 9)
        need(thunk[0].mnemonic == 'sub' and thunk[0].op_str == 'rcx, 8' and call_target(thunk[1]) == target,
             f"the {name} message's secondary slot 1 adjusts by 8 and calls its destructor")
    # Every direct caller of the post: the result is tested and a refused message destroyed only when it is not the
    # shared one, or the result is ignored.
    callers = []
    for section in image.text:
        raw = section.get_data()
        for at in range(len(raw) - 5):
            if raw[at] == 0xe8 and section.VirtualAddress + at + 5 + struct.unpack_from('<i', raw, at + 1)[0] == rv['post']:
                callers.append(section.VirtualAddress + at)
    verdicts = []
    for site in callers:
        after = image.code(site, 120)[1:24]
        tests = after and after[0].mnemonic == 'test' and after[0].op_str == 'al, al'
        if not tests:
            verdicts.append({'site': hex(site), 'result': 'ignored'})
            continue
        compared = next((i for i in after if image.rip(i) == scratch and i.mnemonic == 'cmp'), None)
        kind = 'refused message destroyed unless shared' if compared else ('wrapper' if image.enclosing(site)[0] == rv['post_or_destroy'] else 'tested')
        verdicts.append({'site': hex(site), 'routine': hex(image.enclosing(site)[0]), 'result': kind})
    need(all(v['result'] != 'tested' for v in verdicts), f'every tested post result ends in the shared-message comparison: {verdicts}')
    report['post_callers'] = verdicts
    report['shared_pointer_references'] = [{'site': hex(i.address), 'routine': hex((image.enclosing(i.address) or (0, 0))[0]),
                                            'instruction': f'{i.mnemonic} {i.op_str}'} for i in image.rip_references(scratch)]


def closure(image, root, limit=200000):
    seen, todo = {root}, [root]
    while todo and len(seen) < limit:
        f = todo.pop()
        end = image.ends.get(f)
        if not end:
            continue
        for ins in image.code(f, end - f):
            t = call_target(ins)
            if t in image.ends and t not in seen:
                seen.add(t)
                todo.append(t)
    return seen


def check_random(image, e, manifest, report):
    words = {SEED_WORD: 'seed', COUNTER_WORD: 'counter', COUNTER_COPY: 'counter copy'}
    touching = {}
    for word in words:
        for ins in image.rip_references(word):
            f = image.enclosing(ins.address)
            if f:
                touching.setdefault(f[0], set()).add(words.get(image.rip(ins), 'state'))
    hooked = {int(e[k]['rva'], 16): k for k in ('generator', 'batch_generator', 'scoped_seed')}
    # The batch generator's body is a chained unwind region after its entry.
    batch = int(e['batch_generator']['rva'], 16)
    for f in list(touching):
        if batch < f < batch + e['batch_generator']['size']:
            touching.setdefault(batch, set()).update(touching.pop(f))
    need(set(hooked) <= set(touching), 'the hooked routines are among the routines on the generator words')
    scoped = image.routine(int(e['scoped_seed']['rva'], 16))
    refs = [(i.address, i) for i in scoped if image.rip(i) in (SEED_WORD, COUNTER_WORD)]
    need(refs and refs[0][1].mnemonic == 'mov' and refs[0][1].op_str.startswith('qword ptr') and 'r13' in refs[0][1].op_str,
         'the scoped seed zeroes both words with one store at its start')
    need(len(refs) == 3 and all(i.mnemonic == 'mov' for _, i in refs[1:]), 'the scoped seed puts both words back at its end')
    pieces = {c['name']: int(c['rva'], 16) for c in manifest['country_write_watch']['candidates']}
    reach = {}
    for name, rva in pieces.items():
        reached = closure(image, rva)
        reach[name] = sorted(hex(f) for f in touching if f in reached)
    unhooked = {hex(f) for f in touching if f not in hooked}
    for name, found in reach.items():
        for f in found:
            if f in unhooked:
                # Only a reader of the seed word (a log line) may be reached unhooked.
                need(touching[int(f, 16)] == {'seed'}, f'{name} reaches {f}, which writes the generator words unhooked')
    report['generator_words'] = {hex(f): sorted(v) for f, v in sorted(touching.items())}
    report['hooked'] = {hex(k): v for k, v in hooked.items()}
    report['reached_by_piece'] = reach


def check_pieces(image, e, manifest, report):
    watch = manifest['country_write_watch']
    daily = image.routine(int(watch['daily_update']['rva'], 16))
    by_site = {i.address: n for n, i in enumerate(daily)}
    candidates = {c['name']: c for c in watch['candidates']}
    sites = []
    for piece in e['pieces']:
        c = candidates[piece['candidate']]
        at = by_site[int(c['call_site_rva'], 16)]
        need(call_target(daily[at]) == int(c['rva'], 16), f"{c['name']}: the call site calls the piece")
        offset = int(c['country_offset'], 16)
        setup = [f'{i.mnemonic} {i.op_str}' for i in daily[max(0, at - 6):at]]
        want = 'mov rcx, rdi' if offset == 0 else f'lea rcx, [rdi + {offset:#x}]'
        rcx = next((s for s in reversed(setup) if s.split(' ')[1].rstrip(',') == 'rcx'), None)
        need(rcx == want or (rcx and rcx.startswith('mov rcx, rbx') and f'lea rbx, [rdi + {offset:#x}]' in setup),
             f"{c['name']}: rcx is the country plus {offset:#x}")
        if piece['second'] == 'date':
            need('mov rdx, r13' in setup, f"{c['name']}: rdx holds r13")
            saved = [f'{i.mnemonic} {i.op_str}' for i in daily if i.mnemonic == 'mov' and i.op_str.startswith('r13, qword ptr [rbp')]
            need(saved and all(s == 'mov r13, qword ptr [rbp + 0x208]' for s in saved[-1:]),
                 f"{c['name']}: r13 is reloaded from the daily update's saved second argument")
            need(any(i.mnemonic == 'mov' and i.op_str == 'qword ptr [rsp + 0x10], rdx' for i in daily[:3]),
                 'the daily update saves its second argument (the date) at [rsp+0x10], which is [rbp+0x208]')
        sites.append({'piece': piece['feature'], 'site': c['call_site_rva'], 'rcx': want, 'second': piece['second']})
    for key in ('kill_check', 'alive_check'):
        code = image.code(int(e[key]['rva'], 16), e[key]['size'])
        need(not stores(code), f'the {key} stores nothing but its stack frame')
    kill = image.code(int(e['kill_check']['rva'], 16), e['kill_check']['size'])
    need(int(e['alive_check']['rva'], 16) in [call_target(i) for i in kill], 'the kill predicate calls the alive check')
    report['piece_call_sites'] = sites


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--manifest', required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output')
    args = parser.parse_args()
    manifest = json.loads(Path(args.manifest).read_text(encoding='utf-8'))
    e = manifest['split_enablers']
    global SEED_WORD, COUNTER_WORD, COUNTER_COPY
    words = {g['name']: int(g['rva'], 16) for g in manifest['country_write_watch']['globals']}
    COUNTER_WORD, COUNTER_COPY = words['random_state'], words['random_last']
    SEED_WORD = COUNTER_WORD + 4
    report = {'build_id': manifest['build_id']}
    try:
        image = Image(args.exe, manifest['executable']['sha256'])
        for key in ENABLER_ROUTINES:
            r = e[key]
            need(hashlib.sha256(image.read(int(r['rva'], 16), r['size'])).hexdigest() == r['sha256'], f'{key} holds its reviewed bytes')
        check_messages(image, e, report)
        check_random(image, e, manifest, report)
        check_pieces(image, e, manifest, report)
    except Facts as fact:
        print(f'FAIL: {fact}')
        return 1
    report['verdict'] = 'every fact holds'
    if args.output:
        Path(args.output).write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f"{manifest['build_id']}: every fact holds; {len(report['post_callers'])} post callers, "
          f"{len(report['shared_pointer_references'])} shared-pointer references, {len(report['generator_words'])} routines on "
          'the generator words')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
