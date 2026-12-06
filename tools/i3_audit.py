"""I3, the final audit: the shipped product writes no game script or mod file and drops no file it should not.

The rule (BACKLOG, "Engine only"): the product never adds, changes, moves or deletes a script or mod file. It may read
them: the script watch reads the playset's event files once, read-only, to name each event's mod in its log
(src/script_watch_mods.cpp, the one reader). The shipped product is the three release files: the `winmm.dll` loader,
`stellaris_mt.dll` and `stellaris_mt.ini`. The audit proves, from the source that builds them and from the built
binaries:

1. Source. Every file API call in the sources that build the two binaries (read from `tools/build.ps1`, plus the
   project headers they include) is on the ALLOWED list below, with its count. A new call, or one in a new place, fails.
   The reader opens files for reading only: no write access, no create or truncate disposition, no delete on close.
2. Source. No string literal in those sources names a script, defines, localisation or mod path, or a script file type,
   except the reader's own READ_LITERALS, in the reader only.
3. Binaries. The import tables hold no API that creates folders, deletes, moves, copies or renames files, and every
   file API they import is one ALLOWED_IMPORTS or READ_IMPORTS explains (the reader's folder listing and its lookup
   of the Documents folder are the only read-only additions).
4. Binaries. No printable string (ASCII or UTF-16) names a script path or a script file type, except the reader's
   READ_STRINGS, and every file name the binaries carry is one the product owns or the mod list the reader reads.
5. Inventory. Every place the DLL touches the game in memory: the detoured routines and written code ranges, from
   `tools/hook_overlaps.py`'s tables against the reviewed manifest, and the define values it writes in memory.

Usage: i3_audit.py [--build-dir DIR] [--manifest MANIFEST] [--json]
Exit status 0 when every check passes, 1 otherwise. Reads only; writes nothing.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

import pefile

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import hook_overlaps  # noqa: E402  (the I2 hook and write tables: the one list of what the DLL patches)

# The release's two binaries, and the injector the sitting and the diagnostic use (not in the release zip).
SHIPPED = ("stellaris_mt.dll", "winmm.dll", "smt_inject.exe")

# File APIs a shipped source may call: (source, API) -> (count, what the call does). Anything else fails.
ALLOWED: dict[tuple[str, str], tuple[int, str]] = {
    ("src/build_guard.cpp", "CreateFileW"): (1, "opens stellaris.exe read-only to hash it (the build check)"),
    ("src/build_guard.cpp", "ReadFile"): (1, "reads stellaris.exe for the hash"),
    ("src/build_guard.cpp", "GetModuleFileNameW"): (1, "finds stellaris.exe's own path"),
    ("src/country_write_watch.cpp", "CreateFileW"): (1, "opens stellaris_mt_a3.jsonl: the A3 diagnostic only, which the "
                                                        "INI refuses (injector-only)"),
    ("src/country_write_watch.cpp", "WriteFile"): (1, "appends to stellaris_mt_a3.jsonl (diagnostic only)"),
    ("src/country_write_watch.cpp", "GetModuleFileNameW"): (1, "names a module in a diagnostic log line"),
    ("src/extension.cpp", "GetModuleFileNameW"): (4, "puts the diagnostic log, the save split's parallel list, the crash "
                                                      "evidence and the freed-block guard's log beside the DLL"),
    ("src/block_guard.cpp", "CreateFileW"): (1, "opens stellaris_mt_guard.log beside the DLL: the freed_block_guard "
                                                "diagnostic only, off in a fresh install"),
    ("src/block_guard.cpp", "WriteFile"): (1, "appends to stellaris_mt_guard.log (diagnostic only)"),
    ("src/crash_dump.cpp", "CreateFileW"): (2, "writes stellaris_mt_crash.dmp or stellaris_mt_heap.dmp beside the DLL when the "
                                               "game faults or mimalloc reports a corruption, and stellaris_mt_crash.log, one "
                                               "line per such event"),
    ("src/crash_dump.cpp", "WriteFile"): (2, "writes those lines to stellaris_mt_crash.log, and the dump's bytes (the "
                                             "minidump is written by this file, without dbghelp)"),
    ("src/save_split.cpp", "CreateFileW"): (2, "opens stellaris_mt_save_parallel.ini read-only when it exists: the "
                                               "sitting's list of save sections to split (save_split, off by default); and "
                                               "stellaris_mt_save_watch.jsonl beside the DLL, for appending, after a "
                                               "watched save (the save watch, diagnostic only)"),
    ("src/save_split.cpp", "ReadFile"): (1, "reads that list"),
    ("src/save_split.cpp", "WriteFile"): (1, "appends one line to stellaris_mt_save_watch.jsonl (diagnostic only)"),
    ("src/save_split.cpp", "GetModuleFileNameW"): (1, "finds the DLL's own folder for stellaris_mt_save_watch.jsonl"),
    ("src/modifier_links.cpp", "CreateFileW"): (1, "writes stellaris_mt_modifier_links.jsonl beside the DLL: one line per "
                                                  "Init Game link pass, replaced at each game start (mimalloc_heap)"),
    ("src/modifier_links.cpp", "WriteFile"): (1, "writes that line: the links, those skipped, the destroyed values"),
    ("src/modifier_links.cpp", "GetModuleFileNameW"): (1, "finds the DLL's own folder for stellaris_mt_modifier_links.jsonl"),
    ("src/dll_files.cpp", "CreateFileW"): (4, "appends to stellaris_mt.log beside the DLL (the GUI pass counts and the "
                                             "spam guard's lines, a few a month) and, through the same call, to "
                                             "stellaris_mt_script.log (the script watch's report, once a window), and opens stellaris_mt.ini beside the "
                                             "DLL read-only for the spam guard's [spam_guard] numbers; opens "
                                             "stellaris_mt_script.log for its size only, to rotate it at 5 MB into "
                                             "stellaris_mt_script.previous.log"),
    ("src/dll_files.cpp", "WriteFile"): (2, "writes one log line; writes the texture read-ahead's list of texture paths "
                                         "(stellaris_mt_textures.log) whole"),
    ("src/dll_files.cpp", "ReadFile"): (1, "reads stellaris_mt.ini (64 KB at most) and the texture read-ahead's list "
                                        "(8 MB at most)"),
    ("src/dll_files.cpp", "GetModuleFileNameW"): (1, "finds the DLL's own folder for those two files"),
    ("src/loader/winmm_proxy.cpp", "CreateFileW"): (4, "reads stellaris_mt.ini and the game's launcher-settings.json (its "
                                                   "version string, read-only); empties stellaris_mt.log or "
                                                   "stellaris_mt_start.txt, then appends to it (the start report; with "
                                                   "SMT_CONSOLE_FILE, the console's command line in that file); appends the "
                                                   "player's warning to the file SMT_WARNING_FILE names (the suites' sink, so "
                                                   "no test opens a window; a player's start shows the box)"),
    ("src/loader/winmm_proxy.cpp", "ReadFile"): (1, "reads stellaris_mt.ini and launcher-settings.json"),
    ("src/loader/winmm_proxy.cpp", "WriteFile"): (2, "writes stellaris_mt.log and stellaris_mt_start.txt, one short file each "
                                                 "per start; the warning to the suites' sink"),
    ("src/loader/winmm_proxy.cpp", "GetModuleFileNameW"): (1, "module_path: finds its own folder and stellaris.exe's path"),
    ("src/loader/winmm_proxy.cpp", "LoadLibraryExW"): (1, "loads stellaris_mt.dll by full path"),
    ("src/inject.cpp", "GetModuleFileNameW"): (1, "names the module that holds LoadLibraryW, to find it in the game"),
    ("src/inject.cpp", "LoadLibraryExW"): (1, "maps stellaris_mt.dll unresolved, to read its export offsets"),
    ("src/inject_main.cpp", "GetFullPathNameW"): (1, "makes the DLL argument an absolute path"),
    # The script watch's mod names: read only, once, on its own thread (src/script_watch_mods.hpp).
    ("src/script_watch_mods.cpp", "CreateFileW"): (1, "opens dlc_load.json, each enabled mod's descriptor and each "
                                                      "events/*.txt for reading only (GENERIC_READ, OPEN_EXISTING)"),
    ("src/script_watch_mods.cpp", "ReadFile"): (1, "reads those files to name each event's mod"),
    ("src/script_watch_mods.cpp", "FindFirstFileExW"): (1, "lists the base game's and each mod's events/ folder"),
    ("src/script_watch_mods.cpp", "FindNextFileW"): (1, "the same listing"),
    ("src/script_watch_mods.cpp", "SHGetFolderPathW"): (1, "finds the Documents folder, to read the Stellaris user folder's "
                                                           "mod list and descriptors"),
    ("src/script_watch_mods.cpp", "GetModuleFileNameW"): (1, "finds the game folder, to read the base game's events/"),
}
# The one source that reads script and mod files, and the literals it may hold to find them.
READ_LITERALS = {"src/script_watch_mods.cpp": {".txt", "Paradox Interactive", "dlc_load.json"}}
# What would let the reader write: write access, a disposition that creates or truncates, delete on close.
WRITE_ACCESS = re.compile(r"\b(?:GENERIC_WRITE|GENERIC_ALL|FILE_WRITE_DATA|FILE_APPEND_DATA|FILE_GENERIC_WRITE|"
                          r"FILE_ALL_ACCESS|CREATE_ALWAYS|CREATE_NEW|OPEN_ALWAYS|TRUNCATE_EXISTING|"
                          r"FILE_FLAG_DELETE_ON_CLOSE|DELETE)\b")
FILE_API = re.compile(
    r"\b(CreateFile[AW]?|CreateFile2|OpenFile|ReOpenFile|ReadFile(?:Ex)?|WriteFile(?:Ex)?|CreateFileMapping[AW]?|"
    r"fopen|_wfopen|_fsopen|_wfsopen|freopen|_wfreopen|_open|_wopen|_sopen|_wsopen|(?:std::)?(?:[io]?fstream)|"
    r"filesystem::\w+|CreateDirectory\w*|RemoveDirectory\w*|DeleteFile\w*|MoveFile\w*|CopyFile\w*|ReplaceFile\w*|"
    r"FindFirstFile\w*|FindNextFile\w*|SetFileAttributes\w*|GetPrivateProfile\w*|WritePrivateProfile\w*|"
    r"SHGetKnownFolderPath|SHGetFolderPath\w*|SHGetSpecialFolderPath\w*|LoadLibrary\w*|GetModuleFileName\w*|"
    r"GetFullPathName\w*)\s*[(<{]")

# Script, defines, localisation and mod paths, and the file types mods edit.
SCRIPT_PATH = re.compile(
    r"(?i)(?:^|[\\/\"' ])(?:common|events|localisation|localization|interface|gfx|map|flags|prescripted_countries|"
    r"history|music|sound|mod)[\\/]|\.(?:txt|yml|yaml|mod|gui|gfx|asset|shader|csv)\b|descriptor\.mod|"
    r"Paradox Interactive|dlc_load\.json|settings\.txt|game_data\.json")
# File names the product owns. Any other `name.ext` with a file extension in a binary is reported.
OWNED_FILES = {"stellaris_mt.dll", "stellaris_mt.ini", "stellaris_mt.log", "stellaris_mt_a3.jsonl", "stellaris_mt_save_parallel.ini",
               "stellaris_mt_save_watch.jsonl", "stellaris_mt_crash.log", "stellaris_mt_crash.dmp", "stellaris_mt_heap.dmp",
               "stellaris_mt_guard.log", "stellaris_mt_modifier_links.jsonl", "stellaris_mt_script.log", "stellaris_mt_textures.log",
               "stellaris_mt_script.previous.log", "stellaris_mt_clock.csv", "stellaris_mt_start.txt", "stellaris.exe"}


def owned(text: str) -> bool:
    """The text is exactly one of the product's own file names (a printable byte stored just before a string may join
    its run). The per-subsystem clock's CSV is the product's own file beside the DLL: a .csv anywhere else is still a
    file type mods edit."""
    text = text.lower()
    return text in OWNED_FILES or text[1:] in OWNED_FILES
FILE_NAME = re.compile(r"(?i)\b[\w.-]+\.(?:dll|ini|log|jsonl|json|exe|txt|yml|mod|sav|csv|zip)\b")
# System modules a binary may name (imports and runtime lookups by name). Not files the product drops.
SYSTEM_MODULES = re.compile(r"(?i)^(?:kernel32|kernelbase|ntdll|advapi32|user32|bcrypt|psapi|winmm|ucrtbase|dbghelp|shell32|"
                            r"api-ms-win-[\w-]+|msvcrt|libgcc_s_seh-1|libstdc\+\+-6|libwinpthread-1)\.dll$")

# Imports that would let a binary create, delete, move, copy or list files, or find the user's folders. The reader's
# three read-only imports (READ_IMPORTS) are checked first and explained.
FORBIDDEN_IMPORTS = re.compile(
    r"^(?:CreateDirectory\w*|RemoveDirectory\w*|DeleteFile\w*|MoveFile\w*|CopyFile\w*|ReplaceFile\w*|"
    r"FindFirstFile\w*|FindNextFile\w*|SetFileAttributes\w*|SetFileInformationByHandle|GetPrivateProfile\w*|"
    r"WritePrivateProfile\w*|SHGetKnownFolderPath|SHGetFolderPath\w*|SHGetSpecialFolderPath\w*|SHFileOperation\w*|"
    r"_wfopen|fopen|_fsopen|_wfsopen|freopen|_wfreopen|_open|_wopen|_sopen\w*|_wsopen\w*|_wmkdir|_mkdir|"
    r"_wremove|remove|_wrename|rename|_wunlink|_unlink|_findfirst\w*|_wfindfirst\w*)$")
# File APIs a binary may import, and why. Third-party entries come from mimalloc and the mingw C runtime.
ALLOWED_IMPORTS = {
    "CreateFileW": "the build check reads stellaris.exe; the loader reads the INI and writes its log; the diagnostic log; "
                   "the save split reads its parallel list; the crash evidence writes its dumps and log",
    "ReadFile": "the same reads",
    "WriteFile": "the loader's log, the diagnostic log, the crash log and the crash dumps; the C runtime's console output (no console in the game)",
    "GetFileSizeEx": "the loader sizes the INI before reading it",
    "GetModuleFileNameW": "own folder and the game's path",
    "GetFullPathNameA": "mimalloc's realpath (alloc.c), unused by this project",
    "GetFullPathNameW": "the injector makes the DLL argument an absolute path",
    "LoadLibraryA": "mimalloc loads system DLLs by name (ntdll, kernel32, psapi) for optional APIs",
    "LoadLibraryExW": "the loader loads stellaris_mt.dll by full path",
}
# Read-only imports of the script watch's reader, which FORBIDDEN_IMPORTS would otherwise refuse by their family name.
READ_IMPORTS = {
    "FindFirstFileExW": "lists the base game's and each mod's events/ folder (script_watch_mods.cpp)",
    "FindNextFileW": "the same listing",
    "SHGetFolderPathW": "finds the Documents folder for the mod list and descriptors (script_watch_mods.cpp)",
}
# Strings the reader carries to find what it reads; and the one file it reads that the product does not own.
READ_STRINGS = {"Paradox Interactive", "dlc_load.json"}
# The game's launcher-settings.json is read by the loader for the game's version string (the start report), read-only.
READ_FILES = {"dlc_load.json", "launcher-settings.json"}
# Windows' own programs the loader starts for the start-up console (a console host and its shell, from the system
# folder): not files the product drops or edits.
SYSTEM_PROGRAMS = {"conhost.exe", "cmd.exe"}
# The project's own web pages, which the start report links to (its issue forms end in .yml): addresses, not paths.
PROJECT_LINK = "https://github.com/VFacure/Stellaris-Multithreading"
FILE_IMPORT = re.compile(r"^(?:CreateFile\w*|OpenFile|ReOpenFile|ReadFile\w*|WriteFile\w*|GetFileSize\w*|"
                         r"GetFullPathName\w*|GetModuleFileName\w*|LoadLibrary\w*|CreateFileMapping\w*|"
                         r"MapViewOfFile\w*|GetTempPath\w*|GetTempFileName\w*)$")


def shipped_sources(build_script: Path) -> dict[str, list[Path]]:
    """The project sources each shipped binary is compiled from, read from the build script's command lines."""
    found: dict[str, list[Path]] = {}
    for line in build_script.read_text(encoding="utf-8").splitlines():
        target = re.search(r'-o\s+"\$out\\([\w.]+)"', line)
        if not target or target.group(1) not in SHIPPED:
            continue
        found[target.group(1)] = [ROOT / "src" / name.replace("\\", "/")
                                  for name in re.findall(r'"\$projectRoot\\src\\([\w\\.]+\.cpp)"', line)]
    missing = set(SHIPPED) - set(found)
    if missing:
        raise SystemExit(f"{build_script}: no build line for {', '.join(sorted(missing))}")
    return found


def with_headers(sources: list[Path]) -> list[Path]:
    """The sources plus every project header they include, transitively."""
    seen: dict[Path, None] = {}
    queue = list(sources)
    while queue:
        path = queue.pop()
        if path in seen or not path.exists():
            continue
        seen[path] = None
        for name in re.findall(r'^\s*#\s*include\s+"([^"]+)"', path.read_text(encoding="utf-8", errors="replace"), re.M):
            for folder in (path.parent, ROOT / "src"):
                candidate = (folder / name).resolve()
                if candidate.exists():
                    queue.append(candidate)
                    break
    return sorted(seen)


def strip_comments(text: str) -> tuple[str, list[str]]:
    """The code with comments blanked, and its string literals (escapes kept as written)."""
    code, literals, i, n = [], [], 0, len(text)
    while i < n:
        if text.startswith("//", i):
            end = text.find("\n", i)
            i = n if end < 0 else end
        elif text.startswith("/*", i):
            end = text.find("*/", i + 2)
            i = n if end < 0 else end + 2
        elif text[i] in "\"'":
            quote, j = text[i], i + 1
            while j < n and text[j] != quote:
                j += 2 if text[j] == "\\" else 1
            if quote == '"':
                literals.append(text[i + 1:j])
            code.append(text[i:j + 1])
            i = j + 1
        else:
            code.append(text[i])
            i += 1
    return "".join(code), literals


def relative(path: Path) -> str:
    return path.resolve().relative_to(ROOT).as_posix()


def check_sources(files: list[Path]) -> tuple[list[str], list[dict]]:
    problems, calls = [], []
    counts: dict[tuple[str, str], int] = {}
    for path in files:
        code, literals = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
        name = relative(path)
        for match in FILE_API.finditer(code):
            api = match.group(1)
            counts[(name, api)] = counts.get((name, api), 0) + 1
        for literal in literals:
            if (SCRIPT_PATH.search(literal) and literal not in READ_LITERALS.get(name, ()) and not owned(literal) and
                    literal.find(PROJECT_LINK) != 0):
                problems.append(f"{name}: string literal names a script or mod path: \"{literal}\"")
        if name in READ_LITERALS:
            for match in WRITE_ACCESS.finditer(code):
                problems.append(f"{name}: the reader opens a file for writing or deleting ({match.group()})")
    for key, count in sorted(counts.items()):
        allowed = ALLOWED.get(key)
        if not allowed:
            problems.append(f"{key[0]}: {key[1]} is not an allowed file API there ({count} call(s))")
        elif allowed[0] != count:
            problems.append(f"{key[0]}: {key[1]} is called {count} time(s), the audit allows {allowed[0]}")
        calls.append({"source": key[0], "api": key[1], "count": count, "why": allowed[1] if allowed else None})
    for key in ALLOWED:
        if key not in counts and (ROOT / key[0]) in files:
            problems.append(f"{key[0]}: allowed {key[1]} call no longer exists; update the audit")
    return problems, calls


def binary_strings(data: bytes) -> set[str]:
    ascii_strings = {m.group().decode("ascii") for m in re.finditer(rb"[\x20-\x7e]{5,}", data)}
    wide = {m.group().decode("utf-16-le") for m in re.finditer(rb"(?:[\x20-\x7e]\x00){5,}", data)}
    return ascii_strings | wide


def check_imports(name: str, imports: dict[str, set[str]]) -> tuple[list[str], list[str]]:
    problems, file_apis = [], []
    for module, functions in sorted(imports.items()):
        for function in sorted(functions):
            if function in READ_IMPORTS:
                file_apis.append(function)
            elif FORBIDDEN_IMPORTS.match(function):
                problems.append(f"{name}: imports {module}!{function}, which can create, delete, move, copy or list files")
            elif FILE_IMPORT.match(function):
                file_apis.append(function)
                if function not in ALLOWED_IMPORTS:
                    problems.append(f"{name}: imports file API {module}!{function}, which the audit does not explain")
    return problems, file_apis


def check_strings(name: str, strings: set[str]) -> tuple[list[str], list[str]]:
    problems, files = [], set()
    for text in strings:
        # A printable byte stored just before a string may join its run: the link at its first or second character.
        if text.find(PROJECT_LINK) in (0, 1):
            continue
        if SCRIPT_PATH.search(text) and len(text) < 300 and text not in READ_STRINGS and not owned(text):
            problems.append(f"{name}: string names a script or mod path: {text!r}")
        for match in FILE_NAME.finditer(text):
            file_name = match.group().lower()
            # A printable byte stored just before a string joins its run ("xstellaris_mt.dll"): one such character.
            known = OWNED_FILES | READ_FILES | SYSTEM_PROGRAMS
            if file_name not in known and file_name[1:] in known:
                file_name = file_name[1:]
            if (file_name in OWNED_FILES or file_name in READ_FILES or file_name in SYSTEM_PROGRAMS or
                    SYSTEM_MODULES.match(file_name)):
                files.add(file_name)
            elif not re.match(r"(?i)^[\w-]+\.(?:c|cpp|h|hpp)$", file_name):
                problems.append(f"{name}: names a file the product does not own: {match.group()!r} in {text!r}")
    return problems, sorted(files)


def read_imports(path: Path) -> dict[str, set[str]]:
    pe = pefile.PE(str(path), fast_load=True)
    try:
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
        return {entry.dll.decode(): {i.name.decode() for i in entry.imports if i.name}
                for entry in getattr(pe, "DIRECTORY_ENTRY_IMPORT", [])}
    finally:
        pe.close()  # pefile maps the file; an open map keeps it from being replaced or deleted


def inventory(manifest: dict) -> dict:
    """Every in-memory touch with every offered feature on (observers and the diagnostic included)."""
    active = hook_overlaps.feature_set(manifest, True, None)
    hooks = []
    for features, path in hook_overlaps.HOOKS:
        on = [f for f in features if f in active]
        if not on or path.split(".")[0] not in manifest:
            continue
        for name, value in hook_overlaps.resolve(manifest, path):
            hooks.append({"rva": hex(hook_overlaps.routine_rva(value)), "routine": name, "features": on})
    writes = []
    for i, patch in enumerate(manifest.get("code_patches", [])):
        if patch["feature"] in active:
            writes.append({"site": patch["site"], "bytes": len(patch["original"]) // 2, "feature": patch["feature"],
                           "where": f"code_patches[{i}]"})
    for feature, path, fixed in hook_overlaps.WRITES:
        if feature not in active or path.split(".")[0] not in manifest:
            continue
        for name, value in hook_overlaps.resolve(manifest, path):
            if isinstance(value, dict):
                length = fixed or (len(value["original"]) // 2 if "original" in value else value["length"])
                site = value["site"]
            else:
                length, site = fixed, value
            writes.append({"site": site, "bytes": length, "feature": feature, "where": name})
    defines = [{"define": f"{d['section']}.{d['name']}", "global_rva": d["global_rva"], "vanilla": d["vanilla"],
                "tuned": d["tuned"]} for d in manifest.get("defines", {}).get("values", [])
               if "define_tuning" in active]
    return {"hooks": hooks, "code_writes": writes, "define_writes": defines}


def audit(build_dir: Path, manifest_path: Path) -> dict:
    problems: list[str] = []
    sources = shipped_sources(ROOT / "tools" / "build.ps1")
    files = with_headers([p for paths in sources.values() for p in paths])
    source_problems, calls = check_sources(files)
    problems += source_problems
    binaries = {}
    for name in SHIPPED:
        path = build_dir / name
        if not path.exists():
            problems.append(f"{path}: not built")
            continue
        import_problems, file_apis = check_imports(name, read_imports(path))
        string_problems, file_names = check_strings(name, binary_strings(path.read_bytes()))
        problems += import_problems + string_problems
        binaries[name] = {"file_imports": file_apis, "file_names": file_names}
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    return {"build_id": manifest["build_id"], "build_dir": str(build_dir), "sources": [relative(p) for p in files],
            "file_calls": calls, "binaries": binaries, "touches": inventory(manifest), "problems": problems}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-merged")
    parser.add_argument("--manifest", type=Path, default=ROOT / "research/builds/4_6_0_6b23d65a/manifest.json")
    parser.add_argument("--json", action="store_true")
    arguments = parser.parse_args()
    result = audit(arguments.build_dir, arguments.manifest)
    if arguments.json:
        print(json.dumps(result, indent=2))
    else:
        touches = result["touches"]
        print(f"{result['build_id']} ({result['build_dir']}): {len(result['sources'])} shipped sources, "
              f"{len(result['file_calls'])} file API sites, {len(touches['hooks'])} hook entries, "
              f"{len(touches['code_writes'])} code writes, {len(touches['define_writes'])} define writes")
        for name, binary in result["binaries"].items():
            print(f"  {name}: file imports {', '.join(binary['file_imports'])}; names {', '.join(binary['file_names'])}")
        for problem in result["problems"]:
            print(f"  FINDING: {problem}")
        print("passed" if not result["problems"] else f"failed: {len(result['problems'])} finding(s)")
    return 1 if result["problems"] else 0


if __name__ == "__main__":
    sys.exit(main())
