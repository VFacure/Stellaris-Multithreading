"""Reads the per-subsystem clock (feature phase_clock): its daily CSV and its 30-day log lines. The only parser of
both; tools/bench_report.py imports it.

    python tools/subsystem_clock.py <stellaris_mt_clock.csv> [--first-day N] [--last-day N]

The CSV (`stellaris_mt_clock.csv`, beside stellaris_mt.log, rewritten at each game start):
- first line, a comment: `# phase_clock 1; phases: <phase>=<subsystem>;...`, the build adapter's phase map;
- then a header and one row per game day the clock saw (a paused or loading day has no row):
  - `day`: engine_day, the same scale as the activity lines (year*360 + (month-1)*30 + day-1);
  - `<phase>_us`: the main thread's exclusive microseconds in each phase that day; empty when the phase was not
    armed (its routine or a site failed the hash check), 0 when it was armed and did not run;
  - `outside_us` (the day's main-thread time with no phase open), `total_us` (its wall time that day), `cpu_us` (its
    CPU time), `wait_us` (total minus CPU: blocked, mostly on the workers), `clock_us` (the clock's own cost);
    the phases, outside and clock add up to total exactly; waiting overlaps them;
  - `<phase>_calls`: how many times each phase ran.

The 30-day line in stellaris_mt.log:
    clock days <a>-<b> (30): wall X ms/day = CPU Y + waiting Z; clock W (P% of wall); tick T; outside O; phases: <phase> <ms>, ...
(tick is the tick's inclusive time; the phases are exclusive.)
Missing is not zero: a value the clock did not write is None, never 0.
"""
import argparse
import csv
import re
from dataclasses import dataclass, field
from pathlib import Path

FORMAT = 1
TOTALS = ('outside_us', 'total_us', 'cpu_us', 'wait_us', 'clock_us')
# per_subsystem's own rows, beside the phase map's subsystems. The subsystems, outside and clock are the day's parts
# (they add up to its wall time); waiting overlaps them.
OWN_ROWS = {'outside_us': 'outside', 'wait_us': 'waiting', 'clock_us': 'clock'}
LINE = re.compile(r'^clock days (?P<first>\d+)-(?P<last>\d+) \((?P<days>\d+)\): wall (?P<wall>[\d.]+) ms/day = '
                  r'CPU (?P<cpu>[\d.]+) \+ waiting (?P<wait>[\d.]+); clock (?P<clock>[\d.]+) \((?P<share>[\d.]+)% of wall\); '
                  r'tick (?P<tick>[\d.]+); outside (?P<outside>[\d.]+); phases:(?P<phases>.*)$')


@dataclass
class ClockRun:
    phases: dict[str, str] = field(default_factory=dict)  # phase -> subsystem, in the adapter's order
    days: list[dict[str, float | None]] = field(default_factory=list)


def read_phases(path: Path) -> dict[str, str]:
    """The phase map the run's build used: {phase: subsystem}, from the CSV's first line."""
    with open(path, encoding='utf-8', newline='') as handle:
        first = handle.readline().strip()
    match = re.fullmatch(r'# phase_clock (\d+); phases: (.*)', first)
    if not match:
        raise ValueError(f'{path}: the first line is not a phase_clock header')
    if int(match.group(1)) != FORMAT:
        raise ValueError(f'{path}: phase_clock format {match.group(1)}, this reader knows {FORMAT}')
    phases = {}
    for item in filter(None, (part.strip() for part in match.group(2).split(';'))):
        name, _, subsystem = item.partition('=')
        if not name or not subsystem:
            raise ValueError(f'{path}: bad phase entry {item!r}')
        phases[name] = subsystem
    return phases


def read_days(path: Path) -> list[dict[str, float | None]]:
    """One dict per game day: `day` and every other column as a number; an empty cell is None."""
    with open(path, encoding='utf-8', newline='') as handle:
        handle.readline()
        rows = []
        for row in csv.DictReader(handle):
            day = {}
            for key, text in row.items():
                text = (text or '').strip()
                day[key] = None if text == '' else (int(text) if key == 'day' else float(text))
            if day.get('day') is None:
                raise ValueError(f'{path}: a row without a day')
            rows.append(day)
    return rows


def read_clock_csv(path: Path) -> ClockRun:
    return ClockRun(read_phases(path), read_days(path))


def per_subsystem(run: ClockRun, first_day: int | None = None, last_day: int | None = None) -> dict[str, float | None]:
    """Mean ms per game day per subsystem over the days with first_day <= day <= last_day, plus the rows `outside`,
    `waiting` and `clock`. A subsystem whose every phase was unarmed is None; one with no day in range is absent."""
    days = [d for d in run.days if (first_day is None or d['day'] >= first_day) and (last_day is None or d['day'] <= last_day)]
    if not days:
        return {}
    sums: dict[str, float | None] = {}
    for phase, subsystem in run.phases.items():
        values = [d.get(f'{phase}_us') for d in days]
        if all(v is None for v in values):
            sums.setdefault(subsystem, None)
            continue
        sums[subsystem] = (sums.get(subsystem) or 0.0) + sum(v for v in values if v is not None)
    for column, name in OWN_ROWS.items():
        values = [d.get(column) for d in days]
        sums[name] = None if all(v is None for v in values) else sum(v for v in values if v is not None)
    return {name: None if total is None else total / len(days) / 1000.0 for name, total in sums.items()}


def read_clock_lines(log_path: Path) -> list[dict]:
    """The 30-day lines of stellaris_mt.log, oldest first; ms per game day."""
    windows = []
    with open(log_path, encoding='utf-8', errors='replace') as handle:
        for line in handle:
            match = LINE.match(line.strip())
            if not match:
                continue
            phases = {}
            for item in filter(None, (part.strip() for part in match.group('phases').split(','))):
                name, _, value = item.rpartition(' ')
                phases[name] = float(value)
            windows.append({'first_day': int(match.group('first')), 'last_day': int(match.group('last')),
                            'days': int(match.group('days')), 'wall': float(match.group('wall')),
                            'cpu': float(match.group('cpu')), 'waiting': float(match.group('wait')),
                            'clock': float(match.group('clock')), 'clock_share': float(match.group('share')),
                            'tick': float(match.group('tick')), 'outside': float(match.group('outside')), 'phases': phases})
    return windows


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('csv', type=Path)
    parser.add_argument('--first-day', type=int)
    parser.add_argument('--last-day', type=int)
    args = parser.parse_args()
    run = read_clock_csv(args.csv)
    table = per_subsystem(run, args.first_day, args.last_day)
    for name, value in sorted(table.items(), key=lambda item: -(item[1] or 0.0)):
        print(f'{name:36s} {"not measured" if value is None else f"{value:9.2f} ms/day"}')


if __name__ == '__main__':
    main()
