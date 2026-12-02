"""The game's macro facts per country per save, and a comparison of two runs: is the game still as hard?

    python tools/game_facts.py extract <save folder> --out <facts.csv> [--summary <summary.csv>] [--every-years 1]
    python tools/game_facts.py compare <summary A.csv> <summary B.csv> [--baseline <summary C.csv> ...]

Read only, standard library only: each .sav is a zip whose `gamestate` is read as text. Nothing is written to the saves.

extract writes one row per country per save:
    date, country id, name, type (player, ai, fallen_empire, awakened_fallen_empire, crisis, other), net monthly
    income per resource (incomes minus expenses: energy, minerals, food, alloys, consumer goods, research (the three
    fields), unity, influence and the strategic resources), stockpiles, fleet size, naval capacity used, military,
    economy and tech power, victory score, military fleets and ships, ships by size, sapient pops, planets, colonies,
    starbases, technologies, traditions, ascension perks, civics, wars, and the difficulty modifiers the empire carries
    (any modifier named like *acot* with easy/medium/hard, or *difficulty*).
and, with --summary, one row per save: totals and medians over the AI empires, the top 3 AI by military power, the
Fallen Empires' totals, and the player's row when there is one.

compare lines two summaries up by year and reports, per year, the ratio B/A of the AI medians and totals (military,
economy, tech power; alloys, energy and research income). A ratio is flagged when it falls outside the spread the
baseline runs show between themselves (pass at least two runs of one setting with --baseline); without a baseline it
is reported, not flagged.
"""
from __future__ import annotations

import argparse
import csv
import re
import statistics
import sys
import zipfile
from pathlib import Path

RESOURCES = ['energy', 'minerals', 'food', 'alloys', 'consumer_goods', 'physics_research', 'society_research',
             'engineering_research', 'unity', 'influence', 'trade', 'volatile_motes', 'exotic_gases', 'rare_crystals',
             'sr_dark_matter', 'sr_living_metal', 'sr_zro', 'nanites']
SCALARS = ['fleet_size', 'used_naval_capacity', 'military_power', 'economy_power', 'tech_power', 'victory_score',
           'num_sapient_pops', 'empire_size', 'starbase_capacity_used']
SIZES = ['corvette', 'destroyer', 'cruiser', 'battleship', 'titan', 'juggernaut', 'colossus']
TOP = re.compile(r'(?m)^\}')
ENTRY = re.compile(r'(?m)^\t(\d+)=\s*\{')


def section(text: str, name: str) -> str:
    m = re.search(rf'(?m)^{name}=\s*\{{', text)
    if not m:
        return ''
    end = TOP.search(text, m.end())
    return text[m.end():end.start() if end else len(text)]


def entries(body: str):
    """(id, text) of every depth-1 entry of a top-level section."""
    found = list(ENTRY.finditer(body))
    for k, m in enumerate(found):
        yield int(m.group(1)), body[m.end(): found[k + 1].start() if k + 1 < len(found) else len(body)]


def block(text: str, name: str, indent: int) -> str:
    """The body of `name={...}` at the given tab depth (the first one), or ''."""
    m = re.search(rf'(?m)^\t{{{indent}}}{name}=\s*\{{', text)
    if not m:
        return ''
    depth, i = 1, m.end()
    while depth and i < len(text):
        c = text[i]
        if c == '{': depth += 1
        elif c == '}': depth -= 1
        i += 1
    return text[m.end():i - 1]


def sums(text: str) -> dict[str, float]:
    out: dict[str, float] = {}
    for k, v in re.findall(r'(\w+)=(-?\d+(?:\.\d+)?)', text):
        out[k] = out.get(k, 0.0) + float(v)
    return out


def scalar(text: str, name: str):
    m = re.search(rf'(?m)^\t\t{name}=(-?\d+(?:\.\d+)?)\s*$', text)
    return float(m.group(1)) if m else None


def country_type(text: str, cid: int, player_ids: set[int]) -> str:
    if cid in player_ids:
        return 'player'
    t = re.search(r'(?m)^\t\ttype="?([^"\n]+)"?', text)
    kind = t.group(1) if t else ''
    if kind == 'default':
        return 'ai'
    if kind in ('fallen_empire', 'awakened_fallen_empire'):
        return kind
    if 'crisis' in kind or kind in ('swarm', 'extradimensional', 'extradimensional_2', 'extradimensional_3', 'ai_empire'):
        return 'crisis'
    return 'other:' + kind


def extract(save: Path) -> list[dict]:
    text = zipfile.ZipFile(save).read('gamestate').decode('utf-8', 'replace')
    date = re.search(r'(?m)^date="?([\d.]+)"?', text).group(1)
    players = {int(x) for x in re.findall(r'country=(\d+)', section(text, 'player'))}
    designs = {i: (re.search(r'ship_size="?([\w]+)"?', t) or [None, ''])[1] for i, t in entries(section(text, 'ship_design'))}
    fleets = {}
    for i, t in entries(section(text, 'fleet')):
        cls = re.search(r'(?m)^\t\tship_class="?(\w+)"?', t)
        mp = re.search(r'(?m)^\t\tmilitary_power=(-?[\d.]+)', t)
        fleets[i] = (cls.group(1) if cls else '', float(mp.group(1)) if mp else 0.0)
    ship_size, ship_fleet = {}, {}
    for i, t in entries(section(text, 'ships')):
        f = re.search(r'(?m)^\t\tfleet=(\d+)', t)
        d = re.search(r'design=(\d+)', t)
        ship_fleet[i] = int(f.group(1)) if f else -1
        ship_size[i] = designs.get(int(d.group(1)), '') if d else ''
    fleet_ships: dict[int, list[int]] = {}
    for s, f in ship_fleet.items():
        fleet_ships.setdefault(f, []).append(s)
    war_members: dict[int, int] = {}
    for _, t in entries(section(text, 'war')):
        for cid in {int(x) for x in re.findall(r'country=(\d+)', t)}:
            war_members[cid] = war_members.get(cid, 0) + 1
    rows = []
    for cid, t in entries(section(text, 'country')):
        if 'budget=' not in t:
            continue
        kind = country_type(t, cid, players)
        name = re.search(r'(?m)^\t\tname=\s*\{[^}]*?key="([^"]+)"', t)
        month = block(t, 'current_month', 3)
        income, expenses = sums(block(month, 'income', 4)), sums(block(month, 'expenses', 4))
        stock = sums(block(t, 'resources', 5))
        row = {'date': date, 'year': int(date.split('.')[0]), 'country': cid, 'name': name.group(1) if name else '', 'type': kind}
        for r in RESOURCES:
            row['net_' + r] = round(income.get(r, 0.0) - expenses.get(r, 0.0), 2)
            row['stock_' + r] = round(stock.get(r, 0.0), 2)
        row['net_research'] = round(sum(row['net_' + r] for r in ('physics_research', 'society_research', 'engineering_research')), 2)
        for k in SCALARS:
            row[k] = scalar(t, k)
        owned = [int(x) for x in re.findall(r'fleet=(\d+)', block(t, 'fleets_manager', 2))]
        military = [f for f in owned if fleets.get(f, ('', 0))[0] == 'shipclass_military']
        row['military_fleets'] = len(military)
        row['military_fleet_power'] = round(sum(fleets[f][1] for f in military), 1)
        ships = [s for f in military for s in fleet_ships.get(f, [])]
        row['military_ships'] = len(ships)
        for size in SIZES:
            row['ships_' + size] = sum(1 for s in ships if ship_size.get(s) == size)
        row['ships_other'] = len(ships) - sum(row['ships_' + s] for s in SIZES)
        row['planets'] = len(re.findall(r'\d+', block(t, 'owned_planets', 2)))
        row['colonies'] = len(re.findall(r'\d+', block(t, 'controlled_colonies', 2)))
        row['technologies'] = len(re.findall(r'technology=', block(t, 'tech_status', 2)))
        row['traditions'] = len(re.findall(r'"tr_', block(t, 'traditions', 2)))
        row['ascension_perks'] = len(re.findall(r'"ap_', block(t, 'ascension_perks', 2)))
        row['civics'] = ' '.join(re.findall(r'"(civic_[^"]+)"', block(t, 'government', 2)))
        row['wars'] = war_members.get(cid, 0)
        mods = re.findall(r'modifier="([^"]+)"', block(t, 'timed_modifier', 2))
        row['difficulty_modifiers'] = ' '.join(m for m in mods if re.search(r'(?i)(easy|medium|hard)_acot|acot_(easy|medium|hard)|difficulty', m))
        rows.append(row)
    return rows


def summarise(rows: list[dict]) -> dict:
    ai = [r for r in rows if r['type'] == 'ai']
    out = {'date': rows[0]['date'], 'year': rows[0]['year'], 'ai_empires': len(ai)}
    for k in ('military_power', 'economy_power', 'tech_power', 'fleet_size', 'used_naval_capacity', 'military_ships',
              'net_energy', 'net_alloys', 'net_research', 'net_unity', 'technologies', 'num_sapient_pops', 'planets'):
        vals = [float(r[k] or 0) for r in ai]
        out['ai_total_' + k] = round(sum(vals), 1)
        out['ai_median_' + k] = round(statistics.median(vals), 1) if vals else 0
    top = sorted(ai, key=lambda r: -(r['military_power'] or 0))[:3]
    out['ai_top3'] = ' | '.join(f"{r['name']}: {int(r['military_power'] or 0)}" for r in top)
    fe = [r for r in rows if 'fallen_empire' in r['type']]
    out['fe_count'] = len(fe)
    out['fe_total_military_power'] = round(sum(float(r['military_power'] or 0) for r in fe), 1)
    player = next((r for r in rows if r['type'] == 'player'), None)
    for k in ('military_power', 'economy_power', 'tech_power', 'net_alloys', 'net_research'):
        out['player_' + k] = player[k] if player else ''
    out['ai_with_difficulty_modifier'] = sum(1 for r in ai if r['difficulty_modifiers'])
    return out


def cmd_extract(args) -> int:
    saves = sorted(Path(args.folder).glob('*.sav'), key=lambda p: re.findall(r'(\d{4})\.(\d\d)\.(\d\d)', p.name)[-1] if re.findall(r'(\d{4})\.(\d\d)\.(\d\d)', p.name) else ('0',))
    rows_all, summaries, last_year = [], [], None
    for save in saves:
        years = re.findall(r'(\d{4})\.\d\d\.\d\d', save.name)
        year = int(years[-1]) if years else None
        if args.every_years and year is not None and last_year is not None and year - last_year < args.every_years:
            continue
        try:
            rows = extract(save)
        except (zipfile.BadZipFile, KeyError, AttributeError) as error:   # a save still being written
            print(f'skipped {save.name}: {error}', file=sys.stderr)
            continue
        last_year = year
        rows_all += rows
        summaries.append(summarise(rows))
        print(f'{save.name}: {len(rows)} countries', file=sys.stderr)
    if not rows_all:
        print('no saves read', file=sys.stderr)
        return 1
    with open(args.out, 'w', newline='', encoding='utf-8') as f:
        w = csv.DictWriter(f, fieldnames=list(rows_all[0]))
        w.writeheader(); w.writerows(rows_all)
    if args.summary:
        with open(args.summary, 'w', newline='', encoding='utf-8') as f:
            w = csv.DictWriter(f, fieldnames=list(summaries[0]))
            w.writeheader(); w.writerows(summaries)
    return 0


COMPARED = ['ai_median_military_power', 'ai_median_economy_power', 'ai_median_tech_power', 'ai_total_military_power',
            'ai_total_economy_power', 'ai_median_net_alloys', 'ai_median_net_energy', 'ai_median_net_research',
            'ai_median_technologies', 'ai_total_used_naval_capacity']


def by_year(path):
    out = {}
    for r in csv.DictReader(open(path, encoding='utf-8')):
        out[int(r['year'])] = r          # the last save of each year
    return out


def cmd_compare(args) -> int:
    a, b = by_year(args.a), by_year(args.b)
    base = [by_year(p) for p in args.baseline]
    spread = {}
    if len(base) >= 2:
        for k in COMPARED:
            ratios = []
            for i in range(len(base)):
                for j in range(len(base)):
                    if i == j: continue
                    for y in set(base[i]) & set(base[j]):
                        x, z = float(base[i][y][k] or 0), float(base[j][y][k] or 0)
                        if x > 0 and z > 0: ratios.append(z / x)
            spread[k] = (min(ratios), max(ratios)) if ratios else None
    print('year,' + ','.join(COMPARED))
    for y in sorted(set(a) & set(b)):
        cells = []
        for k in COMPARED:
            x, z = float(a[y][k] or 0), float(b[y][k] or 0)
            r = z / x if x > 0 else float('nan')
            flag = ''
            if spread.get(k) and not (spread[k][0] <= r <= spread[k][1]):
                flag = '!'
            cells.append(f'{r:.2f}{flag}')
        print(f'{y},' + ','.join(cells))
    if spread:
        print('baseline spread (B/A between same-setting runs): ' +
              '; '.join(f'{k} {v[0]:.2f}-{v[1]:.2f}' for k, v in spread.items() if v))
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest='cmd', required=True)
    e = sub.add_parser('extract'); e.add_argument('folder'); e.add_argument('--out', required=True)
    e.add_argument('--summary'); e.add_argument('--every-years', type=int, default=0)
    c = sub.add_parser('compare'); c.add_argument('a'); c.add_argument('b'); c.add_argument('--baseline', nargs='*', default=[])
    args = p.parse_args()
    return cmd_extract(args) if args.cmd == 'extract' else cmd_compare(args)


if __name__ == '__main__':
    sys.exit(main())
