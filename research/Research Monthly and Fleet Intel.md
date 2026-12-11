# Research monthly, and fleet intel: two features with no work on 4.6

Written 2026-12-04, from the large-galaxy run of the fixed 2026-12-04 build (run C: observer, 800 stars, 63 mods, 2200 to
2262.06, 749 activity windows of 30 days), the 4.6.0 and 4.6.1 executables, and the owner's sampler captures.

**Result.**
- `research_cadence` and `fleet_intel_cache` cannot gain anything on 4.6.0 or 4.6.1. The engine no longer does the work
  either one saves. Both did no work in run C, and the instructions show why.
- `research_split` was built on the belief that research is computed every day. It ran a parallel pass every day,
  though the engine asks for research once a month. Fixed: it now passes only on the engine's research day, for every
  AI empire.
- The 2026-12-04 build turned `research_split` off on the claim that "`research_cadence` already computes the modifier weekly". That
  claim is false. The engine computes research monthly, by itself, so the split has little to do; it stays off.

Evidence marks: [I] instructions of the named build, [L] run C's `stellaris_mt.log`, [P] sampler captures.

## 1. Research is computed once a month

**The gate** [I]. The research daily update (4.6.1 `0x8f9a70`, 4.6.0 `0x8f8480`) opens with a date test:

| 4.6.1 | Instruction | Meaning |
|---|---|---|
| `0x8f9aab` | `mov r11, [0x334c990]`; `lea rcx, [r11+0xc0]`; `call 0xa63a80` | the day of the 360-day year of the game date |
| `0x8f9ac5` | `cmp eax, 0x1e` … `mul 0x88888889`, `shr edx, 4`, `imul r10d, edx, 0x1e` | its whole months of 30 days |
| `0x8f9aec` | `sub eax, r10d`; `cmp eax, 1`; `jne 0x8f9c00` | go on only on day 1 of the month |

`0x8f9c00` lies past all three gain calls (`0x8f9b89`, `0x8f9bb9`, `0x8f9be6`), so on every other day the update asks
the research modifier nothing.

**The date routine** [I] (4.6.1 `0xa63a80`) returns `((date - 43,800,000) / 24) mod 360`. That is the weekly AI layout's
own epoch and day length, so the DLL's `engine_day` gives the same day, and the research day is `engine_day % 30 == 1`.

**Both builds.** `tools/verify_research_cadence.py` now checks all of this against the executable. It records it in
the manifests as `month_days` 30 and `research_day` 1. It passes on both executables (4.6.0 gate `0x8f8502`, date
routine `0xa62140`) and refuses a wrong month length, research day or epoch.

**The run agrees** [L]:
- 159,210 modifier computations in 749 windows: 212.6 a window, about 71 countries times 3 categories, once a month.
- A window with none (28 of them) sits next to one with twice the usual count (426, 432): the research day fell on the
  window's edge.
- 0 values reused, in every window.

### Why research_cadence cannot work here

- It keeps each AI empire's value and reuses it for up to a week (the weekly AI cadence).
- The engine asks once a month, every country on the same day. A value kept on one research day is 30 days old on the
  next, past the week, so it is never reused.
- `research_cadence_test` section 11 replays a year of research days and reuses nothing.

**What it cost to have on:** a hook on a routine called about 213 times a month. Nothing measurable.

**Nothing left to save** [P]. The modifier routine (4.6.0 `0x8f6f40`) has 0 samples in three of the owner's 4.6.0
captures (54,765, 55,078 and 33,313 samples). The whole research daily update has 6 to 12.

## 2. Fleet automation no longer asks the intel lookup

**The design** (from stellaris-engine-fixes, built for 4.5.4): fleet automation's shortest-path search asks the intel
lookup (4.6.1 `0x829a00`) for every fleet in every system it expands. The feature tables the answers for one search.

**The instructions on 4.6.1** [I]. The two scoped searches reach the lookup by two paths only.

1. **The per-country bitmap.** Both searches test each system with `0x8207e0` (4.6.0 `0x81f0f0`).
   - It answers from the searching country's own per-system bitmap (`[country+0x200]`, two bytes per system id).
   - Only out of range, or for a positive level, does it go on to `0x974240`, and then always with a level of 0
     (`xor r9d, r9d` at `0x82084a`).
   - `0x974240` passes that level to `0x971410`, which calls the lookup only for a level above 0
     (`test r14d, r14d; jle` at `0x971598`).
   - So this path never reaches the lookup.
2. **The search's own minimum intel level.** Search `0xf7d620`, through `0xf82820` and `0xf83290`, passes the search's
   own minimum intel level (`[params+0x18]`) to `0x974240`, and calls `0x971410` itself only when that level is not
   0 (`0xf8333b`). Either way the lookup needs a level above 0, and further tests on the way can stop it first.
   - On 4.6.0, both searches have this path (`0xf81230`, `0xf81730`).

**The run** [L]:
- 1,268,951 fleet automation searches in 62 years, up to 4,088 a window.
- 0 lookups answered, in all 749 windows.
- So path 2 never reached the lookup either.
- The counting scope is per thread, and the search and its lookups run on one thread, so the counter is not missing
  any. The lookup is simply not called.

**Nowhere else to put it** [P]. Game-wide, from any caller, the lookup is in 0, 0 and 1 sample of the owner's 4.6.0
captures (90,809, 136,850 and 51,272 samples). The searches themselves are at most 10 samples. No caller of the lookup
is worth a cache.

**What it cost to have on:** a jump on each lookup call (almost none) and a scope on each search. Nothing measurable.

## 3. research_split, fixed

**Before** [I, code]:
- Its pass ran at the first research daily update of every game day: about 71 empires times 3 modifier runs on the
  workers, with every country object write-protected.
- On 29 days of 30 the engine then asked for nothing.
- With `research_cadence` on, the pass also left out every AI empire the weekly gate held that day, about six in seven.
  On the research day those empires were computed serially after all, because what `research_cadence` kept was a
  month old.

**Now:**
- The pass runs only on the research day, from the adapter's `month_days` and `research_day`. A build without them
  runs no pass.
- It covers every AI empire.
- It reports an `activity research_split` line: values handed back, passes, and empires that fell back to the main
  thread.
- `research_split_test` drives the model engine with the real gate. It checks that no other day runs a pass or asks
  the modifier, and that the empires the weekly gate holds are computed ahead too.

**Default:** still off, as the owner approved. Its gain is the monthly run of a routine with no profile samples.

## 4. What to do with the two features (for the owner)

The owner's ruling of 2026-12-04 is that nothing the 2026-12-02 build ran is turned off, so both stay on in the development defaults until the
owner decides. Proposal, in `DECISIONS.md`:
- **Retire both from the defaults** of 4.6 builds. Keep the names valid in `stellaris_mt.ini`, so old settings files
  still start, but install no hook for them.
- **Or merge** `research_cadence` into `research_split` as the hook that hands its values back. That hook stays in any
  case: `research_split` uses it.

Turning them off changes no game result and no speed: they do nothing today.

## Reproduce

- `tools/verify_research_cadence.py --manifest research/builds/<id>/manifest.json [--exe <stellaris.exe>]` prints the
  `research_day` facts. The 4.6.0 executable is kept privately with the build's files.
- The fleet intel paths are direct calls and jumps, followed from each search with a capstone call-graph walk of up to
  six levels, and the gating instructions are those listed above.
- Run C's lines: `research/private/big_2026-12-04/C_v14fix/at_stop/stellaris_mt.log` (`activity research_cadence`,
  `activity fleet_intel_cache`).
