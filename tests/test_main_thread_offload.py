"""A8, first half: tools/main_thread_offload.py derives the note's facts from 4.6.0 and refuses wrong ones.

Usage: test_main_thread_offload.py [STELLARIS_EXE]

- On the installed 4.6.0 executable every derived fact equals the note's (research/Main Thread Offload.md).
- Claim mutations: each of twelve stated facts changed in a copy of the expectations is reported as a mismatch.
- Binary mutations, on in-memory copies of the executable (no file is changed): frame smoothing off by default, the
  dispatcher's ticks-per-turn test moved from 1 to 2, the message wrapper's AI test pointed at another field, and the
  gamestate writer's vtable slot cleared. Each changes a derived fact, and the comparison reports it.
- An executable of another build is refused before anything is derived.
"""
from __future__ import annotations

import copy
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import main_thread_offload as mto  # noqa: E402


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def check(ok: bool, message: str) -> None:
    if not ok:
        fail(message)


CLAIMS = {
    "ai_debug_flag": 0x3380E18, "task_threads_default": 0, "frame_smoothing_default": 0, "ticks_per_turn_default": 2,
    "parallel_for_mode": 1, "serial_loop_slot": 0x48, "smoothed_steals_jobs": False, "commands_count": 0x538,
    "message_ai_test": 0x35D8, "message_wrapper_callers": 140, "section_count": 73,
    "sections_include": dict(mto.EXPECTED["sections_include"], country="0xfa0"),
}


def patched(data: bytes, image: "mto.Image", rva: int, old: bytes, new: bytes) -> bytes:
    va, _, raw, _, _ = image.section(rva)
    offset = raw + rva - va
    if data[offset:offset + len(old)] != old:
        fail(f"binary mutation: the bytes at {rva:#x} are not {old.hex()}")
    out = bytearray(data)
    out[offset:offset + len(new)] = new
    return bytes(out)


def find_in(image: "mto.Image", routine: int, needle: bytes) -> int:
    start, end = image.function(routine)
    i = image.read(start, end - start).find(needle)
    if i < 0:
        fail(f"binary mutation: {needle.hex()} not found in {routine:#x}")
    return start + i


def main() -> int:
    # The note is about 4.6.0: its own executable, wherever a copy is kept (the installed game may be a later build).
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
    from builds import executable_for
    exe = Path(sys.argv[1]) if len(sys.argv) > 1 else (executable_for('4_6_0_6b23d65a') or Path(mto.DEFAULT_EXE))
    if not exe.exists():
        print("test_main_thread_offload: skipped, no Stellaris 4.6.0 on this machine")
        return 0
    data = exe.read_bytes()
    result = mto.run(exe, mto.DEFAULT_MANIFEST, data=data)
    check(not result["problems"], f"the installed executable does not match the note: {result['problems']}")
    facts = result["facts"]
    check(len(facts["sections"]) == 74 and facts["sections"][0]["key"] is not None, "the section list is incomplete")

    caught = 0
    for name, wrong in CLAIMS.items():
        expected = copy.deepcopy(mto.EXPECTED)
        expected[name] = wrong
        problems = mto.compare(facts, expected)
        check(len(problems) == 1 and problems[0].startswith(name), f"claim mutation {name} was not caught: {problems}")
        caught += 1

    image = mto.Image(data)
    mutants = {
        "frame_smoothing_default": patched(data, image, 0x2A1C840, b"\x01", b"\x00"),
        "smoothed_path_when_ticks_per_turn": patched(data, image, find_in(image, mto.DISPATCHER, b"\x83\xf9\x01"),
                                                     b"\x83\xf9\x01", b"\x83\xf9\x02"),
        "message_ai_test": patched(data, image, find_in(image, mto.POST_WRAPPER, b"\x83\xb8\xdc\x35\x00\x00\x00"),
                                   b"\x83\xb8\xdc\x35", b"\x83\xb8\xd8\x35"),
        "writer_in_slot": patched(data, image, mto.GAMESTATE_WRITER_SLOT, image.read(mto.GAMESTATE_WRITER_SLOT, 8),
                                  b"\x00" * 8),
    }
    for name, mutant in mutants.items():
        problems = mto.compare(mto.derive(mto.Image(mutant)), mto.EXPECTED)
        check(any(p.startswith(name) for p in problems), f"binary mutation {name} was not caught: {problems}")
        caught += 1

    other = mto.run(exe, mto.DEFAULT_MANIFEST, data=data[:-1] + bytes([data[-1] ^ 1]))
    check(other["problems"] and "SHA-256" in other["problems"][0] and not other["facts"],
          "an executable of another build was not refused")
    print(f"test_main_thread_offload: every fact matches on 4.6.0 ({facts['section_count']} save sections); "
          f"{caught} of {len(CLAIMS) + len(mutants)} mutations caught; another build refused")
    return 0


if __name__ == "__main__":
    sys.exit(main())
