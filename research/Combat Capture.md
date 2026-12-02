# Combat capture: naming what the combat step calls, so battles can run on threads

2026-12-02. Builds 4.6.1 (`9b78ebc2`) and 4.6.0 (`6b23d65a`). The capture is built and tested on generated code; it
has not run in the game yet.

## Why

Running separate battles at once (one task per system) was dropped from 1.3 (`Combat Threads.md`) for two reasons:

- The per-fleet combat step (4.6.1 `0xbb01b0`, 4.6.0 `0xbae870`, 4,474 bytes) reaches routines through calls a static
  walk cannot resolve.
- It saves and restores process-wide state around itself.

Proving a parallel battle exact needs three things: every routine the step reaches, every write those routines make,
and every random number they draw. The capture records the first two in a real battle. The third follows from the
first: once the routines are known, the existing static tools decide whether any of them reaches the random number
generator.

## What the discovery tool finds

`tools/combat_capture.py` starts at the combat step: the call the micro update makes after the fleet's participants
test, as `combat_skip_empty`'s micro update shows. It then follows every direct call and jump, routine by routine
(unwind-delimited), and lists every indirect call in what it reaches [E, both builds identical]:

| | Count |
|---|---:|
| Routines reached through direct calls | 405 |
| Indirect call sites | **262** |
| of which virtual (`call [reg + disp]`, some indexed) | 126 |
| through a register (`call reg`) | 15 |
| through a pointer in the executable (`call [rip + d]`: imports, function pointers) | 121 |

The 126 + 15 are the calls the 1.3 note counted as "about 220 unresolved" together with the pointer calls. Jump tables
(an indexed `jmp` after a table load) are left out: they stay inside their routine. Indirect tail jumps through memory
(`jmp [reg + disp]`) are kept.

## What the capture does

`combat_capture` (second word, bit 32) is a **diagnostic, off by default**; it only logs. While the combat step runs,
under a detour around it (the outermost call only):

1. **Calls.**
   - Each of the 262 sites carries a one-byte `int3`.
   - A vectored exception handler evaluates the site's operand on the trapping thread's registers: base, index, scale
     and displacement, or the register, or the pointer.
   - It records the (site, target) pair, then performs the call itself: it pushes the return address and jumps to the
     target. For a tail jump it only jumps.
   - The bytes go back when the step returns, so the rest of the game runs at full speed.
   - Any thread that runs a site during the step is caught: work the step hands to worker threads included.
2. **Writes.**
   - The executable's writable sections are made read-only for the step's duration.
   - A write traps; the handler records the storing instruction and the address (both as RVAs when they lie in the
     executable) and whether it was the step's own thread.
   - It then opens the page for that one instruction (a single step) and closes it again.
3. **The log.** `stellaris_mt_combat_capture.jsonl` beside the DLL:
   - a start line;
   - a line per new (site, target) pair and per new (instruction, address) pair, each with its count;
   - a totals line at most every 5 seconds of battle.

**The game computes exactly what it would without it**; it runs slower during battles.

**What it cannot see:**
- **Calls from routines reached only through a virtual call.** Their sites are not in the list. The log's new targets
  feed the next discovery run (`--roots`), so each run reaches further; two or three runs close the set.
- **Some writes by other threads.** A write by another thread to a page that is open for a single step at that moment
  is missed.
- **Writes into heap memory.** The write half watches globals, which is where the process-wide state lives, not heap
  memory.
- **Shadow stacks.** It refuses to start when the process uses hardware shadow stacks, because an emulated call would
  desynchronise them. The game does not use them today.

**The test** (`tests/combat_capture_test.cpp`) runs the handler on generated machine code:
- **The site forms:** one function per form the tool emits (virtual, register, pointer, indexed, tail jump). Armed
  inside a fake step, each reaches its target with the right arguments and result, and each pair is logged.
- **Writes:** writes to a watched page land with their values and are logged with their instruction.
- **Outside the step:** nothing traps and the bytes are the originals.
- **Repeats and refusals:** a second step counts known pairs again without new lines, and a site with the wrong first
  byte is refused.

## The capture run (for the next test sitting)

1. **Turn it on.** `combat_capture = on` in `stellaris_mt.ini`, on 4.6.1.
2. **First run.** A save at war: the owner's 2260 save, where target selection ran 170 M cycles a day. Play 60 game days
   at the fastest speed, then close the game.
3. **Second and third runs.** Re-run discovery with the logged targets as roots:
   `python tools/combat_capture.py --exe stellaris.exe --manifest ... --roots <targets> --write`. Rebuild, then capture
   again. Stop when a run adds no new routine.
4. **A second war.** One fresh war save, so the set does not depend on one game's ships and mods.

## From the data to an exact parallel battle

With the closed set of routines, battles per system on threads is provable in three parts.

**1. Random numbers.**
- The static tools check every routine in the set for a path to the game's random number generator (the global
  stream whose position the save stores, `rng_seed` / `rng_pos`).
- If none reaches it, battle order cannot change any draw.
- If some do, the engine's own method applies: its parallel ship pass draws its random values serially first
  ("created %d random values", `0x2ee100`) and hands each item its own. Battles would do the same, with each system's
  draws taken in the engine's fleet order. That works only if a battle's number of draws can be bounded before it
  runs; if not, the feature is SIM and stays off by default.

**2. The write set.**
- Every logged global write is classified:
  - per battle: the fleet's, its ships', its combat entry's;
  - shared but commutative: counters added to, statistics;
  - shared and ordered: anything else.
- Shared ordered writes are buffered per task and replayed after the join in the engine's fleet order.
- The project's write-protection net (`country_safety_net`, as `ships_monthly` uses it) runs each system's task, so a
  write outside the reviewed set sends that battle back to the serial path. A missed write costs speed, never
  correctness.

**3. Process-wide state.**
- The flag at `0x2a29660` and the log setting at `+0x38` (`Combat Threads.md`) are saved, set and restored around the
  step.
- In a fork-join they are set once by the main thread around the whole join, and the per-task save and restore is
  skipped. That is exact if the capture shows no other write to them during the step.
- Any other such pair the capture finds is treated the same way, or the battle stays serial.

**Then, combat targeting.** With the routines known, `Fleet Plan Next.md` M5 applies: a per-battle spatial index of
enemy ships, built once per tick, so each weapon reads only the cells in its range.

## Sites

| | 4.6.1 | 4.6.0 |
|---|---|---|
| Combat step (hooked, the capture's window) | `0xbb01b0` | `0xbae870` |
| Indirect call sites | 262 (manifest `combat_capture.sites`) | 262 |
| Target selection under the step | `0xbb3bb0` | `0xbb2270` |
