"""I3, the final audit: tools/i3_audit.py passes on the built product and catches what it must.

Usage: test_i3_audit.py BUILD_DIRECTORY

- The audit passes on the build folder's stellaris_mt.dll and winmm.dll, the sources tools/build.ps1 builds them from,
  and the 4.6.0 manifest; its inventory lists the define writes and a hook for every hooked feature.
- Each mutation is caught. Every one runs on a scratch copy or on in-memory data; no project file is changed.
  Source: a shipped source that opens a defines file, one more CreateFileW in the loader, an allowed call removed, a
  string literal naming a localisation file. Imports: DeleteFileW, and an unexplained GetTempPathW. Strings: a script
  path, a mod descriptor, and a file the product does not own. Binaries: a copied DLL with a script path appended.
"""
from __future__ import annotations

import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import i3_audit  # noqa: E402

MANIFEST = ROOT / "research" / "builds" / "4_6_0_6b23d65a" / "manifest.json"


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def check(ok: bool, message: str) -> None:
    if not ok:
        fail(message)


def main() -> int:
    if len(sys.argv) != 2:
        fail("usage: test_i3_audit.py BUILD_DIRECTORY")
    build = Path(sys.argv[1])
    cases = mutations = 0

    result = i3_audit.audit(build, MANIFEST)
    check(not result["problems"], f"the audit fails on the built product: {result['problems']}")
    touches = result["touches"]
    check(len(touches["define_writes"]) == 3, "the inventory does not list the three tuned defines")
    hooked = {f for hook in touches["hooks"] for f in hook["features"]}
    for feature in ("define_tuning", "research_cadence", "scripted_trigger_cache", "save_fast_writer"):
        check(feature in hooked, f"the inventory lists no hook for {feature}")
    check("src/loader/winmm_proxy.cpp" in result["sources"] and "src/extension.cpp" in result["sources"],
          "the shipped sources were not read from build.ps1")
    cases += 1

    def caught(problems: list[str], word: str, what: str) -> None:
        nonlocal mutations
        check(any(word in p for p in problems), f"mutation not caught: {what} ({problems})")
        mutations += 1

    sources = [ROOT / s for s in result["sources"]]
    with tempfile.TemporaryDirectory() as scratch:
        scratch_root = Path(scratch).resolve()

        def mutated_source(relative: str, change) -> list[str]:
            # The copy sits at the same relative path under a scratch root, so the allow list still names it.
            original = ROOT / relative
            copy = scratch_root / relative
            copy.parent.mkdir(parents=True, exist_ok=True)
            copy.write_text(change(original.read_text(encoding="utf-8")), encoding="utf-8")
            saved = i3_audit.ROOT
            i3_audit.ROOT = scratch_root
            try:
                others = [scratch_root / s.relative_to(ROOT) for s in sources if s != original]
                for other in others:
                    if not other.exists():
                        other.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copyfile(ROOT / other.relative_to(scratch_root), other)
                problems, _ = i3_audit.check_sources(others + [copy])
            finally:
                i3_audit.ROOT = saved
                copy.write_text(original.read_text(encoding="utf-8"), encoding="utf-8")
            return problems

        defines = 'void smt_ship_define() { FILE* f=std::fopen("common/defines/00_smt.txt","w"); (void)f; }\n'
        problems = mutated_source("src/define_tuning.cpp", lambda text: text + defines)
        caught(problems, "fopen is not an allowed", "a DLL source that opens a file")
        caught(problems, "script or mod path", "a DLL source that names a defines file")
        caught(mutated_source("src/loader/winmm_proxy.cpp",
                              lambda text: text + "HANDLE smt_extra() { return CreateFileW(L\"x\",0,0,nullptr,0,0,nullptr); }\n"),
               "called 5 time(s)", "a fifth CreateFileW in the loader")
        caught(mutated_source("src/build_guard.cpp", lambda text: text.replace("ReadFile(", "ReadFileNot(")),
               "no longer exists", "the build check's ReadFile removed")
        caught(mutated_source("src/extension.cpp",
                              lambda text: text + 'const char* smt_name="localisation/english/smt_l_english.yml";\n'),
               "script or mod path", "a string literal naming a localisation file")
        # The one reader of script and mod files opens them for reading only, and its literals stay in it.
        caught(mutated_source("src/script_watch_mods.cpp", lambda text: text.replace("GENERIC_READ,", "GENERIC_READ | GENERIC_WRITE,")),
               "for writing", "the script watch's reader opening a file for writing")
        caught(mutated_source("src/script_watch_mods.cpp", lambda text: text.replace("OPEN_EXISTING", "OPEN_ALWAYS")),
               "for writing", "the script watch's reader creating a file it opens")
        caught(mutated_source("src/extension.cpp", lambda text: text + 'const wchar_t* smt_list=L"dlc_load.json";\n'),
               "script or mod path", "the reader's literal in another source")
        # A comment that names a script path is not a literal and is not a finding.
        check(not mutated_source("src/extension.cpp", lambda text: text + "// never writes common/defines/x.txt\n"),
              "a comment was read as a string literal")
        cases += 1

        caught(i3_audit.check_imports("x.dll", {"KERNEL32.dll": {"CreateFileW", "DeleteFileW"}})[0],
               "can create, delete", "an import of DeleteFileW")
        caught(i3_audit.check_imports("x.dll", {"KERNEL32.dll": {"FindFirstFileW", "MoveFileExW"}})[0],
               "can create, delete", "a listing or move outside the reader's three read imports")
        check(not i3_audit.check_imports("x.dll", {"KERNEL32.dll": {"FindFirstFileExW", "FindNextFileW"},
                                                   "SHELL32.dll": {"SHGetFolderPathW"}})[0],
              "the reader's read-only imports were reported")
        caught(i3_audit.check_imports("x.dll", {"KERNEL32.dll": {"GetTempPathW"}})[0],
               "does not explain", "an unexplained file API import")
        caught(i3_audit.check_strings("x.dll", {"mod/smt/common/scripted_triggers/smt.txt"})[0],
               "script or mod path", "a script path string")
        caught(i3_audit.check_strings("x.dll", {"descriptor.mod"})[0], "script or mod path", "a mod descriptor string")
        caught(i3_audit.check_strings("x.dll", {"smt_cache.json"})[0], "does not own", "a file the product does not own")
        check(not i3_audit.check_strings("x.dll", {"xstellaris_mt.dll", "kernel32.dll", "stellaris_mt.log"})[0],
              "an owned file or a system module was reported")

        binaries = scratch_root / "binaries"
        binaries.mkdir()
        for name in i3_audit.SHIPPED:
            shutil.copyfile(build / name, binaries / name)
        with open(binaries / "stellaris_mt.dll", "ab") as dll:
            dll.write("events/smt_events.txt".encode("utf-16-le"))
        caught(i3_audit.audit(binaries, MANIFEST)["problems"], "script or mod path",
               "a built DLL carrying a script path (UTF-16)")
        cases += 1

    print(f"I3 audit: {cases} checks, {mutations} mutations caught")
    return 0


if __name__ == "__main__":
    sys.exit(main())
