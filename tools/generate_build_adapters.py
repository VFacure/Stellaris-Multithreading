"""Generate the C++ build adapters from the reviewed manifests in research/builds/. Static only.

Each manifest is written by a reviewer; this generator validates it and copies it into C++. A feature is
compiled in as available only when its manifest state is one of the qualified states below. The generator
never approves an address: discovery tools write reports, never manifests.

    python tools/generate_build_adapters.py          writes src/adapters/<build-id>/adapter.generated.hpp
                                                     and src/adapters/build_adapters.generated.hpp
"""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILDS = ROOT / 'research' / 'builds'
ADAPTERS = ROOT / 'src' / 'adapters'
QUALIFIED = ('contract reviewed', 'standalone passed', 'runtime passed', 'performance accepted')
STATES = QUALIFIED + ('discovered', 'disabled')
FEATURES = dict(byte_compare=1, string_equal=2, economic_batch=4, task_context=8, task_trace=16,
                modifier_scratch=32, resource_scale=64)
# Routines each feature hooks or validates before any code is modified.
NEEDS = dict(byte_compare=['byte_compare'], string_equal=['byte_compare', 'string_equal'],
             economic_batch=['economic_container_pass'], task_context=['task_context_getter'],
             task_trace=['economic_container_pass'], modifier_scratch=['modifier_scratch_getter'],
             resource_scale=['resource_scale'])
ROUTINES = ('byte_compare', 'string_equal', 'economic_container_pass', 'task_context_getter',
            'modifier_scratch_getter', 'resource_scale')
TRACE_IDS = (1, 2, 3, 4, 5, 6, 7)
RANGE_TRACE_ID = 6


def hexnum(value, what):
    if not isinstance(value, str) or not re.fullmatch(r'0x[0-9a-f]+', value):
        raise SystemExit(f'{what}: expected a lowercase hex string, found {value!r}')
    return int(value, 16)


def check_routine(name, routine):
    hexnum(routine['rva'], f'{name}.rva')
    if not isinstance(routine['size'], int) or routine['size'] <= 0:
        raise SystemExit(f'{name}.size must be a positive integer')
    if not re.fullmatch(r'[0-9a-f]{64}', routine['sha256']):
        raise SystemExit(f'{name}.sha256 must be 64 lowercase hex characters')
    for external in routine['externals']:
        if external['kind'] not in ('call', 'jump', 'rip', 'gs'):
            raise SystemExit(f'{name}: unknown external kind {external["kind"]!r}')
        if hexnum(external['offset'], f'{name} external offset') >= routine['size']:
            raise SystemExit(f'{name}: external offset outside the routine')
        hexnum(external['target'], f'{name} external target')


def trace_body(build, target, dependencies):
    """Index of the dependency a forwarding entry jumps to, or -1. A forwarding entry has one external: the jump."""
    jumps = [e for e in target['externals'] if e['kind'] == 'jump']
    if not jumps:
        return -1
    if len(target['externals']) != 1:
        raise SystemExit(f'{build}: forwarding trace target {target["name"]} must have the jump as its only external')
    matches = [i for i, d in enumerate(dependencies) if d['rva'] == jumps[0]['target']]
    if len(matches) != 1:
        raise SystemExit(f'{build}: trace target {target["name"]} forwards to no reviewed dependency')
    return matches[0]


def load(path):
    manifest = json.loads(path.read_text(encoding='utf-8'))
    build = manifest['build_id']
    if manifest.get('schema') != 1 or path.parent.name != build:
        raise SystemExit(f'{path}: schema must be 1 and the folder must be named after build_id')
    identity = manifest['executable']
    if not re.fullmatch(r'[0-9a-f]{64}', identity['sha256']) or not build.endswith('_' + identity['sha256'][:8]):
        raise SystemExit(f'{build}: build_id must end with the executable hash prefix')
    if set(manifest['features']) != set(FEATURES):
        raise SystemExit(f'{build}: features must list exactly {sorted(FEATURES)}')
    for name, routine in manifest['routines'].items():
        if name not in ROUTINES:
            raise SystemExit(f'{build}: unknown routine {name}')
        check_routine(f'{build}.{name}', routine)
    mask = 0
    for feature, entry in manifest['features'].items():
        if entry['bit'] != FEATURES[feature] or entry['state'] not in STATES:
            raise SystemExit(f'{build}.{feature}: wrong bit or unknown state {entry["state"]!r}')
        if entry['state'] in QUALIFIED:
            missing = [r for r in NEEDS[feature] if r not in manifest['routines']]
            if missing:
                raise SystemExit(f'{build}.{feature}: qualified without routines {missing}')
            mask |= entry['bit']
    if mask & FEATURES['economic_batch']:
        hexnum(manifest['routines']['economic_container_pass']['callback_rva'], f'{build} callback_rva')
    if mask & FEATURES['task_context']:
        context = manifest['routines']['task_context_getter']
        if hexnum(context['pointer_offset'], 'pointer_offset') % 8 or hexnum(context['flags_offset'], 'flags_offset') % 4:
            raise SystemExit(f'{build}: task-context offsets must be naturally aligned')
    if mask & FEATURES['modifier_scratch']:
        scratch = manifest['routines']['modifier_scratch_getter']
        if hexnum(scratch['flags_offset'], 'flags_offset') % 4 or hexnum(scratch['entries_offset'], 'entries_offset') % 8:
            raise SystemExit(f'{build}: modifier-scratch offsets must be naturally aligned')
        if not isinstance(scratch['inline_count'], int) or not 0 < scratch['inline_count'] < 4096:
            raise SystemExit(f'{build}: modifier-scratch inline_count must be a small positive integer')
    if mask & FEATURES['task_trace']:
        trace = manifest['trace']
        if tuple(t['id'] for t in trace['targets']) != TRACE_IDS:
            raise SystemExit(f'{build}: trace targets must be ids {TRACE_IDS} in order')
        for target in trace['targets'] + trace['dependencies']:
            check_routine(f'{build}.trace.{target["name"]}', target)
        for target in trace['targets']:
            if target['arguments'] != (2 if target['id'] == RANGE_TRACE_ID else 1):
                raise SystemExit(f'{build}: trace target {target["id"]} has the wrong argument count')
        bodies = [trace_body(build, target, trace['dependencies']) for target in trace['targets']]
        if sorted(b for b in bodies if b >= 0) != list(range(len(trace['dependencies']))):
            raise SystemExit(f'{build}: every trace dependency must be the body of exactly one forwarding entry')
        gates = [hexnum(trace['flush_gates'][k], f'flush_gates.{k}') for k in ('disabled', 'busy', 'pending')]
        if len(set(gates)) != 3:
            raise SystemExit(f'{build}: flush gate flags must be distinct bytes')
        economic = manifest['routines']['economic_container_pass']
        if {k: trace['targets'][0][k] for k in ('rva', 'size', 'sha256')} != {k: economic[k] for k in ('rva', 'size', 'sha256')}:
            raise SystemExit(f'{build}: trace target 1 must be the economic wrapper')
    elif 'trace' in manifest:
        raise SystemExit(f'{build}: trace data present while task tracing is not qualified')
    return manifest, mask


def routine_literal(manifest, name, mask):
    """A routine the build actually uses, or an empty entry when no qualified feature needs it."""
    used = any(mask & FEATURES[f] and name in NEEDS[f] for f in FEATURES)
    if not used:
        return '{}'
    r = manifest['routines'][name]
    return f'{{{r["rva"]},{r["size"]},"{r["sha256"]}"}}'


def adapter_header(manifest, mask):
    build = manifest['build_id']
    ident = 'build_' + build
    identity = manifest['executable']
    lines = [f'// Generated by tools/generate_build_adapters.py from research/builds/{build}/manifest.json.',
             '// Edit the reviewed manifest, never this file.', '#pragma once', '#include "../../build_adapter.hpp"',
             'namespace smt::adapters {']
    trace_targets = trace_dependencies = 'nullptr'
    trace_counts = '0,0'
    flush = '{}'
    if mask & FEATURES['task_trace']:
        trace = manifest['trace']
        lines.append(f'inline constexpr TraceTarget {ident}_trace_targets[]={{')
        lines += [f'    {{{t["id"]},"{t["name"]}",{t["rva"]},{t["size"]},"{t["sha256"]}",'
                  f'{trace_body(build, t, trace["dependencies"])}}},' for t in trace['targets']]
        lines += ['};', f'inline constexpr TraceTarget {ident}_trace_dependencies[]={{']
        lines += [f'    {{0,"{t["name"]}",{t["rva"]},{t["size"]},"{t["sha256"]}",-1}},' for t in trace['dependencies']]
        lines.append('};')
        trace_targets, trace_dependencies = f'{ident}_trace_targets', f'{ident}_trace_dependencies'
        trace_counts = f'{len(trace["targets"])},{len(trace["dependencies"])}'
        gates = trace['flush_gates']
        flush = f'{{{gates["disabled"]},{gates["busy"]},{gates["pending"]}}}'
    economic_callback = manifest['routines']['economic_container_pass']['callback_rva'] if mask & FEATURES['economic_batch'] else '0'
    context = manifest['routines'].get('task_context_getter', {})
    flags, pointer = (context['flags_offset'], context['pointer_offset']) if mask & FEATURES['task_context'] else ('0', '0')
    scratch = manifest['routines'].get('modifier_scratch_getter', {})
    scratch_layout = (f'{{{scratch["flags_offset"]},{scratch["entries_offset"]},{scratch["inline_count"]}}}'
                      if mask & FEATURES['modifier_scratch'] else '{}')
    lines += [f'inline constexpr BuildAdapter {ident}{{',
              f'    "{build}","{manifest["game_label"]}","{identity["sha256"]}",{identity["image_size"]},{identity["timestamp"]},',
              f'    {mask},',
              f'    {routine_literal(manifest, "byte_compare", mask)},',
              f'    {routine_literal(manifest, "string_equal", mask)},',
              f'    {routine_literal(manifest, "economic_container_pass", mask)},{economic_callback},',
              f'    {routine_literal(manifest, "task_context_getter", mask)},{{{flags},{pointer}}},',
              f'    {routine_literal(manifest, "modifier_scratch_getter", mask)},{scratch_layout},',
              f'    {routine_literal(manifest, "resource_scale", mask)},',
              f'    {trace_targets},{trace_dependencies},{trace_counts},{flush}',
              '};', '}']
    return ident, '\n'.join(lines) + '\n'


def main():
    manifests = sorted(BUILDS.glob('*/manifest.json'))
    if not manifests:
        raise SystemExit('No reviewed manifests in research/builds')
    index = ['// Generated by tools/generate_build_adapters.py. Every supported executable, by exact SHA-256.',
             '#pragma once']
    names = []
    seen = set()
    for path in manifests:
        manifest, mask = load(path)
        if manifest['executable']['sha256'] in seen:
            raise SystemExit(f'Duplicate executable hash in {path}')
        seen.add(manifest['executable']['sha256'])
        ident, text = adapter_header(manifest, mask)
        target = ADAPTERS / manifest['build_id'] / 'adapter.generated.hpp'
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding='utf-8', newline='\n')
        index.append(f'#include "{manifest["build_id"]}/adapter.generated.hpp"')
        names.append(f'&adapters::{ident}')
        print(f'{manifest["build_id"]}: features {mask}')
    index += ['namespace smt {', f'inline constexpr const BuildAdapter* supported_builds[]={{{",".join(names)}}};', '}']
    (ADAPTERS / 'build_adapters.generated.hpp').write_text('\n'.join(index) + '\n', encoding='utf-8', newline='\n')


if __name__ == '__main__':
    main()
