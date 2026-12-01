"""The release folder (tools/package_release.ps1, I4) against a stand-in build folder and suite record.

    python tests/test_package_release.py

- A packaged release holds exactly the three player files (the build's own bytes), RELEASE_README.md and SHA256SUMS;
  SHA256SUMS lists every other file with its real hash, sorted, without a byte order mark; the readme is the project's
  without its draft note, its text intact, with the version, the game build and the three hashes.
- Packaging again replaces the release with the new build's files.
- Refused, with the output folder left as it was: no suite record, a record that did not pass, a record of another DLL,
  a record of another game build, a build folder without one of the files, and an output folder holding a file the
  script did not make.
"""
import ctypes
import sys
import hashlib
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'tools' / 'package_release.ps1'
PLAYER = ('winmm.dll', 'stellaris_mt.dll', 'stellaris_mt.ini')
BUILD_ID = '4_6_0_6b23d65a'


def check(ok, message):
    if not ok:
        raise SystemExit(f'FAIL: {message}')


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def child_env():
    """Windows PowerShell builds its own module path; one inherited from pwsh 7 would hide its cmdlets."""
    return {k: v for k, v in os.environ.items() if k.upper() != 'PSMODULEPATH'}


class Bench:
    def __init__(self, base):
        self.base = Path(base)
        self.build = self.base / 'build-test'
        self.build.mkdir()
        self.out = self.base / 'release'
        self.record = self.base / 'validation_build-test.json'
        self.new_build()

    def new_build(self):
        for name in PLAYER:
            (self.build / name).write_bytes(os.urandom(2048) if name.endswith('.dll') else b'[features]\nall = on\n')
        self.write_record()

    def write_record(self, **change):
        record = dict(status='passed', build_id=BUILD_ID, game_label='Corona Borealis v4.6.0 (3d1a)',
                      dll_sha256=sha(self.build / 'stellaris_mt.dll'))
        record.update(change)
        self.record.write_text(json.dumps(record), encoding='utf-8-sig')

    def run(self):
        return subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(SCRIPT),
                               '-BuildDirectory', str(self.build), '-OutputDirectory', str(self.out),
                               '-ValidationRecord', str(self.record)], capture_output=True, text=True, timeout=120, env=child_env(), creationflags=NO_WINDOW)

    def release_state(self):
        return {p.name: sha(p) for p in sorted(self.out.iterdir())} if self.out.exists() else None


def check_release(bench, label):
    files = sorted(p.name for p in bench.out.iterdir())
    check(files == sorted(PLAYER + ('RELEASE_README.md', 'SHA256SUMS')), f'{label}: the release holds exactly its five files ({files})')
    for name in PLAYER:
        check((bench.out / name).read_bytes() == (bench.build / name).read_bytes(), f'{label}: {name} is the build\'s own bytes')
    sums = (bench.out / 'SHA256SUMS').read_bytes()
    check(not sums.startswith(b'\xef\xbb\xbf') and b'\r' not in sums and sums.endswith(b'\n'), f'{label}: SHA256SUMS is plain LF text')
    lines = sums.decode('ascii').splitlines()
    expected = [f'{sha(bench.out / name)}  {name}' for name in sorted(PLAYER + ('RELEASE_README.md',))]
    check(lines == expected, f'{label}: SHA256SUMS lists every file with its hash, sorted ({lines})')
    readme = (bench.out / 'RELEASE_README.md').read_bytes()
    check(not readme.startswith(b'\xef\xbb\xbf'), f'{label}: the readme has no byte order mark')
    text = readme.decode('utf-8')
    source = (ROOT / 'RELEASE_README.md').read_text(encoding='utf-8')
    body = re.sub(r'\A\s*<!--.*?-->\s*', '', source, flags=re.S).rstrip()
    check('<!--' not in text and text.startswith(body), f'{label}: the readme is the project\'s, without its draft note, text intact')
    version = (ROOT / 'VERSION').read_text(encoding='ascii').strip()
    facts = text[len(body):]
    check(f'Version {version}, for Corona Borealis v4.6.0 (3d1a)' in facts and all(sha(bench.build / n) in facts for n in PLAYER),
          f'{label}: the readme names the version, the game build and each file\'s hash ({facts})')


def main():
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as base:
        bench = Bench(base)
        result = bench.run()
        check(result.returncode == 0, f'packaged: the script passes ({result.stdout[-1500:]} {result.stderr[-1500:]})')
        check_release(bench, 'packaged')

        bench.new_build()
        result = bench.run()
        check(result.returncode == 0, f'packaged again: the script passes ({result.stderr[-1500:]})')
        check_release(bench, 'packaged again')

        kept = bench.release_state()
        refusals = [
            ('no suite record', lambda: bench.record.unlink(), 'No suite record'),
            ('a record that did not pass', lambda: bench.write_record(status='failed'), 'not passed'),
            ('a record of another DLL', lambda: bench.write_record(dll_sha256='0' * 64), 'not this build'),
            ('a record of another game build', lambda: bench.write_record(build_id='4_5_0_00000000'), 'not 4_6_0'),
            ('a build without its settings file', lambda: (bench.build / 'stellaris_mt.ini').unlink(), 'has no stellaris_mt.ini'),
            ('an output folder with a foreign file', lambda: (bench.out / 'owner_notes.txt').write_text('mine', encoding='utf-8'), 'did not make'),
        ]
        for label, spoil, reason in refusals:
            bench.new_build()
            spoil()
            before = bench.release_state()
            result = bench.run()
            check(result.returncode != 0 and reason in result.stdout + result.stderr, f'{label}: refused ({result.stdout[-800:]} {result.stderr[-800:]})')
            check(bench.release_state() == before, f'{label}: the output folder is left as it was')
            (bench.out / 'owner_notes.txt').unlink(missing_ok=True)
            check(bench.release_state() == kept, f'{label}: the last release is still there')
    print('test_package_release: the release folder (the build\'s three files, SHA256SUMS, the readme with its facts), packaged '
          'again, and six refusals that leave the output folder as it was')


if __name__ == '__main__':
    main()
