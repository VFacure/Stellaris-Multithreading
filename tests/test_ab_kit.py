"""The A/B kit's tools on synthetic inputs: tools/ab_profiles.py keeps every line but the [features] it turns off, and
tools/war_table.py follows wars across saves, dates their peace from the truce, and tells what became of the target.

    python tests/test_ab_kit.py
"""
import importlib.util
import io
import sys
import tempfile
import zipfile
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def load(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / 'tools' / f'{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def fail(message):
    print(f'FAIL: {message}')
    sys.exit(1)


def check(ok, message):
    if not ok:
        fail(message)


INI = ('; comment\r\n[features]\r\npiece_diplomacy = on\r\nai_weight_cache = on\r\nai_war_plan_check = on\r\n'
       'ai_opportunist_wars = on\r\nai_war_distance = on\r\nai_threat_day_cache = on\r\npulse_spread = on\r\n'
       'weekly_ai = on\r\nai_unmet_monthly = on\r\nwar_front_cadence = on\r\nfleet_ceiling = on\r\nfleet_hibernate = on\r\nlod_cold_regions = off\r\n'
       'task_trace = off\r\n[spam_guard]\r\ncut = on\r\nthreshold = 64\r\n[fleet_ceiling]\r\nnaval_capacity = 4000\r\n')


def profiles_test():
    ab = load('ab_profiles')
    with tempfile.TemporaryDirectory() as d:
        src, out = Path(d) / 'stellaris_mt.ini', Path(d) / 'profiles'
        src.write_bytes(INI.encode())
        sys.argv = ['ab_profiles.py', str(src), str(out)]
        with redirect_stdout(io.StringIO()):
            ab.main()
        check((out / 'all_on.ini').read_bytes() == INI.encode(), 'all_on is the installed file, byte for byte')
        off = (out / 'all_off.ini').read_text()
        check('= on' not in off.split('[spam_guard]')[0] and 'cut = on' in off and 'naval_capacity = 4000' in off,
              'all_off turns every feature off and keeps the other sections')
        wf = (out / 'off_war_fixes.ini').read_bytes().decode()
        changed = [(a, b) for a, b in zip(INI.splitlines(), wf.splitlines()) if a != b]
        check(len(changed) == 3 and all(b.endswith('= off') for _, b in changed) and wf.count('\r\n') == INI.count('\r\n'),
              'a suspect profile changes only its own lines, line endings kept')
        hib = (out / 'off_fleet_hibernate.ini').read_text()
        check('fleet_hibernate = off' in hib and 'lod_cold_regions = off' in hib, 'a group with one feature already off')
        import json
        listing = json.loads((out / 'profiles.json').read_text())
        check(listing['profiles']['off_fleet_hibernate']['turns_off'] == ['fleet_hibernate'], 'only the features it turns off')
        check(set(listing['profiles']) == {'all_on', 'all_off', *ab.SUSPECTS}, 'every profile listed')
        # A file without a suspect's feature (another build): refused.
        src.write_bytes(INI.replace('pulse_spread = on\r\n', '').encode())
        try:
            with redirect_stdout(io.StringIO()):
                ab.main()
            fail('a missing feature must be refused')
        except SystemExit as e:
            check('pulse_spread' in str(e), 'a missing feature named')


def save(path, date, wars, truces, countries, agreements):
    war_text = ''
    for wid, w in wars.items():
        att = ''.join(f'\t\t\t{{\n\t\t\t\tcall_type=primary\n\t\t\t\tcountry={c}\n\t\t\t}}\n' for c in w['a'])
        dfn = ''.join(f'\t\t\t{{\n\t\t\t\tcall_type=primary\n\t\t\t\tcountry={c}\n\t\t\t}}\n' for c in w['d'])
        war_text += (f'\t{wid}=\n\t{{\n\t\tname=\n\t\t{{\n\t\t\tkey="{w["name"]}"\n\t\t}}\n\t\tstart_date=\t\t"{w["start"]}"\n'
                     f'\t\tattackers=\n\t\t{{\n{att}\t\t}}\n\t\tdefenders=\n\t\t{{\n{dfn}\t\t}}\n'
                     f'\t\tbattles=\n\t\t{{\n\t\t\t{{\n\t\t\t\tattacker_war_exhaustion=0.9\n\t\t\t}}\n\t\t}}\n'
                     f'\t\tattacker_war_goal=\n\t\t{{\n\t\t\ttype="{w["goal"]}"\n\t\t\tactor={w["a"][0]}\n\t\t\ttarget={w["d"][0]}\n\t\t}}\n'
                     f'\t\tattacker_war_exhaustion={w["ae"]}\n\t\tdefender_war_exhaustion={w["de"]}\n\t}}\n')
    truce_text = ''.join(f'\t{tid}=\n\t{{\n\t\tname=\n\t\t{{\n\t\t\tkey="{t["name"]}"\n\t\t}}\n\t\tstart_date=\t\t"{t["start"]}"\n'
                         f'\t\ttruce_type=war\n\t}}\n' for tid, t in truces.items())
    country_text = ''.join(f'\t{c}=\n\t{{\n\t\tname="x"\n\t}}\n' for c in countries)
    agreement_text = ''.join(f'\t\t{i}=\n\t\t{{\n\t\t\towner={o}\n\t\t\ttarget={t}\n\t\t}}\n' for i, (o, t) in enumerate(agreements))
    text = (f'version="x"\ndate="{date}"\nwar=\n{{\n\t0=none\n{war_text}}}\ntruce=\n{{\n\t1=none\n{truce_text}}}\n'
            f'country=\n{{\n\t99=none\n{country_text}}}\nagreements=\n{{\n\tagreements=\n\t{{\n{agreement_text}\t}}\n}}\n')
    with zipfile.ZipFile(path, 'w') as z:
        z.writestr('gamestate', text)
        z.writestr('meta', 'x')


def war_test():
    wt = load('war_table')
    conquest = dict(name='War_A', start='2269.06.12', a=[5], d=[7], goal='wg_conquest', ae=0.1, de=0.05)
    subjugation = dict(name='War_B', start='2276.03.01', a=[8], d=[9], goal='wg_subjugation', ae=0.2, de=0.3)
    reused = dict(name='War_C', start='2277.01.01', a=[10], d=[11], goal='wg_humiliation', ae=0.0, de=0.0)
    with tempfile.TemporaryDirectory() as d:
        run = Path(d) / 'run'
        run.mkdir()
        # Saved out of name order: the reader sorts by the in-save date.
        save(run / 'b.sav', '2276.01.01', {1: conquest}, {}, [5, 7, 8, 9], [])
        save(run / 'a.sav', '2276.07.01', {1: dict(conquest, ae=0.46, de=0.29), 2: subjugation}, {}, [5, 7, 8, 9], [])
        # War 2 ends in peace on 2276.09.14 with 9 made 8's subject; id 2 is then reused by another war.
        save(run / 'c.sav', '2277.01.01', {1: dict(conquest, ae=0.4, de=0.3), 2: reused},
             {3: dict(name='War_B', start='2276.09.14')}, [5, 7, 8, 9, 10, 11], [(8, 9)])
        saves = wt.saves_of(run)
        check([wt.date_text(s['date']) for s in saves] == ['2276.01.01', '2276.07.01', '2277.01.01'], 'saves in game date order')
        rows = {r['name']: r for r in wt.table(saves)}
        a, b, c = rows['War_A'], rows['War_B'], rows['War_C']
        check(a['ended'] == 'no' and a['last_seen'] == '2277.01.01' and a['attacker_exhaustion_max'] == 0.46
              and a['defender_exhaustion_last'] == 0.3, 'a running war: its last and highest exhaustion, not a battle\'s')
        check(b['ended'] == 'yes' and b['peace_date'] == '2276.09.14' and b['ended_between'] == '2276.07.01 to 2277.01.01',
              'an ended war dated by its truce')
        check(b['outcome'] == 'attacker goal target 9 became a subject of 8', 'the target became the attacker\'s subject')
        check(c['war_id'] == 2 and c['ended'] == 'no' and c['start'] == '2277.01.01', 'a reused id is another war')
        check(a['attackers'] == '5' and a['defenders'] == '7' and a['attacker_goal'] == 'wg_conquest', 'sides and goal')
        # A second run where the conquest ends with 7 gone and no truce in the window.
        run2 = Path(d) / 'run2'
        run2.mkdir()
        save(run2 / '1.sav', '2276.01.01', {1: conquest}, {}, [5, 7], [])
        save(run2 / '2.sav', '2277.01.01', {}, {4: dict(name='War_A', start='2270.01.01')}, [5], [])
        r2 = {r['name']: r for r in wt.table(wt.saves_of(run2))}['War_A']
        check(r2['ended'] == 'yes' and r2['peace_date'] == '' and r2['outcome'] == 'attacker goal target 7 gone',
              'a truce outside the window is not this peace; a target gone')
        out = io.StringIO()
        sys.argv = ['war_table.py', 'compare', str(run), str(run2), '--names', 'on', 'off']
        with redirect_stdout(out):
            wt.main()
        line = next(l for l in out.getvalue().splitlines() if l.startswith('2269.06.12'))
        check('| - (40%/30%) | ended 2276.01.01 to 2277.01.01' in line, f'compare lines the war up across runs: {line}')
        check(any(l.startswith('2277.01.01') and '| absent' in l for l in out.getvalue().splitlines()),
              'a war in one run only is absent in the other')


def main():
    profiles_test()
    war_test()
    print('A/B kit: profiles keep every other line and refuse another build\'s file; wars followed across saves in date '
          'order, peace dated from the truce, subject and annexation outcomes, reused ids, and runs compared')


if __name__ == '__main__':
    main()
