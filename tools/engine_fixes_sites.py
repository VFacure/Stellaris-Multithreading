"""Counts where stellaris-engine-fixes' byte patterns match an executable. Static only; the game is never launched.

    python tools/engine_fixes_sites.py --exe <stellaris.exe> --expected-sha256 <hash> --sef-src <checkout>/src
                                       --output <report.json>

stellaris-engine-fixes (Anodarai, MIT, https://github.com/Anodarai/stellaris-engine-fixes) finds its sites at start-up
with wildcard byte patterns, declared as `constexpr char kName[] = "48 8B ?? ...";` in its `*_patterns.h` headers and
`core/locate.h`. This tool reads those declarations from a local checkout (as data; nothing in it is run), scans the
executable's .text for each one, and reports every match. A pattern that matches exactly once is evidence for a port;
the reviewed manifest, not this report, decides what ships (research/Prior Art - stellaris-engine-fixes.md).
No pattern is copied into this project.
"""
import argparse
import json
import re
from pathlib import Path

from binary_query import Binary
from code_patches import text_section

DECLARATION = re.compile(r'constexpr\s+char\s+(k\w+)\[\]\s*=\s*((?:\s*"[^"]*")+)\s*;', re.S)
TOKEN = re.compile(r'[0-9A-Fa-f]{2}|\?\?')


def patterns(source):
    """(file, name, tokens) for every byte-pattern declaration under `source`."""
    files = sorted(source.rglob('*_patterns.h')) + sorted(source.rglob('locate.h'))
    for path in files:
        for match in DECLARATION.finditer(path.read_text(encoding='utf-8')):
            tokens = ''.join(re.findall(r'"([^"]*)"', match.group(2))).split()
            if tokens and all(TOKEN.fullmatch(t) for t in tokens):
                yield path.relative_to(source).as_posix(), match.group(1), tokens


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256', required=True)
    parser.add_argument('--sef-src', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    try:
        binary = Binary(args.exe, expected_sha256=args.expected_sha256)
    except ValueError as error:
        raise SystemExit(str(error))
    text_rva, text = text_section(binary)
    rows, summary = [], {}
    for file, name, tokens in patterns(args.sef_src):
        regex = re.compile(b''.join(b'.' if t == '??' else re.escape(bytes([int(t, 16)])) for t in tokens), re.S)
        hits = [text_rva + m.start() for m in regex.finditer(text)]
        rows.append(dict(file=file, name=name, length=len(tokens), matches=len(hits), rvas=[hex(h) for h in hits[:8]]))
        unique, total = summary.get(file, (0, 0))
        summary[file] = (unique + (len(hits) == 1), total + 1)
    if not rows:
        raise SystemExit(f'no pattern declarations under {args.sef_src}')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  unique_per_file={f: f'{u} of {t}' for f, (u, t) in sorted(summary.items())}, patterns=rows)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'{len(rows)} patterns, {sum(r["matches"] == 1 for r in rows)} unique; wrote {args.output}')


if __name__ == '__main__':
    main()
