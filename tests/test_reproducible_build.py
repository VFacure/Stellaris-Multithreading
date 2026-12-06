"""Reproducible builds: the shipped files of a build folder rebuild byte for byte.

    python tests/test_reproducible_build.py <build folder>

- Rebuilds the files a release or the installer ships (tools/build.ps1 -ReleaseOnly; with -Stable when the folder's
  winmm.dll is its stable loader) into a fresh folder beside the given one, <name>-reproduce, which this test makes and
  clears itself, and compares each file with the given folder's copy byte for byte. On a difference it names the file,
  the PE section and the first differing offset.
- Checks that no rebuilt file names this checkout's folder, the toolchain's folder or the user's home folder, in any of
  the forms a path takes in a binary (backslashes, forward slashes, doubled backslashes; any case). With the same bytes
  from one folder, that is what makes a build of the same commit from another folder or machine, with the same
  toolchain, give the same bytes.
"""
import ctypes
import hashlib
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

import pefile

# Child processes never open a console window (see tests/test_package_release.py).
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'tools' / 'build.ps1'
SHIPPED = ('stellaris_mt.dll', 'winmm.dll', 'winmm_stable.dll', 'smt_inject.exe', 'smt_install.exe', 'stellaris_mt.ini')
MARKER = '.made_by_test_reproducible_build'
BUILD_MINUTES = 40


def check(ok, message):
    if not ok:
        raise SystemExit(f'FAIL: {message}')


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def first_difference(a: bytes, b: bytes) -> str:
    """Where two files first differ: the offset, and the PE section holding it when both are images."""
    if len(a) != len(b):
        return f'sizes {len(a)} and {len(b)}'
    offset = next(i for i in range(len(a)) if a[i] != b[i])
    where = 'outside the sections'
    try:
        pe = pefile.PE(data=a, fast_load=True)
        if offset < pe.OPTIONAL_HEADER.SizeOfHeaders:
            where = 'the headers'
        for section in pe.sections:
            if section.PointerToRawData <= offset < section.PointerToRawData + section.SizeOfRawData:
                where = f'section {section.Name.rstrip(bytes(1)).decode(errors="replace")}'
    except pefile.PEFormatError:
        where = 'a text file'
    return f'offset 0x{offset:x}, in {where}'


def path_forms(path: Path) -> list[bytes]:
    """A folder as a binary may hold it, lower case: backslashes, forward slashes, doubled backslashes."""
    text = str(path).rstrip('\\/')
    forms = {text, text.replace('\\', '/'), text.replace('\\', '\\\\')}
    return sorted(form.lower().encode('utf-8') for form in forms)


def toolchain_folder() -> Path:
    """The toolchain build.ps1 uses by default, as clang finds it (links resolved), from its resource folder
    (<toolchain>/lib/clang/<version>)."""
    default = re.search(r'\[string\]\$Toolchain = "\$PSScriptRoot\\\.\.\\([^"]+)"', SCRIPT.read_text(encoding='utf-8'))
    check(default is not None, f'{SCRIPT} names no default toolchain')
    compiler = ROOT / default.group(1) / 'bin' / 'clang++.exe'
    check(compiler.exists(), f'no toolchain at {compiler}')
    resource = subprocess.run([str(compiler), '-print-resource-dir'], capture_output=True, text=True, timeout=60,
                              creationflags=NO_WINDOW).stdout.strip()
    check(bool(resource), 'clang did not name its resource folder')
    return Path(resource).parents[2]


def shell():
    pwsh = shutil.which('pwsh')
    if pwsh:
        return [pwsh, '-NoProfile', '-File']
    return ['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File']


def child_env():
    """Windows PowerShell builds its own module path; one inherited from pwsh 7 would hide its cmdlets."""
    return {k: v for k, v in os.environ.items() if k.upper() != 'PSMODULEPATH'}


def main():
    check(len(sys.argv) == 2, 'usage: test_reproducible_build.py <build folder>')
    build = Path(sys.argv[1]).resolve()
    for name in SHIPPED:
        check((build / name).is_file(), f'{build} has no {name}; build it with tools/build.ps1 first')
    stable = (build / 'winmm.dll').read_bytes() == (build / 'winmm_stable.dll').read_bytes()

    again = build.parent / f'{build.name}-reproduce'
    if again.exists():
        check((again / MARKER).is_file(), f'{again} exists and this test did not make it; nothing was changed')
        shutil.rmtree(again)
    again.mkdir()
    (again / MARKER).write_text('Made and cleared by tests/test_reproducible_build.py.\n', encoding='ascii')

    started = time.monotonic()
    command = shell() + [str(SCRIPT), '-OutputDirectory', str(again), '-ReleaseOnly'] + (['-Stable'] if stable else [])
    built = subprocess.run(command, capture_output=True, text=True, timeout=BUILD_MINUTES * 60, cwd=ROOT,
                           env=child_env(), creationflags=NO_WINDOW)
    minutes = (time.monotonic() - started) / 60
    check(built.returncode == 0, f'the rebuild failed (exit {built.returncode}): {built.stdout[-1500:]} {built.stderr[-1500:]}')

    for name in SHIPPED:
        first, second = (build / name).read_bytes(), (again / name).read_bytes()
        if first != second:  # the message reads the difference, so it is built only when there is one
            check(False, f'{name} rebuilt with other bytes ({sha(build / name)[:16]} then {sha(again / name)[:16]}): '
                         f'{first_difference(first, second)}')

    folders = {'this checkout': ROOT, 'the toolchain': toolchain_folder(), 'the home folder': Path.home()}
    for name in SHIPPED:
        data = (again / name).read_bytes().lower()
        for label, folder in folders.items():
            for form in path_forms(folder):
                at = data.find(form)
                check(at < 0, f'{name} names {label} ({form.decode()!r} at 0x{at:x}): a build from another folder would '
                              f'differ there')

    kind = 'the stable loader as winmm.dll, ' if stable else ''
    print(f'test_reproducible_build: {len(SHIPPED)} shipped files ({kind}rebuilt in {minutes:.1f} min) are byte for byte '
          f'the build folder\'s, and none names this checkout, the toolchain or the home folder; '
          f'stellaris_mt.dll {sha(build / "stellaris_mt.dll")[:16]}')


if __name__ == '__main__':
    main()
