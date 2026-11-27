"""A8, first half (Melchior, M-64): what of the AI, the messages and the save runs on the main thread of 4.6.0.

Re-derives, from the installed executable's instructions, every fact research/Main Thread Offload.md rests on, and
compares each with the value the note states (EXPECTED). Static analysis only: nothing is launched or injected.

    python tools/main_thread_offload.py [--exe stellaris.exe] [--manifest manifest.json] [--output report.json]

Exit 0 when every derived fact matches, 1 otherwise (each mismatch is listed). Addresses are RVAs.

The facts, in short:
- The AI dispatcher 0xc91d10 runs every country AI update through the engine's job system unless task threads are
  switched off (Threading.EnableTaskThreads, default on). With frame smoothing on and one tick per turn (both
  defaults) it takes 0xc92050, which queues the updates as jobs and keeps the main thread stealing unclaimed jobs and
  stepping frames while it waits; otherwise the plain parallel-for 0xc91f70. Only the AI debug console toggle (off at
  load) or task threads off change that. What stays serial is the apply loop of 0x300080, which hands each AI's queued
  commands to the session: actions, which must stay on the main thread.
- A message for a country no human plays is built by its caller and deleted by the post wrapper 0x3c2770; only the
  player's messages reach the post routine 0x3c2620, a short duplicate check and an append.
- The gamestate writer 0x2e0c80 (a virtual of the game state) writes the header itself, then each section as a key
  token followed by a virtual Write of one database object; the list of those sections is derived here.
"""
from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

import capstone
import pefile

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_EXE = r"D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe"
DEFAULT_MANIFEST = ROOT / "research" / "builds" / "4_6_0_6b23d65a" / "manifest.json"

# The routines read, from the note. A changed value here is a claim the derivation must refute.
DISPATCHER = 0xC91D10        # chooses how the country AI updates run
PARALLEL_FOR = 0xC91F70      # the engine's parallel-for over the AI list
SMOOTHED_JOBS = 0xC92050     # the frame-smoothing path: jobs, the main thread steals and steps frames
FRAME_STEP = 0x2E6FB0        # one frame-smoothing step
AI_ROOT = 0x300080           # the AI update of the tick (sub-tick 4): activate, dispatch, apply commands
DEBUG_TOGGLE = 0xFF46C0      # console command handler printing "AI Debugging on."
CVAR_REGISTER = 0x1CFDB50    # registers a boolean console variable (name, variable)
CVAR_THUNKS = (0x150470, 0x5010)
TICKS_PER_TURN_SITE = 0x175E8E5
POST_WRAPPER = 0x3C2770      # post a message to its country, or delete it
POST = 0x3C2620              # the post itself
GAMESTATE_WRITER = 0x2E0C80
GAMESTATE_WRITER_SLOT = 0x2522C20
WRITE_KEY = 0x1D61DE0        # indentation and a key token
TOKEN_REGISTRY = 0x185940    # registers every token: (entry, id, name)
TOKEN_REGISTER = 0x1D5FC00

EXPECTED = {
    "ai_debug_flag": 0x3380E14,
    "ai_debug_flag_zero_at_load": True,
    "ai_debug_toggle_writes_flag": True,
    "parallel_when_debug": True,
    "task_threads_flag": 0x2A296D8,
    "task_threads_name": "Threading.EnableTaskThreads",
    "task_threads_default": 1,
    "frame_smoothing_flag": 0x2A1C840,
    "frame_smoothing_name": "Enable.FrameSmoothing",
    "frame_smoothing_default": 1,
    "ticks_per_turn": 0x2A1C844,
    "ticks_per_turn_name": "ticks_per_turn",
    "ticks_per_turn_default": 1,
    "parallel_for_mode": 3,
    "serial_loop_slot": 0x40,
    "smoothed_path_when_ticks_per_turn": 1,
    "smoothed_reads_worker_count": 0x6C8,
    "smoothed_steals_jobs": True,
    "smoothed_steps_frames": True,
    "commands_list": 0x530,
    "commands_count": 0x53C,
    "message_ai_test": 0x35DC,
    "message_ai_deleted": True,
    "message_post_callers": 12,
    "message_wrapper_callers": 139,
    "message_post_source": "message_system.cpp",
    "writer_in_slot": True,
    "header_first_key": "version",
    "section_count": 74,
    "database_section_count": 58,
    "sections_include": {"country": "0xfd8", "galactic_object": "0x10b8", "pop_groups": "0x1198",
                         "pop_jobs": "0x11d0", "ships": "0x1668", "fleet": "0x1048", "leaders": "0x1080",
                         "species_db": "0x16a0", "buildings": "0x1588", "districts": "0x15c0"},
}


class Image:
    def __init__(self, data: bytes):
        self.data = data
        self.pe = pefile.PE(data=data, fast_load=True)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.sections = [(s.VirtualAddress, max(s.Misc_VirtualSize, s.SizeOfRawData), s.PointerToRawData,
                          s.SizeOfRawData, s.Name.rstrip(b"\0").decode()) for s in self.pe.sections]
        self.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXCEPTION"]])
        self.functions = sorted({(x.struct.BeginAddress, x.struct.EndAddress) for x in self.pe.DIRECTORY_ENTRY_EXCEPTION})
        self.starts = [f[0] for f in self.functions]
        self.cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.cs.detail = True

    def section(self, rva):
        for va, size, raw, raw_size, name in self.sections:
            if va <= rva < va + size:
                return va, size, raw, raw_size, name
        raise ValueError(f"{rva:#x} is in no section")

    def read(self, rva, size):
        va, _, raw, raw_size, _ = self.section(rva)
        offset = rva - va
        if offset + size > raw_size:
            return None  # zero-initialised at load
        return self.data[raw + offset: raw + offset + size]

    def cstring(self, rva):
        raw = self.read(rva, 128)
        return raw.split(b"\0")[0].decode("latin-1") if raw else None

    def function(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        start, end = self.functions[i]
        if not start <= rva < end:
            raise ValueError(f"{rva:#x} is not inside an unwind-delimited routine")
        return start, end

    def instructions(self, rva, end=None):
        """Linear disassembly of the routine containing rva (from rva), as (address, mnemonic, operands, target)."""
        if end is None:
            end = self.function(rva)[1]
        out = []
        for ins in self.cs.disasm(self.read(rva, end - rva), rva):
            target = None
            for op in ins.operands:
                if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                    target = ins.address + ins.size + op.mem.disp
                elif op.type == capstone.CS_OP_IMM and ins.mnemonic in ("call", "jmp") or (
                        op.type == capstone.CS_OP_IMM and ins.mnemonic.startswith("j")):
                    target = op.imm
            out.append((ins.address, ins.mnemonic, ins.op_str, target))
        return out

    def direct_callers(self, target):
        va, size, raw, raw_size, _ = next(s for s in self.sections if s[4] == ".text")
        blob = self.data[raw: raw + raw_size]
        """Direct calls and tail jumps (rel32) to target."""
        count = 0
        for opcode in (b"\xe8", b"\xe9"):
            i = blob.find(opcode)
            while 0 <= i < len(blob) - 5:
                if va + i + 5 + struct.unpack_from("<i", blob, i + 1)[0] == target:
                    count += 1
                i = blob.find(opcode, i + 1)
        return count


def tokens(image):
    """Token id -> name, from the registry's (lea r8, name; mov edx, id; lea rcx, entry; call register) runs."""
    names, name, ident = {}, None, None
    for _, mnem, ops, target in image.instructions(TOKEN_REGISTRY):
        if mnem == "lea" and ops.startswith("r8,") and target is not None:
            name = image.cstring(target)
        elif mnem == "mov" and re.fullmatch(r"edx, (0x[0-9a-f]+|\d+)", ops):
            ident = int(ops.split(", ")[1], 0)
        elif mnem == "call" and target == TOKEN_REGISTER and ident is not None:
            names[ident] = name
            name = ident = None
    return names


def derive(image):
    facts = {}
    # ---- The AI dispatcher ----
    ins = image.instructions(DISPATCHER)
    byte_tests = [(a, t) for a, m, o, t in ins if m == "cmp" and o.startswith("byte ptr [rip") and o.endswith(", 0")]
    facts["ai_debug_flag"] = byte_tests[0][1] if byte_tests else None
    for k, (a, m, o, t) in enumerate(ins):
        if m == "cmp" and t == facts["ai_debug_flag"] and o.startswith("byte"):
            branch = ins[k + 1]
            facts["parallel_when_debug"] = branch[1] == "je" and any(
                x[1] == "call" and x[3] == PARALLEL_FOR for x in ins[k + 2: k + 8])
            facts["parallel_for_mode"] = next((int(x[2].split(", ")[1], 0) for x in ins[k + 2: k + 6]
                                               if x[1] == "mov" and x[2].startswith("r9d,")), None)
        if m == "sete" and o == "dl" and ins[k - 1][1] == "cmp":
            facts["task_threads_flag"] = ins[k - 1][3]
        if m == "mov" and o.startswith("ecx, dword ptr [rip") and facts.get("ticks_per_turn") is None:
            facts["ticks_per_turn"] = t
    for k, (a, m, o, t) in enumerate(ins):
        if m == "cmp" and o == "ecx, 1" and ins[k + 1][1] == "je":
            landing = ins[k + 1][3]
            after = [x for x in ins if x[0] >= landing][:4]
            facts["smoothed_path_when_ticks_per_turn"] = 1 if any(
                x[1] == "call" and x[3] == SMOOTHED_JOBS for x in after) else None
    serial_slots = {int(o.split("+ ")[1].rstrip("]"), 0) for a, m, o, t in ins
                    if m == "call" and re.fullmatch(r"qword ptr \[rax \+ 0x[0-9a-f]+\]", o)}
    facts["serial_loop_slot"] = 0x40 if 0x40 in serial_slots else (min(serial_slots) if serial_slots else None)

    # ---- Its switches: registrations, defaults, the debug toggle ----
    for thunk in CVAR_THUNKS + (TICKS_PER_TURN_SITE,):
        seq = image.instructions(thunk, thunk + 0x18)
        var = next((t for a, m, o, t in seq if m == "lea" and o.startswith("rdx,")), None)
        name = next((image.cstring(t) for a, m, o, t in seq if m == "lea" and o.startswith("rcx,")), None)
        raw = image.read(var, 4) if var is not None else None
        value = struct.unpack("<I", raw)[0] if raw else 0
        if var == facts.get("task_threads_flag"):
            facts["task_threads_name"], facts["task_threads_default"] = name, value & 0xFF
        elif var == facts.get("ticks_per_turn"):
            facts["ticks_per_turn_name"], facts["ticks_per_turn_default"] = name, value
        else:
            facts["frame_smoothing_flag"], facts["frame_smoothing_name"], facts["frame_smoothing_default"] = var, name, value & 0xFF
    flag = facts["ai_debug_flag"]
    facts["ai_debug_flag_zero_at_load"] = flag is not None and image.read(flag, 1) is None
    toggle = image.instructions(DEBUG_TOGGLE)
    facts["ai_debug_toggle_writes_flag"] = any(m == "mov" and t == flag and o.startswith("byte") for a, m, o, t in toggle) \
        and any(m == "lea" and image.cstring(t) == "AI Debugging on." for a, m, o, t in toggle if t)

    # ---- The frame-smoothing path ----
    smooth = image.instructions(SMOOTHED_JOBS)
    facts["smoothed_reads_worker_count"] = next((int(o.split("+ ")[1].rstrip("]"), 0) for a, m, o, t in smooth
                                                 if m == "mov" and o.startswith("eax, dword ptr [rax +")), None)
    facts["smoothed_steals_jobs"] = any(m == "lock cmpxchg" or (m == "cmpxchg" and "lock" in o) for a, m, o, t in smooth) \
        or any(o.startswith("byte ptr [rbx + 0x4c]") and "cmpxchg" in m for a, m, o, t in smooth)
    facts["smoothed_steps_frames"] = any(m == "call" and t == FRAME_STEP for a, m, o, t in smooth)

    # ---- The AI commands, applied serially ----
    root = image.instructions(AI_ROOT)
    reads = {int(m.group(1), 16) for a, mn, o, t in root for m in [re.search(r"\[r15 \+ (0x[0-9a-f]+)\]", o)] if m}
    facts["commands_list"] = 0x530 if 0x530 in reads else None
    facts["commands_count"] = 0x53C if 0x53C in reads else None

    # ---- Messages ----
    wrap = image.instructions(POST_WRAPPER)
    facts["message_ai_test"] = next((int(re.search(r"\+ (0x[0-9a-f]+)\]", o).group(1), 16) for a, m, o, t in wrap
                                     if m == "cmp" and o.startswith("dword ptr [rax +") and o.endswith(", 0")), None)
    facts["message_ai_deleted"] = any(m == "call" and o == "qword ptr [rax]" for a, m, o, t in wrap) and \
        any(m == "call" and t == POST for a, m, o, t in wrap)
    post = image.instructions(POST)
    facts["message_post_source"] = next((image.cstring(t).rsplit("\\", 1)[-1] for a, m, o, t in post
                                         if m == "lea" and t and (image.cstring(t) or "").endswith(".cpp")), None)
    facts["message_post_callers"] = image.direct_callers(POST)
    facts["message_wrapper_callers"] = image.direct_callers(POST_WRAPPER)

    # ---- The gamestate writer and its sections ----
    slot = image.read(GAMESTATE_WRITER_SLOT, 8)
    facts["writer_in_slot"] = slot is not None and struct.unpack("<Q", slot)[0] - image.base == GAMESTATE_WRITER
    names = tokens(image)
    writer = image.instructions(GAMESTATE_WRITER)
    sections, key, holder, regs, first_key = [], None, None, {}, None
    for k, (a, m, o, t) in enumerate(writer):
        if m == "call" and t == WRITE_KEY:
            ident = next((int(x[2].split(", ")[1], 0) for x in reversed(writer[max(0, k - 4):k])
                          if x[1] == "mov" and x[2].startswith("edx, 0x")), None)
            key = names.get(ident, hex(ident) if ident is not None else None)
            first_key = first_key or key
        mm = re.fullmatch(r"(r\w+), qword ptr \[rsi \+ (0x[0-9a-f]+)\]", o) if m == "mov" else None
        if mm:
            regs[mm.group(1)] = int(mm.group(2), 16)
        mm = re.fullmatch(r"rcx, \[(r\w+) \+ (0x[0-9a-f]+)\]", o) if m == "lea" else None
        if mm:
            holder = (regs.get(mm.group(1)), int(mm.group(2), 16))
        if m == "call" and o == "qword ptr [rax + 8]":
            database = holder is not None and holder[0] == 0x750
            sections.append({"site": hex(a), "key": key, "database_offset": hex(holder[1]) if database else None})
    facts["header_first_key"] = first_key
    facts["section_count"] = len(sections)
    databases = {}
    for s in sections:
        if s["database_offset"] and s["key"] not in databases:
            databases[s["key"]] = s["database_offset"]
    facts["database_section_count"] = sum(1 for s in sections if s["database_offset"])
    facts["sections_include"] = {k: databases.get(k) for k in EXPECTED["sections_include"]}
    facts["sections"] = sections
    return facts


def compare(facts, expected):
    problems = []
    for name, value in expected.items():
        if facts.get(name) != value:
            shown = facts.get(name)
            problems.append(f"{name}: derived {shown!r}, the note says {value!r}")
    return problems


def run(exe, manifest, expected=EXPECTED, data=None):
    want = json.loads(Path(manifest).read_text(encoding="utf-8"))["executable"]["sha256"]
    data = Path(exe).read_bytes() if data is None else data
    found = hashlib.sha256(data).hexdigest()
    if found != want:
        return {"problems": [f"executable SHA-256 {found} is not the manifest's {want}"], "facts": {}}
    facts = derive(Image(data))
    return {"problems": compare(facts, expected), "facts": facts}


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--exe", default=DEFAULT_EXE)
    p.add_argument("--manifest", default=str(DEFAULT_MANIFEST))
    p.add_argument("--output", type=Path)
    args = p.parse_args()
    result = run(args.exe, args.manifest)
    if args.output:
        report = {"problems": result["problems"],
                  "facts": {k: (hex(v) if isinstance(v, int) and not isinstance(v, bool) and v > 0x1000 else v)
                            for k, v in result["facts"].items()}}
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=1), encoding="utf-8")
    for problem in result["problems"]:
        print("MISMATCH:", problem)
    if not result["problems"]:
        f = result["facts"]
        print(f"main_thread_offload: every fact matches ({f['section_count']} save sections, "
              f"{f['database_section_count']} of them databases; {f['message_wrapper_callers']} message builders)")
    return 1 if result["problems"] else 0


if __name__ == "__main__":
    sys.exit(main())
