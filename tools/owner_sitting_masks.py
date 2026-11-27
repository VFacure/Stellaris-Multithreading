"""The feature masks of the owner's one test sitting (tools/owner_sitting.ps1), from a build's reviewed manifest.

    python tools/owner_sitting_masks.py research/builds/<id>/manifest.json

Prints one JSON object:

- `release`: the release defaults, as `FIRST,SECOND` for smt_inject.exe. Every feature the manifest qualifies (the
  states tools/generate_build_adapters.py builds into the adapter), less the observers (task timing, fleet trace: they
  only cost time) and the injector-only diagnostic (the country write watch), as src/feature_names.hpp's
  default_features does.
- `diagnostic`: the combined A3 diagnostic, `0,<watch bit>`: the country write watch alone.
- `release_names`: the names in the release mask, for the sitting's log.

Reads one file; never touches the game.
"""
import json
import sys
from pathlib import Path

QUALIFIED = ('contract reviewed', 'standalone passed', 'runtime passed', 'performance accepted')
OBSERVERS = ('task_trace', 'fleet_trace')
INJECTOR_ONLY = ('country_write_watch',)


def masks(manifest):
    words = [0, 0]
    names = []
    for name, entry in manifest['features'].items():
        if entry['state'] not in QUALIFIED or name in OBSERVERS or name in INJECTOR_ONLY:
            continue
        words[entry.get('word', 1) - 1] |= entry['bit']
        names.append(name)
    watch = manifest['features'].get('country_write_watch')
    if not watch or watch['state'] not in QUALIFIED or watch.get('word') != 2:
        raise SystemExit('the build does not qualify the country write watch (second word)')
    return dict(release=f'{words[0]},{words[1]}', diagnostic=f'0,{watch["bit"]}', release_names=sorted(names))


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: owner_sitting_masks.py <manifest.json>')
    print(json.dumps(masks(json.loads(Path(sys.argv[1]).read_text(encoding='utf-8')))))


if __name__ == '__main__':
    main()
