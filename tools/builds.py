"""Which reviewed build an executable is, by its SHA-256: its build id, manifest and private folder."""
from __future__ import annotations

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def build_id_for(sha256: str) -> str:
    """The build id whose manifest names this executable; raises when none does."""
    for manifest in sorted((ROOT / 'research' / 'builds').glob('*/manifest.json')):
        try:
            if json.loads(manifest.read_text(encoding='utf-8'))['executable']['sha256'] == sha256:
                return manifest.parent.name
        except (KeyError, ValueError):
            continue
    raise SystemExit(f'No reviewed build manifest names the executable {sha256[:16]}...')


def manifest_path(sha256: str) -> Path:
    return ROOT / 'research' / 'builds' / build_id_for(sha256) / 'manifest.json'


def private_dir(sha256: str) -> Path:
    return ROOT / 'research' / 'private' / build_id_for(sha256)


INSTALLED_GAME = Path(r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
ARCHIVE = Path.home() / 'Documents' / 'Paradox Interactive' / 'Stellaris' / 'stellaris_mt_exe_archive'


def executable_for(build_id: str) -> Path | None:
    """A copy of the build's own executable: the project's private copy, the installer's archive, or the installed game
    when it is that build (checked by SHA-256). None when no copy is at hand."""
    import hashlib
    wanted = json.loads((ROOT / 'research' / 'builds' / build_id / 'manifest.json').read_text(encoding='utf-8'))['executable']['sha256']
    candidates = sorted((ROOT / 'research' / 'private' / build_id / 'exe').glob('*.exe')) + [ARCHIVE / f'{build_id}.exe', INSTALLED_GAME]
    for path in candidates:
        if path.exists() and hashlib.sha256(path.read_bytes()).hexdigest() == wanted:
            return path
    return None


def defines_map(sha256: str) -> list[dict]:
    """The build's defines (tools/defines_map.py writes it into the build's private folder)."""
    path = private_dir(sha256) / 'defines_map.json'
    if not path.exists():
        raise SystemExit(f'{path} is missing: run tools/defines_map.py --exe <stellaris.exe> --output {path}')
    return json.loads(path.read_text(encoding='utf-8'))
