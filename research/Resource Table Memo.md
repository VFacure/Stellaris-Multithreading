# Resource table memo

2026-12-02. The plan of that day, item 7 (`Plan 1.4.md`), built as `resource_table_memo`: second word, bit 36, **on by default** for
the economic categories it can prove, and off for the rest. Exact. Addresses are 4.6.0 with 4.6.1 in brackets. **[E]** marks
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
- its category was proven at its first use, and, for a category with triggered rules, the ship's list holds none of
  their modifier ids (below);
- every input above equals a remembered call's: the step, the category, the multiplier, the clamp, the vector's
  values, and the ship's modifier ids and values. They are compared in full; a hash only finds the candidate.

**The per-category decision.** It is made once per category and step, the first time the economy uses that category;
the game's database is loaded by then and fixed after. It looks at the rules of the kind that step consults (kind 2 for
upkeep, kind 1 for the second table) in the category and every parent the step visits.
- **Why the rules matter.** Such a rule is a triggered modifier (`triggered_upkeep_modifier` and its siblings in
  `common/economic_categories`). Its trigger reads the ship's scope, which is not among the inputs above.
- **When a trigger can run [E].** Only after one of its rule's modifier ids is found in the ship's list with a value
  other than 0. A rule holds its own id (`+0x134`) and an id pair per resource (`+0x48`, eight bytes per resource
  index). The category's own rules go through `0x463800` [`0x464180`] (the rule id) and `0x463ac0` [`0x464440`] (a
  pair entry, the rule pass with the pair's first id, the add pass with its second). The parents' rules are checked
  inline, in the parent pass [`0x462acf`, the rule id] and the add pass [`0x4631f7`, the second id]. Each scans the
  ship's list for the id, reads its value (capped where the definition says so) and returns at once when the id is
  absent or the value is 0. The trigger (`+0x58`, virtual slot +8) is called only past that point. The second step's
  routines are the same instructions with kind 1 (`+0x128`, count `+0x134`) and the second table's flag bits.
- **No triggered rule:** answered from memory.
- **Triggered rules:** the decision reads, once, every modifier id they wait for: each rule's own id and its pair for
  each resource the vector holds, at the indices the engine reads (the resource database's first `count` resources).
  A call whose list holds none of them runs no trigger, so its step reads nothing outside the key, and it is the
  memo's. A call whose list holds one runs the engine, and nothing is remembered.
  - **The check runs on a miss alone.** The key holds the list's ids in full, so a remembered entry, stored only for a
    list that held none, can only be found again by such a list.
  - **Reading the ids.** Through `ReadProcessMemory`, so an unreadable field refuses the category instead of faulting.
    A category whose ids cannot be read, or that holds a value that cannot be a modifier id, always runs the engine.
  - **The counts.** The rule pass visits the resources by the vector's count, the add pass by the scratch vector's. The
    ids were read for one count, so a call whose two counts differ from it runs the engine.
- **Logging.** Every decision goes to `stellaris_mt.log` once, for example
  `resource_table_memo: upkeep table, category ships: answered from memory (no triggered rule)`,
  `... category ships: answered from memory when the ship's list holds none of the 37 modifier ids its 4 triggered
  rule(s) wait for (they can read the ship)`, or
  `... category mod_ships: refused, 2 triggered rule(s) in it or its parents can read the ship and their modifier ids
  cannot be read`.
- **Why it changed (2026-12-04).** The first version refused every category with a triggered rule. In the 63-mod,
  800-star test (2200 to 2275), the playset's `ships`, `ship_components` and `ship_sections` categories each have 4
  or 5 triggered rules, so 92% of the steps fell in refused categories and the memo answered 0.5% to 8%. In the
  categories it could take, it answered 66% (early) to 98% (late) of calls from memory.

**A floor on the hit rate.** A miss costs a little more than the engine's step alone (about 10%, below). So if a category
is answered from memory less than 40% of the time on a thread after 4,096 calls, that thread stops remembering it until
the next game. This is logged once. Without enough repeats, the memo then costs almost nothing.

**Anything else runs the engine:** other call sites (the step serves about 66 economy passes: planets, pops,
starbases), a breakdown (tooltips), and multiplayer.

**Memory.** Per thread, so the workers never share or lock. At most 8 MiB, reserved once per thread, and 8,192 entries;
it is dropped when full and when another game loads.
- **On a miss**, the vector is kept as it was before the engine's step, which writes it in place, and the entry is
  stored under that.
- **On a lookup**, the inputs are hashed and compared where the engine keeps them; they are copied only on a miss.

**Log.** Every 30 game days, `stellaris_mt.log` gets a line: steps seen, the share answered from memory, the calls whose
list held a triggered rule's modifier, the calls in refused categories, and the calls from elsewhere. The shared
activity summary (`feature_activity.hpp`) prints the same totals.

## Tests

`tests/resource_table_memo_test.cpp` runs on both builds, on each build's own bytes from
`tools/resource_table_memo.py --fixture`. It loads the two steps and the 16 routines they reach, each call going to
its loaded callee and anything else to a trap.

**The world it builds:**
- six categories: `ships` under `country`, and `lone`, all without triggered rules; `mod_ships`, with triggered
  upkeep and second-table rules whose triggers read the scope (as a mod adds them); `mod_child`, a plain category
  under `mod_ships`; and `mod_broken`, whose rules have no id pairs to read (its flags keep the engine's steps away
  from them);
- 24 modifier list shapes, at equal content but different addresses;
- random vectors and multipliers.

**What it checks:**
1. **Plain.** 1,000 calls through a stand-in of the reviewed call site (500 inputs, then each again under another
   scope). Triggers run only in the modded categories, and only for lists holding a rule's modifier.
2. **Hooked.** The same 1,000 calls behind the production hooks through MinHook. Every vector equals the plain run's.
   - Every call that runs a trigger in the plain run runs the same triggers behind the hooks: none is answered from
     memory. Since the repeats run under another scope, a trigger answered from memory would also change the vector.
   - Repeats are answered from memory, in `mod_ships` and `mod_child` too.
   - At least one call has a rule's modifier in its list and runs the engine, and no more do than hold one.
   - Every call in `mod_broken` is refused.
   - Each category's decision is logged once per step: the modded ones with their rules' ids, `mod_broken` as refused.
3. **Mutations.** 200 inputs with one value, one id or one vector element changed miss and equal the engine.
4. **Bypasses.** A call from another site, and a call with the profiler flag raised, run the engine.
5. **The floor.** 5,000 never-repeating calls in one category: the category goes cold after 4,096 calls, that is
   logged once, and every answer still equals the engine's.

## The benchmark: memo and `modifier_scan` together

`resource_table_memo_test.exe <build> <fixture> --benchmark` times the engine's own upkeep step on a 40-resource vector
(vanilla defines 27 resources; the 61-mod playset's mods add up to 16) and modifier lists of 50 to 800 entries. It
compares four cases:
- the step as the engine has it;
- the step with the general lookup replaced by `modifier_scan`'s scan (`first_modifier_slot`, the code the hook runs);
- a memory hit through the reviewed call site;
- a miss.

Best of 400, reference cycles, 4.6.1 (4.6.0 within 3%):

| Modifier list | Engine | + `modifier_scan` | Memo hit | Memo miss |
|---:|---:|---:|---:|---:|
| 50 | 11,384 | 8,956 | 900 | 12,364 |
| 150 | 22,710 | 15,390 | 1,812 | 25,300 |
| 300 | 37,896 | 23,928 | 3,186 | 42,492 |
| 600 | 62,658 | 37,722 | 5,870 | 71,174 |
| 800 | 79,404 | 48,670 | 7,840 | 88,944 |

- **`modifier_scan` alone** saves 21% to 39% of the step. The step also scans the list inline (the rule routines),
  which `modifier_scan` does not touch.
- **A hit** costs 8% to 13% of the scanned step.
- **A miss** costs 9% to 12% more than the engine's step. In the game a miss runs the scanned step, so its extra cost is
  about 3.5 k cycles at 300 entries.
- **Break-even** against `modifier_scan` alone is a hit rate of about 15%. The 40% floor keeps the memo well inside the
  winning side.

## The gain, in seconds a month [I]

From the samples, on the main thread at 3.6 GHz.

**The owner's 61-mod save at 2260** (U7: 16,841 ships, ACoT bonuses active; 2026-12-01 sample):
- the upkeep step costs about 55 M cycles a day on the main thread and 280 M on the workers (both steps);
- `modifier_scan` alone takes the main-thread part to about 35 M;
- the memo on top, at a 50% hit rate: about 0.11 s a month more saved; at 80%: about 0.20 s;
- memo and `modifier_scan` together, at 80%, against the engine: about 0.37 s a month on the main thread, and the same
  share off the workers' parallel pass.

**The same playset with the ACoT bonuses emptied** (2026-12-02 capture, `split_p`): fleets are far smaller. The steps
cost 6.3 M cycles a day on the main thread, so the gain is about 0.03 to 0.04 s a month.

**The hit rate is the number to measure.** Ships of one design in one fleet usually carry the same list, but
experience, admirals and events can make lists differ. The 30-day log line gives it; the steps' share in a sampler run
(sites `0x4609e0`, `0x4606c0`) gives the time.

## Not done here

- **The other 64 passes that call the steps** (planets, pops, starbases). Each call site needs its own review, of the
  scratch vector and of the breakdown, before the memo may answer there.
- **The table script itself** (`0x1846ff0`): 3.8% of the time, not worth its own analysis.
