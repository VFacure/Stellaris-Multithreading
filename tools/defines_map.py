"""The engine's defines, read from the executable: every registration thunk, its category, name, global and reader.

    python tools/defines_map.py --exe <stellaris.exe> --output research/private/<build id>/defines_map.json

Each define is registered by a five-instruction thunk:
    mov rcx, rdx; lea r9, [global]; lea rdx, [category]; lea r8, [name]; jmp <reader>
The scan finds every occurrence of that exact encoding in the code section, so the map is derived, not copied: running it
on 4.6.0 reproduces that build's map entry for entry. Static only.
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_map import Image  # noqa: E402

PATTERN = re.compile(rb'\x48\x8b\xca\x4c\x8d\x0d(....)\x48\x8d\x15(....)\x4c\x8d\x05(....)\xe9(....)', re.S)


def text_at(image: Image, rva: int) -> str | None:
    raw = image.read(rva, 256).split(b'\0')[0]
    return raw.decode('latin1') if raw and all(32 <= c < 127 for c in raw) else None


def scan(image: Image) -> list[dict]:
    out = []
    for section in image.sections:
        if not section['code']:
            continue
        blob = image.data[section['raw']:section['raw'] + section['raw_size']]
        for m in PATTERN.finditer(blob):
            at = section['va'] + m.start()
            target = lambda k, end: at + end + struct.unpack('<i', m.group(k))[0]  # noqa: E731
            address, category, name, handler = target(1, 10), target(2, 17), target(3, 24), target(4, 29)
            category_text, name_text = text_at(image, category), text_at(image, name)
            if category_text is None or name_text is None:
                continue
            out.append(dict(thunk=hex(at), category=category_text, name=name_text, address=hex(address), handler=hex(handler)))
    return sorted(out, key=lambda d: int(d['thunk'], 16))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    rows = scan(Image(args.exe))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(rows, indent=1) + '\n', encoding='utf-8', newline='\n')
    print(f'{len(rows)} defines; game was not launched')
    return 0


if __name__ == '__main__':
    sys.exit(main())
