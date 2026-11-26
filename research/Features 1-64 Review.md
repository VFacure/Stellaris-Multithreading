# Review of features 1 to 64 (V1)

Caspar, C-98. Build `4_6_0_6b23d65a`. Static analysis, standalone tests and synthetic timing only: Stellaris was not
launched. Addresses are RVAs of that executable.

The seven first features were written before anything was known about how often the engine calls their routines.
This review checks each one against the call-site counts of the 4.6.0 executable, the code of the routine it
replaces, and the timing the project can take without the game. It improves what could be shown to pay and says
plainly where nothing could be shown.

## Result

| Bit | Feature | Direct call sites | Verdict |
|---|---|---|---|
| 1 | `byte_compare` | 2,363 in 2,005 routines | Kept as it is. A rewrite of two paths was measured and thrown away. Whether the hook is a net gain depends on the game's mix of inputs; see below. |
| 2 | `string_equal` | 186 in 107 routines | **Improved**: its own equality kernel for 16 to 128 bytes, 11 to 41 % faster than the path it replaces. |
| 4 | `economic_batch` | none (one function pointer) | Kept. At the only setting the settings file can give, it runs the engine's loop unchanged, so it saves nothing. |
| 8 | `task_context` | 231 in 226 routines | Kept. The engine's own fast path is already short; the expected gain is about zero. |
| 16 | `task_trace` | observer | Right as it is. Off by default; the profiling kit depends on it. |
| 32 | `modifier_scratch` | 2 in 2 routines | Kept. The only one of the three "shorter fast path" features whose routine has a long prologue to skip. |
| 64 | `resource_scale` | 7 in 7 routines | Kept. Not improved; its sibling routines were not examined. |

None of the seven contradicts the vision: each is a hook inside the DLL, none ships or edits a script, defines or
localisation file, and all are refused in multiplayer by the build's guard.

## How the counts were taken

One pass over the executable's code collects every direct `call` and `jmp` target; each hit is decoded to confirm a
five-byte instruction. Pointer references (vtables and parallel-for tables) are counted apart by searching the image
for the routine's address. A count of call sites is not a count of calls: it says how widely a routine is used, not
how hot it is. Only the owner's end-of-project profile says that (`backlog_ranking.replaced_routines` in the report
of `tools/profile_report.py`).

## 1: byte comparator

`0x21dd480` is the executable's `memcmp`: 199 bytes, the same bytes on 4.4.6 and 4.6.0. It aligns the first pointer
with a byte loop, compares 32 bytes per step in 8-byte words, then finishes byte by byte. It is weak on unaligned and
odd-sized inputs and strong on an early difference, which it answers in about 2.4 ns.

The benchmark of `research/Comparator Evaluation.md` was run again (341 scenarios, 7 paired trials, the hook
installed through MinHook as in production, at below-normal priority on a machine that was also compiling):

| Input | Native ns | Hooked ns | Native / hooked |
|---|---:|---:|---:|
| 16 bytes, equal | 4.99 | 3.30 | 1.51 |
| 31 bytes, equal | 7.40 | 4.03 | 1.84 |
| 63 bytes, equal | 7.63 | 4.53 | 1.68 |
| 33 bytes, equal | 3.66 | 4.64 | 0.79 |
| any size, first byte differs | 2.3 to 2.6 | 3.1 to 3.2 | 0.73 to 0.84 |
| geometric mean of all cells | | | 0.94 |

The hook wins where the engine's routine is slow (equal or late-differing inputs of awkward sizes) and loses where it
is fast, because the hook's two jumps cost about 0.9 ns on a call that takes 2.4 ns. Unchanged code paths differed by
up to 11 % between two builds of the same source in this run, so a difference below that is noise.

**Tried and not kept.** Two blocks for 17 to 32 bytes and four overlapping blocks for 33 to 64 bytes, in place of the
word-by-word paths. Against the code they replaced they were slower in 22 of 24 cells of that band (geometric mean
0.80). The source is back to what it was.

**What decides this feature** is the game's mix: a sorted-container lookup differs early (the hook loses), an
identifier compare is equal or differs late (the hook wins). That mix is not known. If the profile shows no time in
this routine's row, feature 1 is the first to switch off.

## 2: string equality

`0x173d60` compares two engine strings: lengths first, then the comparator. The replacement already answered short
strings without a call. For 16 bytes and more it called the comparator, which does work equality does not need: it
looks for the first differing byte and its order.

**Improved.** Strings of 16 to 128 bytes now go to an equality kernel: 32 bytes per step, then the last 32 bytes,
with no search for a first difference. Longer strings keep the comparator, whose four-block loop wins there.

Measured with direct calls through one call site, 9 paired trials, twice (the two runs agree to within 0.1 ns):

| Length | Equal | Random difference | Last byte differs |
|---|---:|---:|---:|
| 16 | 1.18 | 1.22 | 1.29 |
| 32 | 1.29 | 1.21 to 1.35 | 1.41 |
| 64 | 1.22 | 1.23 to 1.25 | 1.35 |
| 128 | 1.13 to 1.16 | 1.26 to 1.37 | 1.14 to 1.17 |
| 256 (comparator path) | 0.96 | 1.02 | 0.99 |

Each cell is the old time divided by the new one. The 256-byte row is the unchanged path and shows the noise.

The test gained what the new kernel needs: string equality is now checked at every mismatch position of every length
from 0 to 192, at four placements against guard pages, where before only the comparator was. The first version of the
kernel read past the end of a 40-byte string and the guard pages caught it. Five mutations of the kernel were each
seen to fail; one of them survived until the new cases were added.

The saving in the game is not measured. 186 call sites use this routine; the comparator's 2,363 include the string
compares the compiler inlined, which this feature does not reach.

## 4: economic batch

The routine `0x1840ce0` has no direct caller: it is one of the engine's parallel-for kernels, reached through a
function pointer. The feature replaces its loop with an equal one that can cap the chunk a worker takes.

With chunk 0 the replacement makes the same reads, the same calls and the same exchanges as the engine's loop. The
settings file carries no chunk, so a game started by the loader always runs chunk 0: the feature then costs a hook
and saves nothing. Its real use today is as the entry the task trace measures.

A cap could balance the workers, as `fleet_parallel_grain` does for the fleet pass. Whether the economic pass is
unbalanced is a number the profile gives (`trace.worker_pass_balance`). Without it a cap is a guess, and a positive
cap has known cases where results differ, so none was chosen.

## 8: task context

`0x1cfa690` returns a per-thread context. Its initialised path is 14 instructions; the hook's is about 8, after
MinHook's two jumps. The expected gain is about zero, in either direction. It could not be measured: the production
entry reads the engine's thread block at an offset a test process does not have.

The most-called routine of the same kind, `0x1cfb4b0` (1,646 call sites, a guarded static getter), has a fast path of
six instructions. There is nothing to shorten there, so the feature was not widened to it.

## 16: task trace

An observer: it changes no calculation and is off by default. Its targets are the parallel-for kernels (each reached
through one pointer), the modifier range pass and the modifier flush (13 call sites). The colony batch shares the
flush hook with it; that chain is described in `SESSION_STATE.md` (C-97). Nothing to change.

## 32: modifier scratch

`0x34ef50` is 548 bytes and saves five registers before it looks at its per-thread cache. The hook answers a hit
without that prologue. It has two call sites; how often they run is not known, and modifier evaluation is one of the
hottest parts of a late game, so this is the most plausible gain of the three "shorter path" features. Kept as it is.

## 64: resource scaling

`0x463e20` has seven call sites. The replacement keeps the engine's overflow behaviour and update order. Its
existing synthetic timing shows gains and regressions, like the comparator's. The other fixed-point array helpers
beside it were not read in this review; they are the place to look if the profile shows time in this family.

## What the profile should settle

1. Time in the comparator, and whether the hooked run is faster: keeps or drops feature 1.
2. Time in the task-context getter: keeps or drops feature 8.
3. `trace.worker_pass_balance` for the economic pass: says whether a chunk cap is worth building for feature 4.
4. Time in the resource-scaling family: says whether feature 64 should be widened.

## Reproducing the numbers

- Call-site counts: any pass over the executable's direct call targets; the routine addresses are in
  `research/builds/4_6_0_6b23d65a/manifest.json` under `routines`.
- Comparator matrix: `tools/benchmark_kernels.ps1`, with `-ReferenceSource` pointing at an older `src/kernels.cpp`
  to time two versions side by side.
- String equality: the same reference build, timing `equal_strings` of both versions through one call site.
