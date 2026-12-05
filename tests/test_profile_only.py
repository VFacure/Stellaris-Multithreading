"""Profile-only mode: `profile_only = on` starts the measurement alone, so the engine runs its own code (the bench baseline).

Usage: test_profile_only.py

On every reviewed build that offers features:
- the profile set (src/feature_names.hpp, profile_features) is the one tools/hook_overlaps.py mirrors, and every member
  is an observer;
- with the profile set alone, the only detours and written ranges are the profile features' own: no behaviour feature
  and no race guard;
- with any behaviour feature on, the race guards come back (on a build that offers them).
In the sources:
- SMT_Initialize turns the race guards off when no behaviour feature is requested, and logs it;
- the loader starts the settings' started_features (profile_only's choice), not the raw `enabled` mask.
Each source rule is also broken in memory and the check must then fail.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import hook_overlaps  # noqa: E402


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def profile_names(names_header: str, known: set[str]) -> set[str]:
    """The feature names in the profile_features initializer of feature_names.hpp."""
    m = re.search(r"inline constexpr FeatureSet profile_features\s*(\{[^;]*);", names_header)
    if not m:
        fail("feature_names.hpp declares no profile_features")
    return {word for word in re.findall(r"[a-z_0-9]+", m.group(1)) if word in known}


def source_problems(extension: str, loader: str) -> list[str]:
    """The two source rules profile-only rests on; one message per rule that does not hold."""
    problems = []
    behaviour = re.search(r"const bool behaviour\s*=\s*static_cast<bool>\(config\.requested\(\)\s*&\s*~smt::profile_features\);"
                          r"\s*if\s*\(\s*!behaviour\s*\)\s*heap_guards\s*=\s*false;", extension)
    if not behaviour:
        problems.append("SMT_Initialize does not turn the race guards off without a behaviour feature")
    elif "profile only: the measurement alone" not in extension:
        problems.append("SMT_Initialize does not log the profile-only start")
    if not re.search(r"started\s*=\s*smt::started_features\(settings\)", loader) or \
            re.search(r"config\.features2?\s*=\s*settings\.enabled", loader):
        problems.append("the loader does not start started_features")
    return problems


def main() -> int:
    extension = (ROOT / "src" / "extension.cpp").read_text(encoding="utf-8")
    loader = (ROOT / "src" / "loader" / "winmm_proxy.cpp").read_text(encoding="utf-8")
    names_header = (ROOT / "src" / "feature_names.hpp").read_text(encoding="utf-8")

    builds = 0
    for path in sorted((ROOT / "research" / "builds").glob("*/manifest.json")):
        manifest = json.loads(path.read_text(encoding="utf-8"))
        offered = {name for name, f in manifest["features"].items() if f["state"] in hook_overlaps.QUALIFIED}
        if not offered:
            continue
        builds += 1
        profile = profile_names(names_header, set(manifest["features"]))
        if profile != hook_overlaps.PROFILE:
            fail(f"hook_overlaps.PROFILE {sorted(hook_overlaps.PROFILE)} is not feature_names.hpp's {sorted(profile)}")
        if not profile <= hook_overlaps.OBSERVERS:
            fail(f"profile features that are not observers: {sorted(profile - hook_overlaps.OBSERVERS)}")
        alone = hook_overlaps.check(manifest, profile & offered)
        if set(alone["installed"]) - profile:
            fail(f"{manifest['build_id']}: profile-only installs {sorted(set(alone['installed']) - profile)}")
        behaviour = sorted(offered - hook_overlaps.OBSERVERS - hook_overlaps.INJECTOR_ONLY)[0]
        with_one = hook_overlaps.check(manifest, (profile & offered) | {behaviour})
        if "mimalloc_heap" in manifest and "heap_guards" not in with_one["installed"]:
            fail(f"{manifest['build_id']}: with {behaviour} on, the race guards are not installed")
    if not builds:
        fail("no reviewed build offers features")

    problems = source_problems(extension, loader)
    if problems:
        fail("; ".join(problems))
    mutations = [
        ("the race guards stay on", extension.replace("if(!behaviour) heap_guards=false;", ""), loader),
        ("no profile-only line", extension.replace("profile only: the measurement alone", "profile only"), loader),
        ("the loader starts the raw mask", extension,
         loader.replace("config.features=started.first;", "config.features=settings.enabled.first;")),
    ]
    for name, mutated_extension, mutated_loader in mutations:
        if mutated_extension == extension and mutated_loader == loader:
            fail(f"mutation not applied: {name}")
        if not source_problems(mutated_extension, mutated_loader):
            fail(f"mutation not caught: {name}")
    print(f"profile-only: {builds} builds install only the measurement ({sorted(hook_overlaps.PROFILE) or 'nothing'}); "
          f"a behaviour feature brings the race guards back; {len(mutations)} source mutations caught")
    return 0


if __name__ == "__main__":
    sys.exit(main())
