# Resource table memo

2026-12-02. Plan 1.4 item 7 (`Plan 1.4.md`), built as `resource_table_memo`: second word, bit 36, **off by default**
until its hit rate and timing are measured in a game. Exact. Addresses are 4.6.0 with 4.6.1 in brackets. **[E]** marks
evidence (decoded instructions, samples), **[I]** inference.

## What the passes do [E]

Every economy update evaluates each ship's tables twice:
- the upkeep pass `0x17ede00` [`0x17f1bc0`], called per ship by `0x17ccb70` (economy task 113);
- a second pass on the workers, `0x1810540` [`0x1813c60`].

Each pass builds two script scopes (the ship, its owner). Then, for each entry of the ship's economic table, it does
four things:
1. It zeroes a resource vector.
2. It evaluates the entry's resource table script, `0x1846ff0` [`0x184ac70`], into the vector. That routine walks the
   table's records, checks each record's condition (a trigger on the scope) and weight (a scripted value), and adds the
   weighted values.
3. It applies the entry's economic category to the vector with the **modifier step**: `0x460060` [`0x4609e0`] for the
   upkeep pass, `0x45fd40` [`0x4606c0`] for the second pass. The step reads the category's generated modifiers
   (`<category>_upkeep_mult` and the like), its parents' modifiers and its triggered rules, all looked up in the
   ship's modifier list.
4. It adds the vector to the owner's budget with `lock xadd`.

**Where the time goes** (61-mod save, 2260, 16,841 ships; 220-day sample with the project on):

| Part | Cycles, both passes | Share |
|---|---:|---:|
| Modifier step (3) | 73,527 M | **85%** |
| Table script (2) | 3,246 M | 3.8% |
| The rest (scopes, budget adds) | about 9,400 M | 11% |

The step is where the cost is. Most of it is the general modifier lookup `0x2d3750` [`0x2d3f00`]: a linear scan of the
ship's list, which is long on this playset.

## Why the memo sits on the step, not the table script

The plan's first wording was "one evaluation per distinct input set, exact only for tables whose script reads nothing
per ship". The sample shows the table script holds only 3.8% of the time, so memoizing it alone could not pay for its
risk.

The step is the large part, and its inputs can be named exactly:
- it reads no script at all, except a category rule's trigger;
- a trigger runs only when that rule's modifier is in the ship's list.

So the memo is keyed on everything the step reads, and it steps aside whenever a trigger could run.

## What the step reads and writes (the proof) [E]

From the reviewed instructions of the step and the 16 routines it reaches outside the script profiler.

**Arguments:** (unused, category, scope, modifier list, multiplier, vector, scratch vector, breakdown).

**With a null breakdown and the script profiler flag clear, the step reads:**
- **The category.** Its validity (virtual slot +8), flags `+0x168`, generated modifier ids (`+0xd8` per resource,
  `+0xfc`), rule lists (`+0x110 + kind × 0x18`), parent `+0xc8` and the parents' same fields. All of these are fixed once
  the game's database has loaded.
- **The resource database global:** the resource list at `+0x58` and each resource's index at `+8`.
- **The modifier definitions global:** a modifier's "capped to [0, 1]" flag.
- **The clamp global** (an int64 lower bound).
- **The multiplier, and the vector's values** (the vector's count is at its descriptor's `+0xc`).
- **The ship's modifier list:** ids at `+0x10`, count `+0x1c`, and the first 8 bytes of each 16-byte value slot at `+0x38`.
- **The scope**, and only through a rule's trigger: a rule (`0x138` bytes) holds a modifier id (`+0x134`) and a pair of
  ids per resource (`+0x48`). Its trigger (`+0x58`) runs only after one of those ids is found in the ship's list
  (`0x463ac0`, `0x463800`, `0x461e90`, `0x462530`). The upkeep step consults rule kind 2 (`+0x140`), the second step
  kind 1 (`+0x128`).

**It writes:**
- the vector;
- the scratch vector, which it fills before reading it, and which the pass never reads after the call;
- its own locals.

The breakdown recorders (`0x18457d0`, `0x18454f0`, `0x1845610`) return at once with a null breakdown. No routine in the
set writes a global.

**The tool.** `tools/resource_table_memo.py` checks each of the 18 routines against the reviewed instruction shape (every
instruction equal, with only branch targets and global addresses masked). Equal shapes mean the same field offsets, so
the layout above holds on each build the tool accepts: 4.6.0 and 4.6.1. The tool also checks:
- that the pass passes a null breakdown;
- that the scratch vector is the reviewed local and nothing in the pass touches it after the call;
- that every writable global the routines read is one of the five named.

## The memo

**When it answers.** A call to either step is answered from memory only when all of these hold:
- it comes from the reviewed call site in its pass (return address `0x17ee683` [`0x17f2443`] or `0x1810dc3`
  [`0x18144e3`]);
- it has no breakdown;
- the script profiler is off;
- the game is single player;
- every input above equals a remembered call's: the step, the category, the multiplier, the clamp, the vector's
  values, and the ship's modifier ids and values. They are compared in full; a hash only finds the candidate.

**When a script could run.** On a miss, the memo collects the ids of every rule the step can consult, for the category
and each parent the step visits (kept per category). If any of those ids is in the ship's list, a trigger could run on
that ship's scope. The input is then marked, and every repeat of it runs the engine's step.

**Anything else runs the engine:** other call sites (the step serves about 66 economy passes: planets, pops,
starbases), a breakdown (tooltips), and multiplayer.

**Memory.** Per thread, so the workers never share or lock. At most 8 MiB and 8,192 entries per thread; it is dropped
when full and when another game loads. Nothing is kept across calls but these entries.

**Log.** Every 30 game days, `stellaris_mt.log` gets a line: steps seen, the share answered from memory, how many ran a
script, and how many came from elsewhere.

## Tests

`tests/resource_table_memo_test.cpp` runs on both builds, on each build's own bytes from
`tools/resource_table_memo.py --fixture`. It loads the two steps and the 16 routines they reach, each call going to
its loaded callee and anything else to a trap. Then it builds the step's world:
- three categories (a parent chain under an invalid sentinel, and a lone one);
- rules of both kinds, whose triggers read the scope;
- 24 modifier list shapes, at equal content but different addresses;
- random vectors and multipliers.

Then it checks, in order:
1. **Plain.** 800 calls through a stand-in of the reviewed call site (400 inputs, then each again under another
   scope). The steps change most vectors, triggers run only for lists holding a rule's modifier, and the results are
   recorded.
2. **Hooked.** The production hooks go in through MinHook and the same 800 calls run. Every vector must equal the
   plain run's; repeats must be answered from memory; inputs with a rule's modifier must run the engine.
3. **Mutations.** 200 inputs with one value, one id or one vector element changed must miss and equal the engine.
4. **Bypasses.** A call from another site, and a call with the profiler flag raised, run the engine.

## The gain, and what decides it [I]

**What one hit saves.** The steps are 85% of the table passes. A hit costs one pass over the ship's modifier list and its
vector, to compare them. A miss runs the step once, at about the same cost as before, plus that pass.

**What one ship costs.** The upkeep step alone is about 37 G cycles in 220 days for 16,841 ships, which is about 10,000
cycles per ship per day. A hit is a few hundred to a few thousand cycles, depending on the list's length.

**The hit rate is the number that decides it.** Ships of one design in one fleet usually carry the same list, but
nothing guarantees it: experience, admirals and events can make lists differ. The plan's estimate, **0.1 to 0.3 s a
month**, holds at a hit rate of a half or more.

**Measuring it.** The log line gives the hit rate, and the steps' share in a sampler run (sites `0x4609e0`, `0x4606c0`)
gives the time. Measure both with the memo on and off on the 61-mod save, then decide the default.

**Composition.** `modifier_scan` (exact SIMD lookups) shortens the same step, so a miss gets cheaper too. With both on,
the memo saves whatever the faster lookups leave.

## Not done here

- **The other 64 passes that call the steps** (planets, pops, starbases). Each call site needs its own review, of the
  scratch vector and of the breakdown, before the memo may answer there.
- **The table script itself** (`0x1846ff0`): 3.8% of the time; its per-table script analysis is not worth the risk.
