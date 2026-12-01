r"""smt_install.exe as the player runs it, on fake game folders (never the real game).

Usage: python tests/test_installer_cli.py BUILD_DIRECTORY\smt_install.exe

- `contents` names the loader and the DLL that tools/build.ps1 wrote beside it, by size and SHA-256, and the version
  in VERSION: the installer carries exactly the tested files.
- `install` on a folder whose stellaris.exe is not a supported build is refused with exit 4 and changes nothing; a
  folder without stellaris.exe gives exit 3; `uninstall` and `status` on a folder with nothing installed give exit 7;
  an unknown command gives exit 2.
"""
import ctypes
import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)


def snapshot(folder: Path):
    return {str(p.relative_to(folder)): p.read_bytes() if p.is_file() else None for p in sorted(folder.rglob('*'))}


def main():
    installer = Path(sys.argv[1]).resolve()
    build = installer.parent
    version = (Path(__file__).resolve().parent.parent / 'VERSION').read_text().strip()
    failures = []

    def run(*arguments):
        # stdin is closed and the console is shared, so the installer never waits for Enter.
        done = subprocess.run([str(installer), *arguments], capture_output=True, text=True, encoding='utf-8',
                              stdin=subprocess.DEVNULL, timeout=60, creationflags=NO_WINDOW)
        return done.returncode, done.stdout

    def check(ok, why):
        if not ok:
            failures.append(why)

    code, out = run('contents')
    rows = {line.split()[0]: line.split()[1:] for line in out.splitlines() if line.strip()}
    check(code == 0 and rows.get('version') == [version], f'contents names version {version}: {out!r}')
    for name in ('winmm.dll', 'stellaris_mt.dll'):
        data = (build / name).read_bytes()
        check(rows.get(name) == [str(len(data)), hashlib.sha256(data).hexdigest()], f'the installer carries the built {name}')
    code, out = run('--version')
    check(code == 0 and out.strip().endswith(version), f'--version: {out!r}')

    with tempfile.TemporaryDirectory(prefix='smt_installer_cli_') as temp:
        game = Path(temp) / 'Stellaris'
        game.mkdir()
        (game / 'stellaris.exe').write_bytes(b'not a supported build')
        (game / 'steam_api64.dll').write_bytes(b'a game file')
        before = snapshot(game)
        code, out = run('install', '--game', str(game), '--replace')
        check(code == 4 and 'not supported' in out and snapshot(game) == before, f'unsupported build refused, nothing changed: {code} {out!r}')
        code, out = run('install', '--game', str(Path(temp) / 'missing'))
        check(code == 3, f'no stellaris.exe gives exit 3: {code} {out!r}')
        code, out = run('uninstall', '--game', str(game))
        check(code == 7 and snapshot(game) == before, f'uninstall with nothing installed gives exit 7: {code} {out!r}')
        code, out = run('status', '--game', str(game))
        check(code == 7 and 'Installed: no' in out, f'status with nothing installed gives exit 7: {code} {out!r}')
        code, out = run('frobnicate')
        check(code == 2, f'an unknown command gives exit 2: {code} {out!r}')

    for failure in failures:
        print('FAIL:', failure)
    if failures:
        sys.exit(1)
    print(f'installer command line: carries the built loader and DLL ({version}); refusals change nothing')


if __name__ == '__main__':
    main()
