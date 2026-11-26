# Flag scan

Features `flag_simd` (bit 2^36) and `flag_expiry_skip` (bit 2^37). Adopted from stellaris-perf by Yidhar (MIT), their
options of the same names, and re-implemented for Stellaris 4.6.0 (`6b23d65a…`). Static work only: no game was
launched. Backlog tasks P2 and C7.

## What the engine does

Every object that scripts can flag (a country, a planet, a fleet, a leader) owns a flag container. The container
keeps three arrays of the same length: the flag ids (16 bits each), the date each flag was set, and the days each flag
has left. A flag without a time limit has -1 days left. The arrays are unordered: setting a flag appends, and removing
one moves the last entry into its place.

- A `has_*_flag` trigger compares its id with every id in the array, one per step. A miss reads the whole array.
- Once a day the engine walks every container from the last entry to the first. An entry above -1 is counted down, and
  removed when it reaches zero. An entry of -1 or less is only read.

## What the features do

**`flag_simd`.** The trigger's evaluator is hooked. For a flag whose id is fixed in the script, the hook asks the
trigger's own virtual for the scope's container, as the engine does, and compares eight ids per step with SSE2. It
reads nothing at or past the count. A trigger whose flag name is built when it is evaluated (a dynamic flag) runs the
engine's routine, and so does a trigger whose virtual returns no container.

**`flag_expiry_skip`.** The container's daily update is hooked. For a container of 16 entries or more, the hook
compares four entries of the days array per step with -1. When none is above -1 it returns: the engine would only have
read the container. When one is, or when the container is smaller, the engine's routine runs.

Both results are the engine's own. Nothing is approximated.

Both hooks run on many threads. Their counters are kept per thread and added to a shared total in batches, so that
counting costs no shared write per call.

## Where things are on 4.6.0

| What | Address | How it was found |
| --- | --- | --- |
| The has-flag evaluator (`CHasFlagTrigger::ActualEvaluate`) | `0x1b017c0`, 164 bytes | Beside the routine that reports `Invalid script flag at %s`; reads the fields their source names |
| The container's daily update (`CPdxIntegerFlags::UpdateFlags`) | `0x1c2fd70`, 204 bytes, 29 callers | Beside the set-flag routine `0x1c2fbd0`, which appends to the same three arrays |

The trigger keeps the size of its dynamic flag name at `+0x248` (zero for a fixed flag) and its flag id at `+0x220`.
Its container virtual is at table offset `0xf8`; on 4.5 it was `0xf0`. The container keeps its id array at `+0x10`,
its count at `+0x1c` and its days array at `+0x40`.

`tools/flag_scan.py` checks each of these from the instructions. For the daily update it proves that every store and
every call lies behind the test "entry above -1".

## What the gain depends on

The scan is shorter only for long arrays. A container with a handful of flags costs the same either way: the hook's
scan falls back to one id per step below eight ids, and containers under 16 entries go straight to the engine's daily
update. stellaris-perf reports no separate number for either option; they are part of its all-on set. The saving here
is not measured.

## Proof

- `tools/flag_scan.py`: two groups of facts hold on 4.6.0.
- `tests/flag_scan_test.cpp` runs the engine's evaluator and daily update, relocated, plain and behind the production
  hooks:
  - every evaluation equals the engine's, for static and dynamic flags, found and missing, with the id array ending
    at a page the test cannot read;
  - every container the hooked daily update leaves equals the one the engine leaves, in all three arrays and counts,
    and a container with no timed flag does not reach the engine;
  - the two scans alone, at every count up to 70 and every position, with the arrays ending at the unreadable page;
  - a trigger without a container, four threads at once, the counters, and the restore.
- The deliberate mutations of the source and the wrong manifest values, with their results, are in
  `SESSION_STATE.md`, in the entry of the item that built the features.
