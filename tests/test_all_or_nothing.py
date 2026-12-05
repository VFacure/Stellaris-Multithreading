"""All or nothing in the DLL's start (docs/DIRECTION.md): a requested feature that declines turns the whole extension off.

Usage: test_all_or_nothing.py

The real SMT_Initialize cannot run outside the reviewed game: it refuses any other executable before it reaches a
feature. So this checks, statically, what the rule rests on, and that each mutation of it is caught:

- every `declined |= ...` and `declined2 |= ...` in SMT_Initialize comes before the one `MH_ApplyQueued()` that enables
  the queued hooks, and the all-or-nothing check (`if(declined || declined2)`) sits between the last of them and it;
- the check returns `incomplete_feature_set` and, before it, puts back every kind of written code the hook-error path
  after MH_ApplyQueued puts back (each `*_written`, `calls_redirected` and the code patches), never applies the queued
  hooks, and stops the threads that read ahead or sample;
- the stable start (SMT_InitializeStable) reads no settings file (ignore_dll_settings) before it calls SMT_Initialize,
  and starts the build's fixed set.

Mutations, on in-memory copies: the check removed; the check moved after MH_ApplyQueued; one restore dropped; a decline
moved after MH_ApplyQueued; the stable start reading the settings file.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXTENSION = ROOT / "src" / "extension.cpp"
CHECK = "if(declined || declined2) {"


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def body_of(source: str, signature: str) -> str:
    start = source.find(signature)
    if start < 0:
        return ""
    depth, i = 0, source.index("{", start)
    for j in range(i, len(source)):
        depth += {"{": 1, "}": -1}.get(source[j], 0)
        if depth == 0:
            return source[i:j + 1]
    return ""


def block_at(text: str, at: int) -> str:
    """The braced block that opens at the first `{` at or after `at`."""
    depth, i = 0, text.index("{", at)
    for j in range(i, len(text)):
        depth += {"{": 1, "}": -1}.get(text[j], 0)
        if depth == 0:
            return text[i:j + 1]
    return ""


def problem(source: str) -> str | None:
    body = body_of(source, "SMT_Initialize(void* parameter) {")
    if not body:
        return "SMT_Initialize not found"
    apply_at = body.find("if(MH_ApplyQueued()!=MH_OK) {")
    if apply_at < 0:
        return "SMT_Initialize never applies its queued hooks"
    check_at = body.find(CHECK)
    if check_at < 0:
        return "SMT_Initialize has no all-or-nothing check"
    if check_at > apply_at:
        return "the all-or-nothing check comes after the hooks are enabled"
    declines = [m.start() for m in re.finditer(r"\bdeclined2?\|=", body)]
    if not declines:
        return "no decline is counted"
    if max(declines) > check_at:
        return "a decline is counted after the all-or-nothing check"
    check = block_at(body, check_at)
    if "return smt::incomplete_feature_set;" not in check:
        return "the check does not return incomplete_feature_set"
    if "MH_ApplyQueued" in check:
        return "the check applies the queued hooks"
    failure = block_at(body, apply_at)
    restores = set(re.findall(r"if\((\w+_written|calls_redirected)\) \1=!", failure))
    if not restores:
        return "the hook-error path restores nothing (the test's anchor moved)"
    for flag in sorted(restores):
        if not re.search(r"if\(" + flag + r"\) " + flag + r"=!", check):
            return f"the check does not put back what {flag} wrote"
    if "apply_code_patches(base,*build,config.features&patch_features,true)" not in check:
        return "the check does not put the code patches back"
    for stop in ("smt::stop_asset_read_ahead();", "smt::stop_script_sampler();"):
        if stop not in check:
            return f"the check does not call {stop}"
    stable = body_of(source, "SMT_InitializeStable(void*) {")
    if not stable:
        return "SMT_InitializeStable not found"
    ignore, start = stable.find("smt::ignore_dll_settings();"), stable.find("SMT_Initialize(&config)")
    if ignore < 0 or start < 0 or ignore > start:
        return "the stable start does not stop reading the settings file before it starts"
    if "build->stable_features" not in stable or "build->stable_features2" not in stable:
        return "the stable start does not start the build's fixed set"
    return None


def main() -> int:
    source = EXTENSION.read_text(encoding="utf-8")
    found = problem(source)
    if found:
        fail(found)
    body = body_of(source, "SMT_Initialize(void* parameter) {")
    check = block_at(body, body.find(CHECK))
    first_restore = re.search(r"        if\((\w+_written)\) \1=!smt::[^\n]*\n", check).group(0)
    decline = re.search(r"[^\n]*declined2\|=smt::bit\(smt::Feature2::isqrt_exact\);\n", source).group(0)
    mutations = {
        "the check removed": source.replace(CHECK, "if(false) {", 1),
        "the check moved after MH_ApplyQueued": source.replace(CHECK, "if(false) {", 1).replace(
            "    // Defines the game already read are tuned now;", "    if(declined || declined2) { return smt::incomplete_feature_set; }\n"
            "    // Defines the game already read are tuned now;", 1),
        "one restore dropped": source.replace(check, check.replace(first_restore, "", 1), 1),
        "a decline counted after the hooks are enabled": source.replace(decline, "", 1).replace(
            "    // Defines the game already read are tuned now;", decline + "    // Defines the game already read are tuned now;", 1),
        "the stable start reads the settings file": source.replace("    smt::ignore_dll_settings();\n", "", 1),
    }
    for name, mutated in mutations.items():
        if mutated == source:
            fail(f"mutation '{name}' did not apply")
        if problem(mutated) is None:
            fail(f"mutation '{name}' is not caught")
    kinds = len(re.findall(r"if\((\w+_written|calls_redirected)\) ", check)) + 1
    print(f"all or nothing: every decline counted before the hooks are enabled, the check restores what the hook-error "
          f"path restores ({kinds} kinds of written code), the stable start reads no settings file; "
          f"{len(mutations)} of {len(mutations)} mutations caught")
    return 0


if __name__ == "__main__":
    sys.exit(main())
