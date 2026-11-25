"""Turn a late-game profiling capture into a ranked hotspot list.

Inputs, both produced by the steps in PROFILING.md:

- a sampler capture from ``smt_sample.exe`` (JSON lines: module, thread, sample and end records);
- optionally, a task trace from ``capture_task_trace.py`` (feature 16), for exact span times.

The report attributes sampled CPU cycles to engine phases (modifier update, economy, pathfinding, AI) and to the
routines the build manifest names, ranks the hottest functions, summarises modifier flushes and worker-pass balance
from the trace, and ranks the backlog tasks by the share of measured time they target.

It reads files only. It never starts, injects into or reads from a running game.
"""
import argparse
import bisect
from collections import Counter, defaultdict
import json
from pathlib import Path
import statistics
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from analyze_task_trace import TASKS, summarize, union, length  # noqa: E402

GAME_MODULE = 'stellaris.exe'
SMT_MODULE = 'stellaris_mt.dll'

# Which engine phase each manifest-named routine belongs to. A routine missing here is still named in the report but
# belongs to no phase.
PHASE_OF = {
    'modifier_flush': 'modifier update',
    'modifier_pass_a': 'modifier update',
    'modifier_pass_b': 'modifier update',
    'modifier_pass_b_body': 'modifier update',
    'modifier_range_b': 'modifier update',
    'modifier_scratch_getter': 'modifier update',
    'economic_containers': 'economy',
    'economic_container_pass': 'economy',
    'economic_container_callback': 'economy',
    'resource_scale': 'economy',
    'pathfinding_lookup': 'pathfinding',
    'ai_update': 'AI',
}
UNATTRIBUTED = 'unattributed'

# Which backlog tasks (BACKLOG.md) work on each phase, and which feature bits replace each named routine.
BACKLOG_FOR_PHASE = {
    'modifier update': ['C4', 'A3'],
    'economy': ['C3', 'A3'],
    'pathfinding': ['B4', 'B5'],
    'AI': ['C5', 'A4', 'C8'],
    UNATTRIBUTED: ['A2'],
}
FEATURE_FOR_ROUTINE = {
    'byte_compare': 1,
    'string_equal': 2,
    'economic_container_pass': 4,
    'task_context_getter': 8,
    'modifier_scratch_getter': 32,
    'resource_scale': 64,
}

CAVEAT = ('Sampled shares come from suspending threads at intervals: they are biased by scheduling and sampler '
          'overhead, and inclusive counts overlap. The main thread paces the simulation, so its share ranks the '
          'backlog; worker time matters only where the main thread waits for it. Trace spans include waits and '
          'preemption and are not CPU time.')


class FunctionMap:
    """Resolves an absolute address to ``module!function`` using the game's unwind table."""

    def __init__(self, modules, ranges, extents=()):
        self.modules = sorted(modules)
        self.bases = [m[0] for m in self.modules]
        self.ranges = sorted(ranges)
        self.starts = [r[0] for r in self.ranges]
        # Manifest routines as (start, end, name). They are checked first, because a frame-less leaf routine such
        # as a forwarding jump has no unwind entry of its own.
        self.extents = sorted(extents)
        self.extent_starts = [e[0] for e in self.extents]
        self.names = {}
        for start, _, name in self.extents:
            self.names.setdefault(self.function_start(start), name)

    def function_start(self, rva):
        """The start of the unwind range containing ``rva``, or ``rva`` itself when no range covers it."""
        i = bisect.bisect_right(self.starts, rva) - 1
        if i >= 0 and rva < self.ranges[i][1]:
            return self.ranges[i][0]
        return rva

    def resolve(self, address):
        """Returns (module, function rva, known name or None)."""
        i = bisect.bisect_right(self.bases, address) - 1
        if i < 0 or address >= self.modules[i][1]:
            return 'unknown', address, None
        base, _, module = self.modules[i]
        rva = address - base
        if module.lower() != GAME_MODULE:
            return module, rva, None
        i = bisect.bisect_right(self.extent_starts, rva) - 1
        if i >= 0 and rva < self.extents[i][1]:
            return module, self.extents[i][0], self.extents[i][2]
        start = self.function_start(rva)
        return module, start, self.names.get(start)

    @staticmethod
    def label(module, rva, name):
        return f'{module}!{rva:#x}' + (f' ({name})' if name else '')


def manifest_extents(manifest):
    """Every routine the build manifest names, as (start rva, end rva, name)."""
    extents = []
    trace = manifest.get('trace', {})
    for routine in trace.get('targets', []) + trace.get('dependencies', []):
        start = int(routine['rva'], 16)
        extents.append((start, start + routine['size'], routine['name']))
    for name, routine in manifest.get('routines', {}).items():
        start = int(routine['rva'], 16)
        extents.append((start, start + routine['size'], name))
        if 'callback_rva' in routine:
            # The callback's size is not recorded, so it is named through its unwind range only.
            callback = int(routine['callback_rva'], 16)
            extents.append((callback, callback + 1,
                            'economic_container_callback' if name == 'economic_container_pass' else f'{name}_callback'))
    unique = {}
    for start, end, name in extents:
        unique.setdefault(start, (start, end, name))  # a trace target and a routine can share an address
    return list(unique.values())


def read_samples(path):
    records = []
    for number, line in enumerate(Path(path).read_text(encoding='utf-8').splitlines(), 1):
        if not line.strip():
            continue
        try:
            records.append(json.loads(line))
        except json.JSONDecodeError as error:
            raise ValueError(f'{path}: line {number} is not JSON ({error.msg})') from None
    kinds = Counter(r.get('type') for r in records)
    if not kinds['module'] or not kinds['thread']:
        raise ValueError(f'{path}: no module or thread records; this is not an smt_sample capture')
    if kinds['end'] != 1:
        raise ValueError(f'{path}: expected exactly one end record, found {kinds["end"]}; the capture was cut short')
    return records


def share(part, whole):
    return round(part / whole, 4) if whole else None


def analyze_samples(records, ranges, manifest, main_tid=None, top=25):
    modules = [(r['base'], r['base'] + r['size'], r['name']) for r in records if r['type'] == 'module']
    functions = FunctionMap(modules, ranges, manifest_extents(manifest))
    threads = {r['tid']: r.get('name', '') for r in records if r['type'] == 'thread'}
    samples = [r for r in records if r['type'] == 'sample']
    end = next(r for r in records if r['type'] == 'end')

    cycles_by_thread = Counter()
    for sample in samples:
        if sample['tid'] not in threads:
            raise ValueError(f'sample for thread {sample["tid"]}, which has no thread record')
        cycles_by_thread[sample['tid']] += sample['cycles_since_previous']
    if main_tid is None:
        if not cycles_by_thread:
            raise ValueError('the capture holds no samples; nothing ran while it was taken')
        main_tid, main_reason = cycles_by_thread.most_common(1)[0][0], 'busiest thread (pass --main-tid to override)'
    else:
        if main_tid not in threads:
            raise ValueError(f'--main-tid {main_tid} is not a thread in this capture')
        main_reason = 'given with --main-tid'

    total = sum(cycles_by_thread.values())
    main_total = cycles_by_thread[main_tid]
    phase_cycles = defaultdict(Counter)   # phase -> {'main': c, 'workers': c}
    routine_cycles = defaultdict(Counter)  # innermost named routine -> same
    leaf_cycles, main_inclusive = Counter(), Counter()
    smt_leaf_cycles = 0

    for sample in samples:
        role = 'main' if sample['tid'] == main_tid else 'workers'
        cycles = sample['cycles_since_previous']
        frames = [functions.resolve(address) for address in sample['stack']]
        if not frames:
            continue
        named = [name for _, _, name in frames if name]  # innermost first
        phases = [PHASE_OF[name] for name in named if name in PHASE_OF]
        phase_cycles[phases[-1] if phases else UNATTRIBUTED][role] += cycles  # outermost phase owns the sample
        if named:
            routine_cycles[named[0]][role] += cycles
        leaf_module, leaf_rva, leaf_name = frames[0]
        if leaf_module.lower() == SMT_MODULE:
            smt_leaf_cycles += cycles
        leaf_cycles[FunctionMap.label(leaf_module, leaf_rva, leaf_name)] += cycles
        if role == 'main':
            for label in {FunctionMap.label(*frame) for frame in frames}:  # once per sample, however deep
                main_inclusive[label] += cycles

    def table(source):
        rows = []
        for key, by_role in source.items():
            rows.append(dict(name=key, main_thread_share=share(by_role['main'], main_total),
                             worker_share=share(by_role['workers'], total - main_total),
                             total_share=share(by_role['main'] + by_role['workers'], total),
                             cycles=by_role['main'] + by_role['workers']))
        return sorted(rows, key=lambda r: (r['main_thread_share'] or 0, r['total_share'] or 0), reverse=True)

    return dict(
        capture=dict(elapsed_ms=end.get('elapsed_ms'), samples=len(samples), sample_failures=end.get('failures'),
                     threads=len(threads), threads_with_samples=len(cycles_by_thread), main_thread=main_tid,
                     main_thread_name=threads[main_tid], main_thread_chosen_as=main_reason,
                     main_thread_cycle_share=share(main_total, total),
                     unwind_ranges=len(ranges),
                     instrumentation_leaf_share=share(smt_leaf_cycles, total)),
        phases=table(phase_cycles),
        routines=table(routine_cycles),
        hottest_functions=[dict(function=k, total_share=share(v, total)) for k, v in leaf_cycles.most_common(top)],
        main_thread_inclusive=[dict(function=k, main_thread_share=share(v, main_total))
                               for k, v in main_inclusive.most_common(top)],
    )


def analyze_trace(trace):
    """Per-task timing from feature 16, plus modifier flush cadence and worker-pass balance."""
    summary = summarize(trace)
    events = trace['events']
    scale = 1000 / trace['header']['frequency']
    window_ms = summary['observed_window_ms']

    flushes = sorted((e['start'], e['end']) for e in events if TASKS.get(e['task']) == 'modifier_flush')
    flush_ms = [(end - start) * scale for start, end in flushes]
    flush = dict(calls=len(flushes),
                 calls_per_observed_second=round(len(flushes) / (window_ms / 1000), 2) if window_ms else None,
                 mean_ms=round(statistics.mean(flush_ms), 4) if flush_ms else None,
                 total_ms=round(sum(flush_ms), 4),
                 share_of_observed_window=share(length(union(flushes)) * scale, window_ms))

    balance = []
    by_task_thread = defaultdict(lambda: defaultdict(list))
    for e in events:
        by_task_thread[e['task']][e['thread_id']].append((e['start'], e['end']))
    for task, per_thread in sorted(by_task_thread.items()):
        busy = [length(union(spans)) * scale for spans in per_thread.values()]
        mean = statistics.mean(busy)
        balance.append(dict(task=task, name=TASKS.get(task, f'unknown_{task}'), threads=len(busy),
                            busiest_thread_ms=round(max(busy), 4), mean_thread_ms=round(mean, 4),
                            imbalance=round(max(busy) / mean, 3) if mean else None))

    tasks = sorted(summary['tasks'], key=lambda t: t['observed_union_ms'], reverse=True)
    for t in tasks:
        t['share_of_observed_window'] = share(t['observed_union_ms'], window_ms)
    return dict(completed_records=summary['completed_records'], dropped=summary['dropped'],
                incomplete=summary['slots_not_complete_in_first_snapshot'], observed_window_ms=window_ms,
                tasks_by_observed_time=tasks, modifier_flush=flush, worker_pass_balance=balance,
                limits=summary['limits'])


def rank_backlog(sample_report, trace_report):
    """One row per phase with the backlog tasks that target it, ordered by main-thread share."""
    trace_share = defaultdict(float)
    if trace_report:
        for t in trace_report['tasks_by_observed_time']:
            phase = PHASE_OF.get(t['name'])
            if phase and t['share_of_observed_window'] is not None:
                trace_share[phase] = max(trace_share[phase], t['share_of_observed_window'])
    rows = []
    for row in (sample_report or {}).get('phases', []):
        rows.append(dict(phase=row['name'], backlog=BACKLOG_FOR_PHASE.get(row['name'], []),
                         main_thread_share=row['main_thread_share'], worker_share=row['worker_share'],
                         trace_window_share=trace_share.get(row['name'])))
    if not rows:
        for phase, value in trace_share.items():
            rows.append(dict(phase=phase, backlog=BACKLOG_FOR_PHASE[phase], main_thread_share=None,
                             worker_share=None, trace_window_share=value))
    rows.sort(key=lambda r: (r['main_thread_share'] or 0, r['trace_window_share'] or 0), reverse=True)
    for rank, row in enumerate(rows, 1):
        row['rank'] = rank
    features = []
    for row in (sample_report or {}).get('routines', []):
        if row['name'] in FEATURE_FOR_ROUTINE:
            features.append(dict(routine=row['name'], feature=FEATURE_FOR_ROUTINE[row['name']],
                                 main_thread_share=row['main_thread_share'], total_share=row['total_share']))
    return dict(phases=rows, replaced_routines=features)


def unwind_ranges(exe):
    import pefile
    pe = pefile.PE(str(exe), fast_load=True)
    try:
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
        return [(x.struct.BeginAddress, x.struct.EndAddress) for x in getattr(pe, 'DIRECTORY_ENTRY_EXCEPTION', [])]
    finally:
        pe.close()


def build_report(samples=None, trace=None, ranges=(), manifest=None, main_tid=None, top=25):
    if samples is None and trace is None:
        raise ValueError('give a sampler capture, a task trace, or both')
    sample_report = analyze_samples(samples, list(ranges), manifest or {}, main_tid, top) if samples else None
    trace_report = analyze_trace(trace) if trace else None
    return dict(schema_version=1, caveat=CAVEAT, samples=sample_report, trace=trace_report,
                backlog_ranking=rank_backlog(sample_report, trace_report))


def print_summary(report):
    ranking = report['backlog_ranking']['phases']
    print('Rank  Phase              Main thread  Workers  Trace window  Backlog')
    for row in ranking:
        def pct(value):
            return '-' if value is None else f'{value * 100:.1f}%'
        print(f'{row["rank"]:>4}  {row["phase"]:<17}  {pct(row["main_thread_share"]):>11}  '
              f'{pct(row["worker_share"]):>7}  {pct(row["trace_window_share"]):>12}  {", ".join(row["backlog"])}')
    if report['samples']:
        print('Hottest functions:')
        for row in report['samples']['hottest_functions'][:10]:
            print(f'  {row["total_share"] * 100:5.1f}%  {row["function"]}')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--samples', type=Path, help='smt_sample.exe capture (.jsonl)')
    parser.add_argument('--trace', type=Path, help='capture_task_trace.py output (.json)')
    parser.add_argument('--manifest', type=Path,
                        default=Path(__file__).resolve().parents[1] / 'research/builds/4_6_0_6b23d65a/manifest.json')
    parser.add_argument('--exe', type=Path, default=Path(r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe'),
                        help='the game executable, read for its unwind table only')
    parser.add_argument('--main-tid', type=int, help='the game main thread, if the busiest thread is not it')
    parser.add_argument('--top', type=int, default=25)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()

    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    samples = read_samples(args.samples) if args.samples else None
    ranges = unwind_ranges(args.exe) if samples else []
    trace = json.loads(args.trace.read_text(encoding='utf-8')) if args.trace else None
    report = build_report(samples, trace, ranges, manifest, args.main_tid, args.top)
    args.output.write_text(json.dumps(report, indent=2), encoding='utf-8')
    print_summary(report)
    print(f'Report written to {args.output}')


if __name__ == '__main__':
    main()
