"""Read-only executable and save inventory. Never modifies the installation."""
import argparse
import hashlib
import json
import re
import zipfile
from pathlib import Path

import pefile


def inspect(executable: Path, output: Path, saves: Path | None):
    data = executable.read_bytes()
    pe = pefile.PE(data=data)
    output.mkdir(parents=True, exist_ok=True)
    sections = [dict(name=s.Name.rstrip(b'\0').decode(), rva=s.VirtualAddress,
                     virtual_size=s.Misc_VirtualSize, raw_offset=s.PointerToRawData,
                     raw_size=s.SizeOfRawData, characteristics=s.Characteristics)
                for s in pe.sections]
    imports = {d.dll.decode(): [i.name.decode() if i.name else f'ordinal:{i.ordinal}'
                               for i in d.imports]
               for d in getattr(pe, 'DIRECTORY_ENTRY_IMPORT', [])}
    debug = []
    for entry in getattr(pe, 'DIRECTORY_ENTRY_DEBUG', []):
        raw = data[entry.struct.PointerToRawData:entry.struct.PointerToRawData + entry.struct.SizeOfData]
        if raw.startswith(b'RSDS'):
            debug.append(dict(type='RSDS', guid=raw[4:20].hex(), age=int.from_bytes(raw[20:24], 'little'),
                              pdb=raw[24:].rstrip(b'\0').decode(errors='replace')))
    manifest = dict(executable=str(executable), sha256=hashlib.sha256(data).hexdigest(),
                    file_size=len(data), machine=hex(pe.FILE_HEADER.Machine),
                    timestamp=pe.FILE_HEADER.TimeDateStamp, image_base=hex(pe.OPTIONAL_HEADER.ImageBase),
                    image_size=pe.OPTIONAL_HEADER.SizeOfImage, entry_rva=hex(pe.OPTIONAL_HEADER.AddressOfEntryPoint),
                    sections=sections, imports=imports, debug=debug,
                    unwind_function_count=len(getattr(pe, 'DIRECTORY_ENTRY_EXCEPTION', [])))
    settings = executable.parent / 'launcher-settings.json'
    if settings.exists():
        launcher = json.loads(settings.read_text(encoding='utf-8-sig'))
        manifest['launcher_version'] = launcher.get('version')
    (output / 'installation.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    categories = {
        'threading': r'thread|parallel|mutex|semaphore|taskgraph|task.?pool|job.?system|task.?system',
        'simulation': r'modifier|workforce|popgroup|pop_group|economy|economic|pathfind|dailyupdate|monthlyupdate',
        'diagnostics': r'benchmark|gamestatetimer|commands_at_date|userdir|randomseed|incrementalsave|one_year|profil|batch|headless|debug_mode',
    }
    findings = {k: [] for k in categories}
    for match in re.finditer(rb'[\x20-\x7e]{5,}', data):
        value = match.group().decode()
        if len(value) > 2000:
            continue
        try:
            rva = pe.get_rva_from_offset(match.start())
        except pefile.PEFormatError:
            continue
        for category, pattern in categories.items():
            if re.search(pattern, value, re.I):
                findings[category].append(dict(rva=hex(rva), value=value))
    for category, entries in findings.items():
        (output / f'strings_{category}.json').write_text(json.dumps(entries, indent=2), encoding='utf-8')
    if saves:
        inventory = []
        for path in sorted(saves.rglob('*.sav')):
            record = dict(path=str(path), bytes=path.stat().st_size)
            try:
                with zipfile.ZipFile(path) as archive:
                    meta = archive.read('meta').decode('utf-8-sig')
                    record['meta'] = meta
            except (zipfile.BadZipFile, KeyError, UnicodeDecodeError) as exc:
                record['error'] = str(exc)
            inventory.append(record)
        (output / 'save_inventory.json').write_text(json.dumps(inventory, indent=2), encoding='utf-8')
    print(json.dumps({k: manifest[k] for k in ('launcher_version', 'sha256', 'file_size', 'machine', 'unwind_function_count')}, indent=2))
    print('String candidates:', {k: len(v) for k, v in findings.items()})


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--saves', type=Path)
    args = parser.parse_args()
    inspect(args.exe, args.output, args.saves)
