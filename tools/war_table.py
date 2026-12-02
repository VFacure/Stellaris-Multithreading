"""Every war of a run, from its saves: when it started, whether and when it ended, and how tired each side was.

    python tools/war_table.py run <save folder> [--out <wars.csv>]
    python tools/war_table.py compare <save folder> <save folder> ... [--names A B ...]

Read only, standard library only: each .sav is a zip whose `gamestate` is read as text. Nothing is written to the saves.

A save keeps the wars running at its date (`war`: name, start date, attackers, defenders, war goals, each side's war
exhaustion) and a truce for each war that ended in peace (`truce`: the war's name, the date peace was made,
truce_type=war). A war is one (id, start date): ids are reused. Reading every save of a run in date order:
- a war is followed from the first save that has it to the last;
- when it is gone from the next save, it ended between the two. A truce with the war's name that starts in that window
  gives the exact peace date;
- the peace terms themselves are not kept in the save. The table gives the outcome the saves show instead: the war
  goal's target is gone (annexed), became the goal actor's subject (an agreement with the actor as owner), or is
  unchanged.

`run` prints one table per run and writes it as CSV with --out. `compare` lines several runs up: wars are matched by
start date and name, and each war gets one row with its end date in every run ("-" while it lasts to the run's last
save), so "did this war end, and when" reads across.
"""
from __future__ import annotations

import argparse
import csv
import re
import sys
import zipfile
from pathlib import Path

TOP = re.compile(r'(?m)^\}')
ENTRY = re.compile(r'(?m)^\t(\d+)=\s*\{')


def section(text: str, name: str) -> str:
    m = re.search(rf'(?m)^{name}=\s*\{{', text)
    if not m:
        return ''
    end = TOP.search(text, m.end())
    return text[m.end():end.start() if end else len(text)]


def entries(body: str):
    found = list(ENTRY.finditer(body))
    for k, m in enumerate(found):
        yield int(m.group(1)), body[m.end(): found[k + 1].start() if k + 1 < len(found) else len(body)]


def block(text: str, name: str, indent: int) -> str:
    m = re.search(rf'(?m)^\t{{{indent}}}{name}=\s*\{{', text)
    if not m:
        return ''
    depth, i = 1, m.end()
    while depth and i < len(text):
        c = text[i]
        if c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
        i += 1
    return text[m.end():i - 1]


def date_of(value: str) -> tuple[int, int, int]:
    y, m, d = value.split('.')
    return int(y), int(m), int(d)


def date_text(d) -> str:
    return f'{d[0]}.{d[1]:02d}.{d[2]:02d}' if d else ''


def field(text: str, name: str, indent: int = 2):
    m = re.search(rf'(?m)^\t{{{indent}}}{name}=\s*"?([^"\n]+?)"?\s*$', text)
    return m.group(1).strip() if m else None


def war_name(entry: str) -> str:
    return '/'.join(re.findall(r'key="([^"]+)"', block(entry, 'name', 2)))


def sides(entry: str, side: str) -> list[tuple[int, str]]:
    body = block(entry, side, 2)
    out = []
    for item in re.finditer(r'call_type=(\w+)\s+country=(\d+)', body):
        out.append((int(item.group(2)), item.group(1)))
    return out


def goal(entry: str, side: str):
    body = block(entry, f'{side}_war_goal', 2)
    if not body:
        return None
    t = re.search(r'type="([^"]+)"', body)
    a = re.search(r'actor=(\d+)', body)
    g = re.search(r'target=(\d+)', body)
    return dict(type=t.group(1) if t else '', actor=int(a.group(1)) if a else None, target=int(g.group(1)) if g else None)


def read_save(path: Path) -> dict:
    with zipfile.ZipFile(path) as z:
        text = z.read('gamestate').decode('utf-8', 'replace')
    date = date_of(re.search(r'(?m)^date="([^"]+)"', text).group(1))
    wars = {}
    for wid, entry in entries(section(text, 'war')):
        start = field(entry, 'start_date')
        if not start:
            continue
        ae, de = field(entry, 'attacker_war_exhaustion'), field(entry, 'defender_war_exhaustion')
        wars[(wid, start)] = dict(id=wid, name=war_name(entry), start=date_of(start), attackers=sides(entry, 'attackers'),
                                  defenders=sides(entry, 'defenders'), attacker_goal=goal(entry, 'attacker'),
                                  defender_goal=goal(entry, 'defender'), attacker_exhaustion=float(ae or 0),
                                  defender_exhaustion=float(de or 0))
    truces = []
    for tid, entry in entries(section(text, 'truce')):
        start = field(entry, 'start_date')
        if start and field(entry, 'truce_type') == 'war':
            truces.append(dict(id=tid, name=war_name(entry), start=date_of(start)))
    countries = {cid for cid, entry in entries(section(text, 'country')) if entry.strip()}
    subjects = set()
    for _, entry in _agreements(text):
        o, t = re.search(r'(?m)^\t+owner=(\d+)', entry), re.search(r'(?m)^\t+target=(\d+)', entry)
        if o and t:
            subjects.add((int(o.group(1)), int(t.group(1))))
    return dict(path=path, date=date, wars=wars, truces=truces, countries=countries, subjects=subjects)


def _agreements(text: str):
    """The entries of agreements={ agreements={ id={...} } } (one tab deeper than other sections)."""
    outer = section(text, 'agreements')
    m = re.search(r'(?m)^\tagreements=\s*\{', outer)
    if not m:
        return
    depth, i = 1, m.end()
    while depth and i < len(outer):
        if outer[i] == '{':
            depth += 1
        elif outer[i] == '}':
            depth -= 1
        i += 1
    body = outer[m.end():i - 1]
    found = list(re.finditer(r'(?m)^\t\t(\d+)=\s*\{', body))
    for k, f in enumerate(found):
        yield int(f.group(1)), body[f.end(): found[k + 1].start() if k + 1 < len(found) else len(body)]


def saves_of(folder: Path) -> list[dict]:
    paths = sorted(folder.glob('*.sav'))
    if not paths:
        raise SystemExit(f'{folder}: no .sav files')
    saves = [read_save(p) for p in paths]
    saves.sort(key=lambda s: s['date'])
    return saves


def primary(side) -> str:
    return ' '.join(str(c) for c, kind in side if kind == 'primary') or ' '.join(str(c) for c, _ in side)


def table(saves: list[dict]) -> list[dict]:
    rows = {}
    for k, save in enumerate(saves):
        for key, war in save['wars'].items():
            row = rows.get(key)
            if not row:
                row = rows[key] = dict(war=war, first=save['date'], last=save['date'], last_index=k,
                                       max_attacker=0.0, max_defender=0.0, end=None, window=None, outcome='')
            row['war'] = war
            row['last'], row['last_index'] = save['date'], k
            row['max_attacker'] = max(row['max_attacker'], war['attacker_exhaustion'])
            row['max_defender'] = max(row['max_defender'], war['defender_exhaustion'])
    out = []
    for key, row in sorted(rows.items(), key=lambda kv: (kv[1]['war']['start'], kv[0][0])):
        war, k = row['war'], row['last_index']
        ended = k + 1 < len(saves)
        end, window, outcome = '', '', ''
        if ended:
            after = saves[k + 1]
            lo, hi = row['last'], after['date']
            window = f'{date_text(lo)} to {date_text(hi)}'
            match = [t for t in after['truces'] if t['name'] == war['name'] and lo <= t['start'] <= hi]
            end = date_text(match[0]['start']) if match else ''
            g = war['attacker_goal'] or {}
            target, actor = g.get('target'), g.get('actor')
            if target is not None:
                if target not in after['countries']:
                    outcome = f'attacker goal target {target} gone'
                elif (actor, target) in after['subjects']:
                    outcome = f'attacker goal target {target} became a subject of {actor}'
                else:
                    outcome = f'attacker goal target {target} unchanged'
        out.append(dict(
            war_id=war['id'], name=war['name'], start=date_text(war['start']),
            attackers=primary(war['attackers']), defenders=primary(war['defenders']),
            attacker_goal=(war['attacker_goal'] or {}).get('type', ''),
            defender_goal=(war['defender_goal'] or {}).get('type', ''),
            first_seen=date_text(row['first']), last_seen=date_text(row['last']),
            ended='yes' if ended else 'no', peace_date=end, ended_between=window,
            attacker_exhaustion_last=round(war['attacker_exhaustion'], 4),
            defender_exhaustion_last=round(war['defender_exhaustion'], 4),
            attacker_exhaustion_max=round(row['max_attacker'], 4), defender_exhaustion_max=round(row['max_defender'], 4),
            outcome=outcome))
    return out


FIELDS = ['war_id', 'name', 'start', 'attackers', 'defenders', 'attacker_goal', 'defender_goal', 'first_seen', 'last_seen',
          'ended', 'peace_date', 'ended_between', 'attacker_exhaustion_last', 'defender_exhaustion_last',
          'attacker_exhaustion_max', 'defender_exhaustion_max', 'outcome']


def show(rows: list[dict], saves: list[dict]) -> None:
    print(f'{len(saves)} saves, {date_text(saves[0]["date"])} to {date_text(saves[-1]["date"])}; {len(rows)} wars')
    for r in rows:
        state = f'ended {r["peace_date"] or "between " + r["ended_between"]}' if r['ended'] == 'yes' else \
            f'still running at {r["last_seen"]}'
        print(f'  {r["start"]}  {r["attackers"]} vs {r["defenders"]}  {r["attacker_goal"]}: {state}; exhaustion '
              f'{r["attacker_exhaustion_last"]:.0%} / {r["defender_exhaustion_last"]:.0%}'
              f'{"; " + r["outcome"] if r["outcome"] else ""}')


def cmd_run(args) -> int:
    saves = saves_of(Path(args.folder))
    rows = table(saves)
    show(rows, saves)
    if args.out:
        with open(args.out, 'w', newline='', encoding='utf-8') as f:
            w = csv.DictWriter(f, fieldnames=FIELDS)
            w.writeheader()
            w.writerows(rows)
    return 0


def cmd_compare(args) -> int:
    names = args.names or [Path(f).name for f in args.folders]
    if len(names) != len(args.folders):
        raise SystemExit('one name per folder')
    runs = []
    for folder in args.folders:
        saves = saves_of(Path(folder))
        runs.append((saves, {(r['start'], r['name']): r for r in table(saves)}))
    keys = sorted({k for _, rows in runs for k in rows})
    print('start       war' + ''.join(f' | {n}' for n in names))
    for key in keys:
        cells = []
        for saves, rows in runs:
            r = rows.get(key)
            if not r:
                cells.append('absent')
            elif r['ended'] == 'yes':
                cells.append(f'ended {r["peace_date"] or r["ended_between"]}')
            else:
                cells.append(f'- ({r["attacker_exhaustion_last"]:.0%}/{r["defender_exhaustion_last"]:.0%})')
        sample = next(rows[key] for _, rows in runs if key in rows)
        print(f'{key[0]}  {sample["attackers"]} vs {sample["defenders"]} {sample["attacker_goal"]}' +
              ''.join(f' | {c}' for c in cells))
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = p.add_subparsers(dest='cmd', required=True)
    r = sub.add_parser('run'); r.add_argument('folder'); r.add_argument('--out')
    c = sub.add_parser('compare'); c.add_argument('folders', nargs='+'); c.add_argument('--names', nargs='*')
    args = p.parse_args()
    return cmd_run(args) if args.cmd == 'run' else cmd_compare(args)


if __name__ == '__main__':
    sys.exit(main())
