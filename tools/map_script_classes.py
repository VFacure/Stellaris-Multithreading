"""The script trigger and effect classes of one exact build, from the loader's factories. Static; never runs the game.

    python tools/map_script_classes.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                       --output research/private/<id>/script_classes.json

The script classes carry no RTTI, so they cannot be told apart by name. They can be told apart by how the script
loader makes them. Every trigger and effect class has a small factory: `operator new`, a memset, the family's base
constructor, then the store of the class's own vtable. The two families have different base constructors:

- triggers: the base constructor is the one the reviewed `is_multiplayer` trigger's factory calls (the single-player
  guard already rests on that trigger, see the manifest routine `multiplayer_flag`);
- effects: the reviewed base constructor in ANCHORS. It is the only other constructor that sets the same "no token"
  type id (0x165) at the head of a script object, and its family's per-class code names effect source files.

For each family the tool lists the factories and their vtables, and per virtual slot how many classes override the
base class's function. The slot nearly every class overrides is the class's own work: the trigger's evaluation and
the effect's execution. The other slots are shared wrappers.

What this does not give: which virtual call *site* in game code runs an effect. A call site holds a slot offset, not
a class, and other class families use the same offsets. The output is the class inventory that a later pass needs
to hook effect execution at its entry, not a classification of call sites.
"""
import argparse
import collections
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary

ANCHORS = {
    '4_6_0_6b23d65a': dict(
        operator_new=0x21da170,
        trigger_vtable=0x2743130,    # the `is_multiplayer` trigger (manifest routine multiplayer_flag is its slot 3)
        effect_base_constructor=0x43c4a0,
    ),
}
SLOTS = 16
FACTORY_MAX_BYTES = 0x200


def rip_target(ins, operand):
    return ins.address + ins.size + operand.mem.disp


def factories(binary, anchors, base_constructor):
    """(factory, vtable) for every small function that allocates, calls the base constructor and stores a vtable."""
    found = []
    for begin, end in binary.functions:
        size = end - begin
        if not 0x30 <= size <= FACTORY_MAX_BYTES:
            continue
        code = binary.read(begin, size)
        head = range(0, min(0x20, size - 5))
        if not any(code[o] == 0xe8 and begin + o + 5 + struct.unpack_from('<i', code, o + 1)[0] == anchors['operator_new']
                   for o in head):
            continue
        instructions = list(binary.cs.disasm(code, begin))
        if base_constructor not in [i.operands[0].imm for i in instructions
                                    if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]:
            continue
        vtable, pending = None, None
        for ins in instructions:
            ops = ins.operands
            if ins.mnemonic == 'lea' and ops[1].type == capstone.CS_OP_MEM and ops[1].mem.base == x86.X86_REG_RIP:
                pending = (ops[0].reg, rip_target(ins, ops[1]))
            elif ins.mnemonic == 'mov' and pending and ops[0].type == capstone.CS_OP_MEM and ops[0].mem.disp == 0 \
                    and ops[0].mem.index == 0 and ops[1].type == capstone.CS_OP_REG and ops[1].reg == pending[0]:
                vtable = pending[1]          # the last vtable stored at offset 0 is the most derived class's
        if vtable is not None:
            found.append((begin, vtable))
    return found


def base_vtable(binary, constructor):
    """The vtable the base constructor itself stores at offset 0."""
    span = binary.enclosing(constructor)
    pending = None
    for ins in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0]):
        ops = ins.operands
        if ins.mnemonic == 'lea' and ops[1].type == capstone.CS_OP_MEM and ops[1].mem.base == x86.X86_REG_RIP:
            pending = (ops[0].reg, rip_target(ins, ops[1]))
        elif ins.mnemonic == 'mov' and pending and ops[0].type == capstone.CS_OP_MEM and ops[0].mem.disp == 0 \
                and ops[0].mem.index == 0 and ops[1].type == capstone.CS_OP_REG and ops[1].reg == pending[0]:
            return pending[1]
    return None


def source_files(binary, function):
    """Engine source file names a function mentions (its assertion and log strings)."""
    span = binary.enclosing(function) if function is not None else None
    names = set()
    if not span:
        return names
    for ins in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0]):
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                try:
                    raw = binary.read(rip_target(ins, op), 160).split(b'\0')[0]
                except Exception:      # a target outside the image's sections
                    continue
                if raw.endswith((b'.cpp', b'.h')) and all(32 <= c < 127 for c in raw):
                    names.add(raw.decode().replace('\\', '/').split('/')[-1])
    return names


def family(binary, anchors, constructor):
    image_base = binary.pe.OPTIONAL_HEADER.ImageBase

    def slot(vtable, index):
        value = struct.unpack('<Q', binary.read(vtable + 8 * index, 8))[0]
        return value - image_base if value >= image_base else None

    made = factories(binary, anchors, constructor)
    vtables = sorted({v for _, v in made})
    base = base_vtable(binary, constructor)
    slots = []
    for index in range(SLOTS):
        inherited = slot(base, index)
        counts = collections.Counter(slot(v, index) for v in vtables)
        slots.append(dict(slot=index, offset=hex(8 * index), base_function=hex(inherited) if inherited else None,
                          distinct_functions=len(counts), classes_inheriting_base=counts.get(inherited, 0)))
    own = max(slots, key=lambda s: s['distinct_functions'])
    files = collections.Counter()
    for v in vtables:
        files.update(source_files(binary, slot(v, own['slot'])))
    return dict(base_constructor=hex(constructor), base_vtable=hex(base), factories=len(made), classes=len(vtables),
                own_work_slot=own['slot'], own_work_offset=own['offset'], slots=slots,
                source_files_named_by_own_work=dict(files.most_common(12)),
                vtables=[hex(v) for v in vtables])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as exc:
        parser.exit(2, f'{exc}\n')
    anchors = ANCHORS.get(manifest['build_id'])
    if not anchors:
        parser.exit(3, f'No reviewed anchors for {manifest["build_id"]}\n')
    # The trigger base constructor: the first call the is_multiplayer factory makes after new and memset.
    makers = [int(r['function'][0], 16) for r in binary.address_refs(anchors['trigger_vtable'])
              if r['kind'] == 'rip_candidate' and r['function']]
    if len(makers) != 1:
        parser.exit(4, 'The is_multiplayer trigger vtable must be stored by exactly one factory\n')
    span = binary.enclosing(makers[0])
    calls = [i.operands[0].imm for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])
             if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]
    if len(calls) < 3 or calls[0] != anchors['operator_new']:
        parser.exit(4, 'The is_multiplayer factory does not have the expected shape\n')
    trigger_constructor = calls[2]
    result = dict(build_id=manifest['build_id'],
                  triggers=family(binary, anchors, trigger_constructor),
                  effects=family(binary, anchors, anchors['effect_base_constructor']),
                  limits='Factories found by shape (allocate, base constructor, vtable store, at most '
                         f'{FACTORY_MAX_BYTES:#x} bytes). A class built another way is not listed, so each count is '
                         'a lower bound. Classes, not call sites. No game execution.')
    if anchors['trigger_vtable'] not in [int(v, 16) for v in result['triggers']['vtables']]:
        parser.exit(4, 'The trigger family does not contain the is_multiplayer trigger\n')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    for name in ('triggers', 'effects'):
        f = result[name]
        print(f'{name}: {f["classes"]} classes from {f["factories"]} factories, base constructor {f["base_constructor"]}, '
              f'base vtable {f["base_vtable"]}, own work in slot {f["own_work_slot"]} ({f["own_work_offset"]})')
        print(f'  source files named there: {f["source_files_named_by_own_work"]}')


if __name__ == '__main__':
    main()
