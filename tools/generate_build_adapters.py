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
                modifier_scratch=32, resource_scale=64, define_tuning=32768, fleet_trace=2048,
                weekly_ai=65536, fleet_parallel_grain=4096, combat_no_copy=8192,
                render_cap=16384, weekly_jobs=131072, research_cadence=256)
# Routines each feature hooks or validates before any code is modified.
NEEDS = dict(byte_compare=['byte_compare'], string_equal=['byte_compare', 'string_equal'],
             economic_batch=['economic_container_pass'], task_context=['task_context_getter'],
             task_trace=['economic_container_pass'], modifier_scratch=['modifier_scratch_getter'],
             resource_scale=['resource_scale'], define_tuning=[], fleet_trace=[], weekly_ai=[],
             fleet_parallel_grain=[], combat_no_copy=[], render_cap=[], weekly_jobs=[], research_cadence=[])
ROUTINES = ('byte_compare', 'string_equal', 'economic_container_pass', 'task_context_getter',
            'modifier_scratch_getter', 'resource_scale', 'multiplayer_flag')
# Build-level guard, not a feature: the engine's own is_multiplayer evaluator. Parallel features (bit 128 and up)
# are available only on a build that has it, because the DLL refuses parallel work in a multiplayer session.
GUARD = 'multiplayer_flag'
PARALLEL_FEATURES_FROM = 128
# Features at or above PARALLEL_FEATURES_FROM that split no work, so they need no multiplayer guard.
SERIAL_FEATURES = ('define_tuning', 'fleet_trace', 'render_cap')
# Code patches (Balthazar): features whose only effect is a reviewed in-place patch (src/code_patch.hpp).
CODE_PATCH_FEATURES = ('fleet_parallel_grain', 'combat_no_copy')
CODE_PATCH_MAX_BYTES = 16
DEFINE_KINDS = ('int32', 'fixed64')
TRACE_IDS = (1, 2, 3, 4, 5, 6, 7)
RANGE_TRACE_ID = 6
# Fleet trace (Balthazar): ids 101.. in order, at most FLEET_TRACE_CAPACITY (src/fleet_trace.hpp), one-argument kernels.
FLEET_TRACE_FIRST_ID = 101
FLEET_TRACE_CAPACITY = 16
FLEET_TRACE_ABIS = ('state', 'callable')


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


def check_defines(build, defines):
    """Tuned defines: each has a 29-byte registration thunk, an aligned global, a kind and two distinct values."""
    for kind in DEFINE_KINDS:
        check_routine(f'{build}.defines.readers.{kind}', dict(defines['readers'][kind], externals=[]))
    names, globals_ = set(), set()
    for value in defines['values']:
        what = f'{build}.defines.{value["name"]}'
        if not re.fullmatch(r'[A-Z][A-Z0-9_]*', value['name']) or not re.fullmatch(r'N[A-Za-z]+', value['section']):
            raise SystemExit(f'{what}: name and section must be engine define identifiers')
        check_routine(f'{what}.thunk', dict(value['thunk'], externals=[]))
        if value['thunk']['size'] != 29:
            raise SystemExit(f'{what}: a registration thunk is 29 bytes')
        if value['kind'] not in DEFINE_KINDS:
            raise SystemExit(f'{what}: kind must be one of {DEFINE_KINDS}')
        global_rva = hexnum(value['global_rva'], f'{what}.global_rva')
        if global_rva % (4 if value['kind'] == 'int32' else 8):
            raise SystemExit(f'{what}: global must be naturally aligned')
        limit = 2**31 if value['kind'] == 'int32' else 2**63
        for field in ('vanilla', 'tuned'):
            if not isinstance(value[field], int) or not -limit <= value[field] < limit:
                raise SystemExit(f'{what}.{field} must be an integer that fits the kind')
        if value['vanilla'] == value['tuned']:
            raise SystemExit(f'{what}: tuned value equals vanilla')
        if value['name'] in names or global_rva in globals_:
            raise SystemExit(f'{what}: duplicate define or global')
        names.add(value['name'])
        globals_.add(global_rva)


# Weekly AI (Melchior): reviewed routines and the fields the gate reads; tools/extract_weekly_ai_fixtures.py checks
# the same fields against the instructions.
WEEKLY_AI_ROUTINES = ('planner', 'country_update', 'date_helpers', 'is_ai_evaluator', 'country_ai_constructor',
                      'at_war_evaluator')
WEEKLY_AI_RVAS = ('day_of_week_rva', 'absolute_day_rva', 'game_state_global_rva', 'country_registry_global_rva',
                  'country_ai_vtable_rva')
WEEKLY_AI_OFFSETS = ('date_offset', 'registry_entries_offset', 'registry_count_offset', 'registry_entry_object_offset',
                     'country_id_offset', 'human_players_offset', 'ai_country_offset', 'at_war_offset')


def check_weekly_ai(build, weekly):
    for name in WEEKLY_AI_ROUTINES:
        check_routine(f'{build}.weekly_ai.{name}', weekly[name])
    for key in WEEKLY_AI_RVAS + WEEKLY_AI_OFFSETS:
        hexnum(weekly[key], f'{build}.weekly_ai.{key}')
    for key in ('date_epoch', 'hours_per_day', 'registry_entry_stride', 'cadence_days'):
        if not isinstance(weekly[key], int) or not 0 < weekly[key] < 2**31:
            raise SystemExit(f'{build}.weekly_ai.{key} must be a positive integer')
    if not 2 <= weekly['cadence_days'] <= 30:
        raise SystemExit(f'{build}.weekly_ai.cadence_days must be 2 to 30 days')
    planner = weekly['planner']['rva']
    if [e['target'] for e in weekly['country_update']['externals'] if e['kind'] == 'jump'] != [planner]:
        raise SystemExit(f'{build}.weekly_ai: the country update must tail-call the planner')


def weekly_ai_literal(manifest, mask):
    if not mask & FEATURES['weekly_ai']:
        return '{}'
    w = manifest['weekly_ai']
    routine = lambda r: f'{{{r["rva"]},{r["size"]},"{r["sha256"]}"}}'
    return ('{' + ','.join([routine(w['planner']), routine(w['country_update']), routine(w['date_helpers']),
                            w['day_of_week_rva'], w['absolute_day_rva'], w['game_state_global_rva'], w['date_offset'],
                            str(w['date_epoch']), str(w['hours_per_day']), w['country_registry_global_rva'],
                            w['registry_entries_offset'], w['registry_count_offset'], str(w['registry_entry_stride']),
                            w['registry_entry_object_offset'], w['country_id_offset'], w['human_players_offset'],
                            w['ai_country_offset'], w['country_ai_vtable_rva'], str(w['cadence_days']),
                            routine(w['at_war_evaluator']), w['at_war_offset']]) + '}')


# Weekly jobs (Melchior): the daily job pass the DLL filters, the driver it calls, the host resolver, and the fields
# from a colony id to its owner; tools/extract_weekly_ai_fixtures.py checks them against the instructions.
WEEKLY_JOBS_ROUTINES = ('daily_jobs', 'job_driver', 'host_resolver')
WEEKLY_JOBS_OFFSETS = ('manager_ids_offset', 'manager_count_offset', 'colony_id_offset', 'colony_host_offset',
                       'owner_slot_offset')
WEEKLY_JOBS_STAND_IN = 0x40  # WeeklyJobsLayout::stand_in_size


def check_weekly_jobs(build, jobs, manifest):
    if 'weekly_ai' not in manifest:
        raise SystemExit(f'{build}.weekly_jobs: needs the weekly_ai section (its predicate and registry layout)')
    for name in WEEKLY_JOBS_ROUTINES:
        check_routine(f'{build}.weekly_jobs.{name}', jobs[name])
    for key in WEEKLY_JOBS_OFFSETS + ('colony_registry_global_rva',):
        hexnum(jobs[key], f'{build}.weekly_jobs.{key}')
    ids, count = hexnum(jobs['manager_ids_offset'], 'ids'), hexnum(jobs['manager_count_offset'], 'count')
    if ids % 8 or count % 4 or ids + 8 > WEEKLY_JOBS_STAND_IN or count + 4 > WEEKLY_JOBS_STAND_IN or ids < count + 4 and count < ids + 8:
        raise SystemExit(f'{build}.weekly_jobs: the id list and count must be aligned, apart, and fit the stand-in')
    if hexnum(jobs['owner_slot_offset'], 'owner_slot_offset') % 8:
        raise SystemExit(f'{build}.weekly_jobs: the owner getter is an 8-byte vtable slot')
    if len(jobs['hosts']) != 2:
        raise SystemExit(f'{build}.weekly_jobs: two host registries (type 0, every other type)')
    for i, host in enumerate(jobs['hosts']):
        for key in ('registry_global_rva', 'id_offset', 'interface_offset'):
            hexnum(host[key], f'{build}.weekly_jobs.hosts[{i}].{key}')
    calls = {e['target'] for e in jobs['daily_jobs']['externals'] if e['kind'] in ('call', 'jump')}
    if calls != {jobs['job_driver']['rva']}:
        raise SystemExit(f'{build}.weekly_jobs: the daily pass must call the job driver and nothing else')


def weekly_jobs_literal(manifest, mask):
    if not mask & FEATURES['weekly_jobs']:
        return '{}'
    j = manifest['weekly_jobs']
    routine = lambda r: f'{{{r["rva"]},{r["size"]},"{r["sha256"]}"}}'
    host = lambda h: f'{{{h["registry_global_rva"]},{h["id_offset"]},{h["interface_offset"]}}}'
    return ('{' + ','.join([routine(j['daily_jobs']), routine(j['job_driver']), routine(j['host_resolver']),
                            j['manager_ids_offset'], j['manager_count_offset'], j['colony_registry_global_rva'],
                            j['colony_id_offset'], j['colony_host_offset'],
                            '{' + ','.join(host(h) for h in j['hosts']) + '}', j['owner_slot_offset']]) + '}')


# Research cadence (Caspar): the modifier routine the DLL caches, its daily caller chain and the two offsets that tie
# a research status to its country; tools/verify_research_cadence.py checks them against the instructions.
RESEARCH_CADENCE_ROUTINES = ('modifier', 'gain', 'daily_update')


def check_research_cadence(build, research, manifest, mask):
    if not mask & FEATURES['weekly_ai']:
        raise SystemExit(f'{build}.research_cadence: needs weekly AI qualified (its predicate, date and country fields)')
    for name in RESEARCH_CADENCE_ROUTINES:
        check_routine(f'{build}.research_cadence.{name}', research[name])
    if len({research[name]['rva'] for name in RESEARCH_CADENCE_ROUTINES}) != len(RESEARCH_CADENCE_ROUTINES):
        raise SystemExit(f'{build}.research_cadence: the three routines must differ')
    owner = hexnum(research['owner_offset'], f'{build}.research_cadence.owner_offset')
    status = hexnum(research['status_offset'], f'{build}.research_cadence.status_offset')
    if owner % 8 or status % 8 or not status:
        raise SystemExit(f'{build}.research_cadence: the owner pointer and the embedded status must be 8-byte aligned')
    if research['categories'] != 3:
        raise SystemExit(f'{build}.research_cadence: the DLL keeps three research categories')
    calls = lambda name, target: [e for e in research[name]['externals'] if e['kind'] == 'call' and e['target'] == target]
    if len(calls('gain', research['modifier']['rva'])) != 1 or \
            len(calls('daily_update', research['gain']['rva'])) != research['categories']:
        raise SystemExit(f'{build}.research_cadence: the daily update must call the gain routine once per category, '
                         'and the gain routine the modifier once')
    for key in ('array_new_rva', 'country_call_rva'):
        hexnum(research['evidence'][key], f'{build}.research_cadence.evidence.{key}')


def research_cadence_literal(manifest, mask):
    if not mask & FEATURES['research_cadence']:
        return '{}'
    r = manifest['research_cadence']
    routine = lambda x: f'{{{x["rva"]},{x["size"]},"{x["sha256"]}"}}'
    return ('{' + ','.join([routine(r['modifier']), routine(r['gain']), routine(r['daily_update']),
                            r['owner_offset'], r['status_offset'], str(r['categories'])]) + '}')


def check_fleet_trace(build, fleet):
    targets = fleet['targets']
    if not 0 < len(targets) <= FLEET_TRACE_CAPACITY:
        raise SystemExit(f'{build}: fleet_trace lists 1 to {FLEET_TRACE_CAPACITY} kernels')
    if [t['id'] for t in targets] != list(range(FLEET_TRACE_FIRST_ID, FLEET_TRACE_FIRST_ID + len(targets))):
        raise SystemExit(f'{build}: fleet_trace ids must run from {FLEET_TRACE_FIRST_ID} in order')
    rvas = set()
    for target in targets:
        check_routine(f'{build}.fleet_trace.{target["name"]}', target)
        if target['abi'] not in FLEET_TRACE_ABIS or target['arguments'] != 1:
            raise SystemExit(f'{build}: fleet_trace {target["name"]} needs one argument and an abi in {FLEET_TRACE_ABIS}')
        if any(e['kind'] == 'jump' for e in target['externals']):
            raise SystemExit(f'{build}: fleet_trace {target["name"]} must have its own body, not forward')
        if target['rva'] in rvas:
            raise SystemExit(f'{build}: fleet_trace {target["name"]} duplicates a kernel')
        rvas.add(target['rva'])


def check_code_patches(build, patches, mask):
    """Each patch: one patch feature, a site inside its reviewed routine, equal-length distinct byte images.
    Every qualified patch feature has at least one patch, and no patch names an unqualified feature."""
    if not patches:
        raise SystemExit(f'{build}: code_patches is empty')
    names, sites = set(), []
    for patch in patches:
        what = f'{build}.code_patches.{patch["name"]}'
        if patch['feature'] not in CODE_PATCH_FEATURES:
            raise SystemExit(f'{what}: feature must be one of {CODE_PATCH_FEATURES}')
        if not mask & FEATURES[patch['feature']]:
            raise SystemExit(f'{what}: its feature is not qualified for this build')
        check_routine(what, patch['routine'])
        start, size = int(patch['routine']['rva'], 16), patch['routine']['size']
        site = hexnum(patch['site'], f'{what}.site')
        for key in ('original', 'patched'):
            if not re.fullmatch(r'(?:[0-9a-f]{2})+', patch[key]):
                raise SystemExit(f'{what}.{key} must be lowercase hex bytes')
        length = len(patch['original']) // 2
        if len(patch['patched']) // 2 != length or not 0 < length <= CODE_PATCH_MAX_BYTES:
            raise SystemExit(f'{what}: original and patched must be 1 to {CODE_PATCH_MAX_BYTES} bytes, the same length')
        if patch['original'] == patch['patched']:
            raise SystemExit(f'{what}: patched equals original')
        if not start <= site <= start + size - length:
            raise SystemExit(f'{what}: site outside its routine')
        if patch['name'] in names or any(s < site + length and site < s + n for s, n in sites):
            raise SystemExit(f'{what}: duplicate name or overlapping site')
        names.add(patch['name'])
        sites.append((site, length))
    for feature in CODE_PATCH_FEATURES:
        if mask & FEATURES[feature] and not any(p['feature'] == feature for p in patches):
            raise SystemExit(f'{build}.{feature}: qualified without a code patch')


def code_patch_literal(ident, manifest, mask, lines):
    """Appends the patch table to `lines`; returns the adapter fields (pointer, count)."""
    if not any(mask & FEATURES[f] for f in CODE_PATCH_FEATURES):
        return 'nullptr,0'
    patches = manifest['code_patches']
    as_bytes = lambda h: '{' + ','.join(f'0x{h[i:i + 2]}' for i in range(0, len(h), 2)) + '}'
    lines.append(f'inline constexpr CodePatch {ident}_code_patches[]={{')
    for p in patches:
        r = p['routine']
        lines.append(f'    {{{FEATURES[p["feature"]]},"{p["name"]}",{{{r["rva"]},{r["size"]},"{r["sha256"]}"}},{p["site"]},'
                     f'{len(p["original"]) // 2},{as_bytes(p["original"])},{as_bytes(p["patched"])}}},')
    lines.append('};')
    return f'{ident}_code_patches,{len(patches)}'


def check_render_cap(build, cap):
    """RenderFrame and the micro update, reviewed; a sane frame cap and running window."""
    for name in ('render_frame', 'micro_update'):
        check_routine(f'{build}.render_cap.{name}', cap[name])
    if cap['render_frame']['rva'] == cap['micro_update']['rva']:
        raise SystemExit(f'{build}.render_cap: the two routines must differ')
    if not isinstance(cap['call_sites'], int) or cap['call_sites'] < 5:
        raise SystemExit(f'{build}.render_cap: RenderFrame needs at least 5 agreeing call sites')
    if not isinstance(cap['max_fps'], int) or not 1 <= cap['max_fps'] <= 240:
        raise SystemExit(f'{build}.render_cap.max_fps must be 1 to 240')
    if not isinstance(cap['running_window_ms'], int) or not 50 <= cap['running_window_ms'] <= 5000:
        raise SystemExit(f'{build}.render_cap.running_window_ms must be 50 to 5000')


def render_cap_literal(manifest, mask):
    if not mask & FEATURES['render_cap']:
        return '{}'
    c = manifest['render_cap']
    routine = lambda r: f'{{{r["rva"]},{r["size"]},"{r["sha256"]}"}}'
    return (f'{{{routine(c["render_frame"])},{routine(c["micro_update"])},{c["call_sites"]},{c["max_fps"]},'
            f'{c["running_window_ms"]}}}')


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
    if mask & FEATURES['define_tuning']:
        check_defines(build, manifest['defines'])
    elif 'defines' in manifest:
        raise SystemExit(f'{build}: define data present while define tuning is not qualified')
    if mask & FEATURES['fleet_trace']:
        check_fleet_trace(build, manifest['fleet_trace'])
    elif 'fleet_trace' in manifest:
        raise SystemExit(f'{build}: fleet trace data present while fleet tracing is not qualified')
    if 'weekly_ai' in manifest:
        check_weekly_ai(build, manifest['weekly_ai'])
    elif mask & FEATURES['weekly_ai']:
        raise SystemExit(f'{build}: weekly AI qualified without its weekly_ai section')
    if mask & FEATURES['weekly_jobs']:
        check_weekly_jobs(build, manifest['weekly_jobs'], manifest)
    elif 'weekly_jobs' in manifest:
        raise SystemExit(f'{build}: weekly jobs data present while weekly jobs is not qualified')
    if any(mask & FEATURES[f] for f in CODE_PATCH_FEATURES):
        check_code_patches(build, manifest['code_patches'], mask)
    elif 'code_patches' in manifest:
        raise SystemExit(f'{build}: code patch data present while no code patch feature is qualified')
    if mask & FEATURES['render_cap']:
        check_render_cap(build, manifest['render_cap'])
    elif 'render_cap' in manifest:
        raise SystemExit(f'{build}: render cap data present while the render cap is not qualified')
    if mask & FEATURES['research_cadence']:
        check_research_cadence(build, manifest['research_cadence'], manifest, mask)
    elif 'research_cadence' in manifest:
        raise SystemExit(f'{build}: research cadence data present while research cadence is not qualified')
    if GUARD in manifest['routines']:
        guard = manifest['routines'][GUARD]
        global_rva = hexnum(guard['global_rva'], f'{build} {GUARD}.global_rva')
        hexnum(guard['flag_offset'], f'{build} {GUARD}.flag_offset')
        rips = [e for e in guard['externals'] if e['kind'] == 'rip']
        if len(rips) != 1 or guard['externals'] != rips or int(rips[0]['target'], 16) != global_rva:
            raise SystemExit(f'{build}: {GUARD} must have exactly one external, a RIP load of global_rva')
    elif mask & ~sum(FEATURES[f] for f in SERIAL_FEATURES) >= PARALLEL_FEATURES_FROM:
        raise SystemExit(f'{build}: parallel features need the {GUARD} guard routine')
    return manifest, mask


def routine_literal(manifest, name, mask):
    """A routine the build actually uses, or an empty entry when no qualified feature needs it."""
    used = any(mask & FEATURES[f] and name in NEEDS[f] for f in FEATURES)
    if not used:
        return '{}'
    r = manifest['routines'][name]
    return f'{{{r["rva"]},{r["size"]},"{r["sha256"]}"}}'


def guard_literal(manifest):
    """The multiplayer guard, or an empty one when the build has none (it then offers no parallel feature)."""
    guard = manifest['routines'].get(GUARD)
    if not guard:
        return '{}'
    return (f'{{{{{guard["rva"]},{guard["size"]},"{guard["sha256"]}"}},'
            f'{guard["global_rva"]},{guard["flag_offset"]}}}')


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
    defines, define_count, readers = 'nullptr', 0, '{}'
    if mask & FEATURES['define_tuning']:
        values = manifest['defines']['values']
        kind = dict(int32='DefineKind::int32', fixed64='DefineKind::fixed64')
        lines.append(f'inline constexpr DefineTuning {ident}_defines[]={{')
        lines += [f'    {{"{v["name"]}",{{{v["thunk"]["rva"]},{v["thunk"]["size"]},"{v["thunk"]["sha256"]}"}},'
                  f'{v["global_rva"]},{kind[v["kind"]]},{v["vanilla"]},{v["tuned"]}}},' for v in values]
        lines.append('};')
        defines, define_count = f'{ident}_defines', len(values)
        r = manifest['defines']['readers']
        readers = '{' + ','.join(f'{{{r[k]["rva"]},{r[k]["size"]},"{r[k]["sha256"]}"}}' for k in DEFINE_KINDS) + '}'
    fleet_traces, fleet_trace_count = 'nullptr', 0
    if mask & FEATURES['fleet_trace']:
        targets = manifest['fleet_trace']['targets']
        lines.append(f'inline constexpr FleetTraceTarget {ident}_fleet_traces[]={{')
        lines += [f'    {{{t["id"]},"{t["name"]}",{t["rva"]},{t["size"]},"{t["sha256"]}",{FLEET_TRACE_ABIS.index(t["abi"])}}},'
                  for t in targets]
        lines.append('};')
        fleet_traces, fleet_trace_count = f'{ident}_fleet_traces', len(targets)
    code_patches = code_patch_literal(ident, manifest, mask, lines)
    lines += [f'inline constexpr BuildAdapter {ident}{{',
              f'    "{build}","{manifest["game_label"]}","{identity["sha256"]}",{identity["image_size"]},{identity["timestamp"]},',
              f'    {mask},',
              f'    {routine_literal(manifest, "byte_compare", mask)},',
              f'    {routine_literal(manifest, "string_equal", mask)},',
              f'    {routine_literal(manifest, "economic_container_pass", mask)},{economic_callback},',
              f'    {routine_literal(manifest, "task_context_getter", mask)},{{{flags},{pointer}}},',
              f'    {routine_literal(manifest, "modifier_scratch_getter", mask)},{scratch_layout},',
              f'    {routine_literal(manifest, "resource_scale", mask)},',
              f'    {trace_targets},{trace_dependencies},{trace_counts},{flush},',
              f'    {guard_literal(manifest)},',
              f'    {defines},{define_count},{readers},',
              f'    {fleet_traces},{fleet_trace_count},',
              f'    {weekly_ai_literal(manifest, mask)},',
              f'    {code_patches},',
              f'    {render_cap_literal(manifest, mask)},',
              f'    {weekly_jobs_literal(manifest, mask)},',
              f'    {research_cadence_literal(manifest, mask)}',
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
