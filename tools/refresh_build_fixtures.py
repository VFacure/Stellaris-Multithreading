"""Regenerate a supported build's private test data from its executable. Static only; never starts the game.

A fresh clone has no research/private/ (it is git-ignored: it holds the game's code). The suite of a build reads that
folder's fixtures, so before you run tools/test.ps1 for a build you did not port yourself, regenerate them:

    python tools/refresh_build_fixtures.py --build 4_6_0_6b23d65a --exe <that build's stellaris.exe> [--checks]

The executable must sit in its game folder (beside common\\defines), as Steam's depot download leaves it.

It checks the executable's SHA-256 against research/builds/<build>/manifest.json, writes the build's defines map, then
runs every feature tool's
fixture mode (and with --checks, every check and discovery mode) against that reviewed manifest, exactly as
tools/port_new_build.py does for a new build. Everything it writes goes to research/private/<build>/; the public
manifest is read, never written.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import port_new_build  # noqa: E402

ROOT = port_new_build.ROOT


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--build', required=True, help='a build id with a folder in research/builds, e.g. 4_6_0_6b23d65a')
    parser.add_argument('--exe', required=True, type=Path, help="that build's stellaris.exe")
    parser.add_argument('--checks', action='store_true', help="also run every feature tool's check and discovery mode")
    args = parser.parse_args()

    manifest_path = ROOT / 'research' / 'builds' / args.build / 'manifest.json'
    if not manifest_path.is_file():
        raise SystemExit(f'no manifest for {args.build}: {manifest_path}')
    expected = json.loads(manifest_path.read_text(encoding='utf-8'))['executable']['sha256'].lower()
    actual = hashlib.sha256(args.exe.read_bytes()).hexdigest()
    if actual != expected:
        raise SystemExit(f'{args.exe} is not {args.build}: SHA-256 {actual}, the manifest expects {expected}')
    before = manifest_path.read_bytes()

    # define_tuning's fixture reads the game's own defines beside the executable ({game} is the executable's folder).
    defines = args.exe.parent / 'common' / 'defines' / '00_defines.txt'
    if not defines.is_file():
        print(f'note: {defines} is missing, so verify_define_tuning will fail. Put the executable in its game folder, '
              'or copy common\\defines from that build (its depot download) beside it.')

    private = ROOT / 'research' / 'private' / args.build
    private.mkdir(parents=True, exist_ok=True)
    # The defines map, read from the executable, exactly as tools/port_new_build.py writes it for a new build.
    rows = port_new_build.defines_map.scan(port_new_build.build_map.Image(args.exe))
    (private / 'defines_map.json').write_text(json.dumps(rows, indent=1) + '\n', encoding='utf-8', newline='\n')
    print(f'defines: {len(rows)}')
    report: dict = {'build_id': args.build}
    if args.checks:
        port_new_build.run_checks(report, args.exe)
    port_new_build.run_fixtures(report, args.exe)
    if manifest_path.read_bytes() != before:
        raise SystemExit(f'{manifest_path} changed while refreshing; it must only be read')

    failed = 0
    for step in ('checks', 'fixtures'):
        for tool, result in report.get(step, {}).items():
            if not result['ok']:
                failed += 1
                print(f'  {step} {tool}: {result["last"]}')
                for line in result.get('differ', [])[:5]:
                    print(f'      {line}')
    total = sum(len(report.get(step, {})) for step in ('checks', 'fixtures'))
    print(f'{args.build}: {total - failed} of {total} tools ok; written to research/private/{args.build}/')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
