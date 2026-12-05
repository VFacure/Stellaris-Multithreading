"""Settings profiles for an A/B test of the game's difficulty: one stellaris_mt.ini per profile, made from the installed one.

    python tools/ab_profiles.py <installed stellaris_mt.ini> <output folder>

Every profile is the installed file with only [features] lines changed, so every other line (the spam guard, the
script watch and fleet ceiling settings, comments) stays as it is. The loader refuses an unknown feature name, so the
profiles are made from the installed file and must be made again after a new build is installed.

    all_on      the installed file, unchanged
    all_off     every feature off: the DLL is loaded and starts nothing (its log reads "active features 0x0")
    off_<x>     the installed file with one suspect group off

The suspect groups are the features that can touch AI war, peace and fleets (research/private/AI Fleet Audit
2026-12-02.md ranks them): diplomacy on threads, the AI weight cache, the three war-declaration fixes, the threat cache
with the pulse spread, the weekly AI cadence, the war fronts that hold empires at war to it, the fleet ceiling, and
idle fleets sleeping. A group whose features are all
already off in the installed file is reported and not written.

profiles.json lists each profile's file, the features it turns off and its SHA-256, for the swap script to check.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

SUSPECTS = {
    'off_piece_diplomacy': ['piece_diplomacy'],
    'off_ai_weight_cache': ['ai_weight_cache'],
    'off_war_fixes': ['ai_war_plan_check', 'ai_opportunist_wars', 'ai_war_distance'],
    'off_threat_pulse': ['ai_threat_day_cache', 'pulse_spread'],
    'off_weekly_ai': ['weekly_ai', 'ai_unmet_monthly'],
    'off_war_front': ['war_front_cadence'],
    'off_fleet_ceiling': ['fleet_ceiling'],
    'off_fleet_hibernate': ['fleet_hibernate', 'lod_cold_regions'],
}
LINE = re.compile(r'^(\s*)([a-z0-9_]+)(\s*=\s*)(on|off)(\s*)$')


def features_of(lines: list[str]) -> dict[str, str]:
    """name -> on/off for every line of [features]."""
    out, section = {}, None
    for line in lines:
        s = line.strip()
        if s.startswith('['):
            section = s
            continue
        if section == '[features]':
            m = LINE.match(line.rstrip('\r\n'))
            if m:
                if m.group(2) in out:
                    raise SystemExit(f'{m.group(2)} is listed twice in [features]')
                out[m.group(2)] = m.group(4)
    return out


def with_off(lines: list[str], off: set[str] | None) -> str:
    """The file with the named features (None: every feature) set off; every other line unchanged."""
    out, section = [], None
    for line in lines:
        s = line.strip()
        if s.startswith('['):
            section = s
        elif section == '[features]':
            m = LINE.match(line.rstrip('\r\n'))
            if m and (off is None or m.group(2) in off):
                ending = line[len(line.rstrip('\r\n')):]
                line = f'{m.group(1)}{m.group(2)}{m.group(3)}off{m.group(5)}{ending}'
        out.append(line)
    return ''.join(out)


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('installed', type=Path)
    p.add_argument('output', type=Path)
    args = p.parse_args()
    raw = args.installed.read_bytes().decode('utf-8')
    lines = raw.splitlines(keepends=True)
    features = features_of(lines)
    if not features:
        raise SystemExit(f'{args.installed}: no [features] section')
    profiles = {'all_on': (raw, []), 'all_off': (with_off(lines, None), sorted(f for f, v in features.items() if v == 'on'))}
    skipped = []
    for name, group in SUSPECTS.items():
        missing = [f for f in group if f not in features]
        if missing:
            raise SystemExit(f'{name}: {missing} not in the installed file (another build?)')
        on = [f for f in group if features[f] == 'on']
        if not on:
            skipped.append(name)
            continue
        profiles[name] = (with_off(lines, set(group)), on)
    args.output.mkdir(parents=True, exist_ok=True)
    listing = {}
    for name, (text, off) in profiles.items():
        data = text.encode('utf-8')
        if name != 'all_on':
            changed = {f for f, v in features_of(text.splitlines(keepends=True)).items() if features[f] != v}
            if changed != set(off):
                raise SystemExit(f'{name}: changed {sorted(changed)}, meant {off}')
        (args.output / f'{name}.ini').write_bytes(data)
        listing[name] = dict(file=f'{name}.ini', turns_off=off, sha256=hashlib.sha256(data).hexdigest())
    source = dict(file=str(args.installed), sha256=hashlib.sha256(raw.encode('utf-8')).hexdigest())
    (args.output / 'profiles.json').write_text(json.dumps(dict(source=source, profiles=listing), indent=2) + '\n',
                                               encoding='utf-8', newline='\n')
    for name, entry in listing.items():
        print(f'{name}: {len(entry["turns_off"])} feature(s) off' + (f' ({", ".join(entry["turns_off"])})'
                                                                     if name.startswith('off_') else ''))
    for name in skipped:
        print(f'{name}: not written, its features are already off in the installed file')
    return 0


if __name__ == '__main__':
    sys.exit(main())
