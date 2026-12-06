"""src/adapters/self_locate.generated.hpp: what the extension needs to self-locate a reviewed build's stable set on a game
build no release knows (tools/self_locate.py explains the matching; src/self_locate.cpp does it at start).

Written by tools/build.ps1 before it compiles (never committed: it follows from the reviewed manifests and the plans),
or by hand: python tools/self_locate_header.py

For each reviewed build with a plan (research/builds/<id>/self_locate.json.gz):
- the plan as constant tables: fingerprints (hashes, offsets, field kinds and source values), the source pointer tables
  they sit in, string hashes, copies, and per row (stable feature, and the build guard) the fingerprints it needs and the
  addresses its adapter holds. No code bytes: hashes and offsets only.
- the self-located adapter: the build's own adapter text (generate_build_adapters.adapter_header with the stable mask),
  turned into a function of a Relocator. Every address literal becomes `r.rva(<old>)`; every routine record
  `rva,size,"sha256"` becomes `r.rva(<old>),size,r.hash(<old>,size)` (the hash of the bytes found, so the start's own
  checks run unchanged); the executable's identity (hash, image size, timestamp) becomes the running image's; and a byte
  string the start compares or writes ('original', 'patched') that overlaps a relocated or normalised field is read from
  the verified target (`r.byte`, `r.patched`). Address literals are found by generating the text twice, from the
  manifest and from a copy whose every address is shifted by a distance of its own unit (the fingerprint holding it, or
  itself), and diffing the tokens: a token that differs other than by its unit's shift (a value derived from two units)
  stops the generator, as does an address no plan row resolves, or an overlapping byte string the text holds twice.
The arrays become function-local statics, initialised at the first call, after location.
"""
from __future__ import annotations

import bisect
import copy
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOKEN = re.compile(r'0x[0-9a-fA-F]+(?:ull|ll|u)?|\d+(?:ull|ll|u)?|"(?:[^"\\]|\\.)*"|[A-Za-z_]\w*|\S')
HEXLIT = re.compile(r'0x[0-9a-fA-F]+')
TLS_SHIFT = 0x40000000                 # TLS-valued keys move this far in the shifted text (no address moves as far)
LINE_SHIFT = 0x20000000                # line-valued keys this far
ROUTINE = re.compile(r'(0x[0-9a-f]+),(\d+),"([0-9a-f]{64})"')
KIND = dict(rip=0, branch=1, imagerel=2, abs=3, tls=4, line=5)


def load_plan(build):
    import self_locate
    doc = self_locate.read_plan(build)
    return self_locate.Plan.from_json(doc) if doc is not None else None


def _units(plan):
    """unit(v): a distinct shift per fingerprint span, and per address outside every span."""
    spans = sorted((fp.rva, fp.rva + fp.size, i) for i, fp in enumerate(plan.fingerprints))
    starts = [s for s, _, _ in spans]
    extra = {}

    def unit(v):
        k = bisect.bisect_right(starts, v) - 1
        while k >= 0 and spans[k][0] <= v:
            if v < spans[k][1]:
                return spans[k][2]
            k -= 1
        return extra.setdefault(v, len(spans) + len(extra))
    return unit


def tls_values(manifest, plan):
    """{value} of the manifest's TLS-valued keys (self_locate.TLS_KEYS) present in it, each proven to be a TLS field of
    its record's own routine fingerprint."""
    import self_locate
    out = set()
    by_rva = {fp.rva: fp for fp in plan.fingerprints}
    for record_path, keys in self_locate.TLS_KEYS.items():
        node = manifest
        for part in record_path.split('.'):
            node = node.get(part) if isinstance(node, dict) else None
        if not isinstance(node, dict):
            continue
        routines = [n for n in (node, *node.values()) if isinstance(n, dict) and {'rva', 'size'} <= n.keys()]
        fps = [by_rva[int(r['rva'], 16)] for r in routines if int(r['rva'], 16) in by_rva]
        if not fps:
            continue                   # no stable row needs this record: the stable adapter does not hold it
        proven = {f.value for fp in fps for f in fp.fields if f.kind == 'tls'}
        for key in keys:
            if key in node:
                value = int(node[key], 16)
                if value not in proven:
                    raise SystemExit(f'{manifest["build_id"]}: {record_path}.{key} = {node[key]} is no TLS field its '
                                     f'routine was proven to use ({sorted(hex(v) for v in proven) or "none"})')
                out.add(value)
    return out


def _shifted(manifest, unit):
    """A copy of the manifest with every address (the walk's rule, plus externals' targets) moved by 16 * (unit + 1), and
    every TLS-valued key (self_locate.TLS_KEYS) by TLS_SHIFT."""
    import self_locate
    out = copy.deepcopy(manifest)

    def move(node, key, path):
        v = int(node[key], 16)
        node[key] = hex(v + 16 * (unit(v) + 1))

    def walk(node, path):
        if isinstance(node, dict):
            for k, v in node.items():
                if k in self_locate.SKIP_KEYS:
                    continue
                if isinstance(v, str) and HEXLIT.fullmatch(v) and k != 'offset' and not k.endswith('mask') and \
                        int(v, 16) >= self_locate.FLOOR:
                    move(node, k, path)
                elif isinstance(v, (dict, list)):
                    walk(v, f'{path}.{k}')
        elif isinstance(node, list):
            for i, v in enumerate(node):
                if isinstance(v, str) and HEXLIT.fullmatch(v) and int(v, 16) >= self_locate.FLOOR:
                    move(node, i, path)
                else:
                    walk(v, f'{path}[{i}]')
    walk(out, '')
    # After the addresses: a TLS value or line moved this far would otherwise read as an address and move again.
    for record_path, keys in self_locate.LINE_KEYS.items():
        node = out
        for part in record_path.split('.'):
            node = node.get(part) if isinstance(node, dict) else None
        if isinstance(node, dict):
            for key in keys:
                if key in node:
                    node[key] = hex(int(node[key], 16) + LINE_SHIFT)
    for record_path, keys in self_locate.TLS_KEYS.items():
        node = out
        for part in record_path.split('.'):
            node = node.get(part) if isinstance(node, dict) else None
        if isinstance(node, dict):
            for key in keys:
                if key in node:
                    node[key] = hex(int(node[key], 16) + TLS_SHIFT)
    return out


def _byte_strings(manifest, plan):
    """[(site, original bytes, patched bytes or None)] of the strings the stable rows' sections hold that overlap a
    field of the fingerprint holding them."""
    import port_new_build
    sections = set()
    for name in manifest['stable']['features']:
        sections |= set(([name] if name in manifest else []) + port_new_build.FEATURE_SECTIONS.get(name, []))
    found = []

    def visit(node):
        if isinstance(node, dict):
            if isinstance(node.get('original'), str):
                site = node.get('site') or node.get('rva')
                if isinstance(site, str) and HEXLIT.fullmatch(site):
                    found.append((int(site, 16), bytes.fromhex(node['original']),
                                  bytes.fromhex(node['patched']) if isinstance(node.get('patched'), str) else None))
            for k, v in node.items():
                if k not in ('evidence', 'note'):
                    visit(v)
        elif isinstance(node, list):
            for v in node:
                visit(v)
    for s in sorted(sections - {'routines'}):
        if s in manifest:
            visit(manifest[s])
    out = []
    for site, original, patched in found:
        fp = next((fp for fp in plan.fingerprints if fp.rva <= site < fp.rva + fp.size), None)
        if fp is None:
            raise SystemExit(f'{site:#x}: a byte string in no fingerprint of the plan')
        at = site - fp.rva
        overlaps = any(f.offset < at + len(original) and at < f.offset + f.width for f in fp.fields)
        external = _external_fields(site, patched, fp) if patched is not None else []
        if overlaps or external:
            out.append((site, original, patched, tuple(external)))
    return list(dict.fromkeys(out))


def _external_fields(site, patched, fp):
    """The RIP displacements and branch targets in the patched bytes (decoded at the site) that reach outside the
    fingerprint holding the site: [(offset in the patch, width, instruction end in the patch, source target)]. Those
    bytes depend on where the target is; the rest of a patch, and a branch inside the routine, do not."""
    import capstone
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    cs.detail = True
    out, used = [], 0
    for ins in cs.disasm(patched, site):
        used += ins.size
        at, end = ins.address - site, ins.address - site + ins.size
        if 'rip' in ins.op_str and ins.disp_offset:
            target = ins.address + ins.size + int.from_bytes(ins.bytes[ins.disp_offset:ins.disp_offset + 4], 'little', signed=True)
            if not fp.rva <= target < fp.rva + fp.size:
                out.append((at + ins.disp_offset, 4, end, target))
        if ins.imm_size and (ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL)) and ins.operands and \
                ins.operands[0].type == capstone.x86.X86_OP_IMM:
            target = ins.operands[0].imm
            if not fp.rva <= target < fp.rva + fp.size:
                if ins.imm_size != 4:
                    raise SystemExit(f'{site:#x}: a patch branches out of its routine with a short jump')
                out.append((at + ins.imm_offset, 4, end, target))
    if used != len(patched):
        raise SystemExit(f'{site:#x}: the patched bytes do not decode whole')
    return out


def located_adapter(manifest, mask, plan, adapter_header):
    """The self-located adapter's C++ function text."""
    build = manifest['build_id']
    unit = _units(plan)
    ident, text_a = adapter_header(manifest, mask)
    _, text_b = adapter_header(_shifted(manifest, unit), mask)
    tls = tls_values(manifest, plan)
    import self_locate
    copied_lines = self_locate.line_fields(manifest, plan)
    ta, tb = list(TOKEN.finditer(text_a)), list(TOKEN.finditer(text_b))
    if len(ta) != len(tb):
        raise SystemExit(f'{build}: the shifted adapter has another shape ({len(ta)} tokens, {len(tb)})')
    needed = {v for row in plan.rows.values() for _, v in row['addresses']}
    spans = [(fp.rva, fp.rva + fp.size) for i, fp in enumerate(plan.fingerprints)
             if any(i in row['routines'] for row in plan.rows.values())]
    resolvable = lambda v: v in needed or any(b <= v < e for b, e in spans)
    pieces, last = [], 0
    for ma, mb in zip(ta, tb):
        a, b = ma.group(), mb.group()
        if a == b:
            continue
        if not (HEXLIT.fullmatch(a) and HEXLIT.fullmatch(b)):
            raise SystemExit(f'{build}: adapter token {a!r} differs as {b!r}: not an address literal')
        v = int(a, 16)
        if v in copied_lines and int(b, 16) == v + LINE_SHIFT:
            pieces += [text_a[last:ma.start()], f'r.line({a})']
            last = ma.end()
            continue
        if v in tls and int(b, 16) == v + TLS_SHIFT:
            pieces += [text_a[last:ma.start()], f'r.tls({a})']
            last = ma.end()
            continue
        if int(b, 16) != v + 16 * (unit(v) + 1):
            raise SystemExit(f'{build}: adapter value {a} is derived from two units (shifted to {b})')
        if not resolvable(v):
            raise SystemExit(f'{build}: adapter address {a} is in no row of the plan')
        pieces += [text_a[last:ma.start()], f'r.rva({a})']
        last = ma.end()
    text = ''.join(pieces) + text_a[last:]
    # Routine records, then any hash string left is unexplained.
    text = re.sub(r'r\.rva\((0x[0-9a-f]+)\),(\d+),"([0-9a-f]{64})"',
                  lambda m: f'r.rva({m[1]}),{m[2]},r.hash({m[1]},{m[2]})', text)
    exe = manifest['executable']
    head = f'"{build}",'
    if text.count(f'"{exe["sha256"]}"') != 1:
        raise SystemExit(f'{build}: the executable hash appears {text.count(exe["sha256"])} times')
    text = text.replace(f'"{exe["sha256"]}"', 'r.exe_sha256()')
    if re.search(r'"[0-9a-f]{64}"', text):
        raise SystemExit(f'{build}: a hash string the routine records do not explain: '
                         + re.search(r'"[0-9a-f]{64}"', text)[0])
    m = re.search(r'inline constexpr BuildAdapter ' + ident + r'\{\s*"([^"]*)","([^"]*)",r\.exe_sha256\(\),(\d+),(\d+),', text)
    if not m:
        raise SystemExit(f'{build}: the adapter literal does not start with its identity')
    label = f'an unknown game build, located from {m[2]}'
    text = (text[:m.start(1)] + f'located_from_{build}' + text[m.end(1):m.start(2)] + label + text[m.end(2):m.start(3)] +
            'r.image_size()' + text[m.end(3):m.start(4)] + 'r.image_timestamp()' + text[m.end(4):])
    # Byte strings over a field: read from the verified target.
    for site, original, patched, external in _byte_strings(manifest, plan):
        run = ','.join(f'0x{x:02x}' for x in original)
        if text.count(run) != 1:
            raise SystemExit(f'{build}: the original bytes at {site:#x} appear {text.count(run)} times in the adapter')
        text = text.replace(run, ','.join(f'r.byte({site:#x},{i})' for i in range(len(original))))
        if patched is not None:
            prun = ','.join(f'0x{x:02x}' for x in patched)
            if text.count(prun) != 1:
                raise SystemExit(f'{build}: the patched bytes at {site:#x} appear {text.count(prun)} times')
            items = [f'0x{x:02x}' for x in patched]
            for offset, width, end, target in external:
                for k in range(width):
                    items[offset + k] = f'r.relative_byte({site:#x},{end},{target:#x},{k})'
            text = text.replace(prun, ','.join(items))
    # Declarations: namespace-scope constants become the function's statics.
    body = text.split('namespace smt::adapters {', 1)[1].rsplit('}', 1)[0]
    body = body.replace('inline constexpr ', 'static const ')
    body = body.replace(f'static const BuildAdapter {ident}{{', 'static const BuildAdapter adapter{')
    lines = [f'// The {build} stable set on a build found by self-location (generated from its adapter; see above).',
             f'inline const BuildAdapter* located_{ident}(const self_locate::Relocator& r) {{']
    lines += ['    ' + line if line else line for line in body.strip('\n').split('\n')]
    lines += ['    return &adapter;', '}']
    return lines


def plan_tables(plan, manifest):
    """The plan's constant tables, prefixed with the build identifier."""
    import self_locate
    names = self_locate.routine_names(manifest)
    line_sites = [f'{{{old:#x},{rva:#x},{offset}}}' for old, sites in sorted(self_locate.line_fields(manifest, plan).items())
                  for rva, offset in sites]
    p = 'plan_' + plan.build
    fields, fps, strings, copies, slots, blocks = [], [], [], [], [], []
    for fp in plan.fingerprints:
        f0, s0, c0, l0, b0 = len(fields), len(strings), len(copies), len(slots), len(blocks)
        if len(fp.blocks) != (fp.size + 15) // 16:
            raise SystemExit(f'{plan.build}: fingerprint {fp.rva:#x} has {len(fp.blocks)} block hashes for {fp.size} bytes')
        blocks += [f'{b:#x}' for b in fp.blocks]
        for f in fp.fields:
            if not (0 <= f.value < 2 ** 32 and 0 <= f.offset < 2 ** 32 and 0 <= f.end < 2 ** 32):
                raise SystemExit(f'{plan.build}: fingerprint {fp.rva:#x} field at {f.offset:#x} holds {f.value:#x}, '
                                 'outside 32 bits')
        fields += [f'{{{f.offset},{f.width},{KIND[f.kind]},{f.end},{f.value:#x}}}' for f in fp.fields]
        strings += [f'{{{k},{h:#018x}ull}}' for k, h in sorted(fp.strings.items())]
        copies += [str(j) for j in fp.copies]
        slots += [f'{{{t},{k}}}' for t, k in fp.slots]
        fps.append(f'{{{fp.rva:#x},{fp.size},{fp.first_len},{fp.prefix:#018x}ull,{fp.full:#018x}ull,"{fp.sha}",'
                   f'{f0},{len(fp.fields)},{s0},{len(fp.strings)},{c0},{len(fp.copies)},{fp.copy_count},{l0},'
                   f'{len(fp.slots)},{b0}}}')
    tables, table_slots = [], []
    for t in plan.tables:
        tables.append(f'{{{t["start"]:#x},{len(table_slots)},{len(t["slots"])},'
                      f'{(t["rtti"] or 0):#018x}ull,{1 if t["rtti"] is not None else 0}}}')
        table_slots += [f'{s:#x}' for s in t['slots']]
    rows, row_routines, row_addresses, row_names = [], [], [], []
    import generate_build_adapters as gba
    for name, row in plan.rows.items():
        value = gba.FEATURES.get(name, 0)
        rows.append(f'{{"{name}",{value & gba.WORD_MASK:#x}ull,{value >> gba.WORD_BITS:#x}ull,{len(row_routines)},{len(row["routines"])},'
                    f'{len(row_addresses)},{len(row["addresses"])}}}')
        row_routines += [str(i) for i in row['routines']]
        row_names += ['"' + names.get(plan.fingerprints[i].rva, '')[:63] + '"' for i in row['routines']]
        row_addresses += [f'{v:#x}' for _, v in row['addresses']]

    def array(kind, name, items, per_line=8):
        out = [f'inline constexpr {kind} {p}_{name}[]={{']
        for k in range(0, len(items), per_line):
            out.append('    ' + ','.join(items[k:k + per_line]) + ',')
        if not items:
            out.append('    {}')
        out.append('};')
        return out
    lines = []
    lines += array('self_locate::Field', 'fields', fields)
    lines += array('self_locate::StringHash', 'strings', strings)
    lines += array('std::uint32_t', 'copies', copies or ['0'], 32)
    lines += array('self_locate::SlotRef', 'slots', slots or ['{}'])
    lines += array('std::uint32_t', 'blocks', blocks or ['0'], 16)
    lines += array('self_locate::Fingerprint', 'fingerprints', fps, 1)
    lines += array('std::uint32_t', 'table_slots', table_slots or ['0'], 16)
    lines += array('self_locate::Table', 'tables', tables, 1)
    lines += array('std::uint32_t', 'row_routines', row_routines or ['0'], 32)
    lines += array('std::uint32_t', 'row_addresses', row_addresses or ['0'], 16)
    lines += array('const char*', 'row_routine_names', row_names or ['""'], 4)
    lines += array('self_locate::LineSite', 'line_sites', line_sites or ['{}'], 4)
    lines.append(f'inline constexpr std::uint32_t {p}_line_site_count={len(line_sites)};')
    lines += array('self_locate::Row', 'rows', rows, 1)
    return lines


def header(manifests_with_masks, adapter_header):
    """The whole header text; the plans in the order given (the newest build first: the one tried first)."""
    lines = ['// Generated by tools/self_locate_header.py (tools/build.ps1 runs it) from research/builds/*/manifest.json and',
             '// self_locate.json.gz. Edit the reviewed manifest and rebuild the plan, never this file.',
             '#pragma once', '#include "../self_locate.hpp"', 'namespace smt::adapters {']
    entries = []
    for manifest, mask in manifests_with_masks:
        plan = load_plan(manifest['build_id'])
        if plan is None:
            continue
        if plan.exe_sha256 != manifest['executable']['sha256']:
            raise SystemExit(f'{manifest["build_id"]}: the plan was built from another executable')
        lines += plan_tables(plan, manifest)
        stable = gba_stable_mask(manifest)
        lines += located_adapter(manifest, stable, plan, adapter_header)
        p = 'plan_' + plan.build
        ident = 'build_' + plan.build
        entries.append(f'{{"{plan.build}",{p}_fingerprints,{len(plan.fingerprints)},{p}_fields,{p}_strings,{p}_copies,'
                       f'{p}_slots,{p}_blocks,{p}_tables,{len(plan.tables)},{p}_table_slots,{p}_rows,{len(plan.rows)},'
                       f'{p}_row_routines,{p}_row_addresses,{p}_row_routine_names,{p}_line_sites,{p}_line_site_count,'
                       f'&located_{ident}}}')
    lines.append('inline constexpr self_locate::Plan self_locate_plans[]={')
    lines += ['    ' + e + ',' for e in entries] or ['    {}']
    lines += ['};', f'inline constexpr std::size_t self_locate_plan_count={len(entries)};', '}']
    return '\n'.join(lines) + '\n'


def main():
    """Writes src/adapters/self_locate.generated.hpp: every reviewed build with a stable set and a plan, newest first."""
    import sys
    sys.path.insert(0, str(ROOT / 'tools'))
    import generate_build_adapters as gba
    builds = []
    for path in sorted((ROOT / 'research/builds').glob('*/manifest.json')):
        manifest, mask = gba.load(path)
        if 'stable' in manifest and load_plan(manifest['build_id']) is not None:
            builds.append((manifest, mask))
    builds.sort(key=lambda pair: tuple(int(x) for x in pair[0]['build_id'].split('_')[:3]), reverse=True)
    text = header(builds, gba.adapter_header)
    target = ROOT / 'src/adapters/self_locate.generated.hpp'
    if not target.exists() or target.read_text(encoding='utf-8') != text:
        target.write_text(text, encoding='utf-8', newline='\n')
    print(f'self-location: {len(builds)} plans, ' + ', '.join(m['build_id'] for m, _ in builds))


def gba_stable_mask(manifest):
    """The adapter mask of the build's stable set (both words), as generate_build_adapters builds it."""
    import generate_build_adapters as gba
    value = 0
    for name in manifest['stable']['features']:
        value |= gba.FEATURES[name]
    return value


if __name__ == '__main__':
    main()
