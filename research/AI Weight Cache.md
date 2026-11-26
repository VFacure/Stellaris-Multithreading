# AI weight cache

Feature `ai_weight_cache` (bit 2^38). Adopted from stellaris-perf by Yidhar (MIT), their `ai_weight_cache`, and
re-implemented for Stellaris 4.6.0 (`6b23d65a…`). Static work only: no game was launched. Backlog tasks P2, C8 and C5.

## What the engine does

The AI scores its choices with scripted weights: the `ai_weight`, `weight` and `ai_will_do` blocks of the game's
script. A weight is a base factor and a list of modifiers. Each modifier sits behind script triggers and scales the
factor when they hold. One routine evaluates a weight for a scope: it writes the base, then runs every modifier.

A ship design asks for every candidate component's weight for every slot the component could fill, twice. So one
country's AI update asks for the same weight with the same scope many times. stellaris-perf measured 2,600
evaluations per AI phase on a late save, nine in ten of them repeats.

## Why a repeat can be answered from memory

Each country's AI update only queues the actions it decides on. The engine applies the queued actions afterwards, on
the main thread (`research/Weekly AI.md`, *When the AI runs*). So while one country's update runs, the game state a
trigger can read does not change, and the same weight with the same scope gives the same factor.

## What the cache does

While a country's AI update runs on a thread, that thread keeps the factor of every (weight, scope) pair it
evaluated. A repeat is answered from that memory, and no modifier runs. The memory lasts for that one update; the
next update starts empty.

A scope is told apart by:

- its own 32 identity bytes (the object's type, id and local data);
- the same 32 bytes of each of the three scopes it links to (root, from, previous), when the link points to another
  scope.

The whole identity is kept and compared, not a hash of it.

The engine evaluates, and nothing is kept, when:

- the scope carries saved event targets or parameters;
- the scope, or a scope it links to, does not start with the scope class's table;
- no country AI update is open on the thread. This covers the player's ship designer, tooltips, events and every
  other caller.

## What differs from stellaris-perf

- Their memory lasts for the whole parallel AI phase and is checked by a 64-bit hash. Here it lasts for one country's
  update, and the full key is compared. A country's repeats happen inside its own update, so little is lost.
- The window is the country AI update itself. No hook on the parallel-for is needed.

## Where things are on 4.6.0

| What | Address | How it was found |
| --- | --- | --- |
| The weight factor routine (`CMeanTimeToHappen::GetRawFactor`) | `0x3d7640`, 112 bytes, 64 callers | In the code of `meantimetohappen.cpp`: writes the base at `+0x10` to its second argument, then calls virtual `+0x20` of every modifier in the list at `+0x20` (count `+0x2c`) |
| The country AI update | `0xc79860`, 267 bytes | The weekly AI feature's routine; it leaves by a jump to the planner `0x1cb0f70` |
| The scope constructor | `0x428040`, 138 bytes | The smallest of 2,030 routines that store the scope table |
| The scope table | `0x25488c8` | The table game code stores when it builds a scope inline |

A scope keeps its identity at `+0x8` to `+0x28`, its three links at `+0x30`, `+0x38` and `+0x40`, its saved targets
pointer at `+0x48`, and the count of its parameter array at `+0x84`. This is the layout stellaris-perf read on 4.5.

`tools/ai_weight_cache.py` checks each of these from the instructions. For the weight routine it proves that the
8 bytes it leaves at its second argument are its whole result: it makes no other store and no other call.

## Open risks

Only a live game can measure these. The DLL counts what it did (`smt::ai_weight_counts`).

1. **A trigger that reads something the key does not hold.** The key holds the scope's identity and its links. A
   scope has more fields after the saved-targets pointer (`+0x50` to `+0x70`). The constructor fills them with fixed
   values, and their use is not recovered. If script can set them, two scopes that differ only there would share one
   answer. The effect would be a wrong AI score inside one update, never a wrong game state.
2. **A weight whose triggers read what the AI changed earlier in the same update.** The AI queues its actions, so the
   game state is fixed; the AI's own plans are not game state, and triggers do not read them.

Both are inexact AI scoring at worst, which the owner accepts (`BACKLOG.md`, testing policy).

## Proof

- `tools/ai_weight_cache.py`: three groups of facts hold on 4.6.0.
- `tests/ai_weight_cache_test.cpp` runs three engine routines, relocated: the weight routine, the country AI update
  and the scope constructor, which builds every scope of the test. The planner the update jumps to is a test routine
  that asks for weights, as the AI's ministers do. The modifiers are test objects whose result depends on everything
  a trigger could read.
  - Plain, every evaluation runs every modifier.
  - Hooked, a repeat inside an update runs none, and every answer equals the engine's.
  - Each of the 32 identity bytes, each link, and one scope linked in two places are told apart.
  - Saved targets, parameters, a foreign object, a foreign link and a missing scope go to the engine every time.
  - The next update, a weight evaluated inside a weight, an update inside an update, two threads, the counters and
    the restore behave as described above.
  - Random updates agree with the engine's answers.
- The deliberate mutations of the source and the wrong manifest values, with their results, are in
  `SESSION_STATE.md`, in the entry of the item that built the feature.

Their measurement was the AI phase of a day at 15.54 → 15.35 ms; the saving here is not measured.
