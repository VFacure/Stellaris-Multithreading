# Battles on worker threads (B2) and shared target lists (B3): not built

2026-12-01, build 4.6.0 (`6b23d65a`), addresses from `research/Fleet Plan 1.3.md`. Static reading of the executable
only; the game was not run. **[E]** marks evidence (decoded instructions, a call-graph walk), **[I]** inference.

**Decision: neither candidate ships in 1.3.** Each one's proof, the condition the plan set before building, fails. The
evidence is below, with what would reopen each.

## B2. Battles on worker threads, per system

The plan: run the per-fleet combat step `0xbae870` (4.6.1 `0xbb01b0`) as one worker task per system, fork-join from
the micro update's loop. Its contracts were RNG unreachability, a bounded write set and order.

**1. Random numbers: not reachable by direct calls, but not provable** [E].
- A walk of the step's call tree (`tools/map_country_daily.py`'s walker, 14 levels, 337 functions) finds no direct path
  to the generator `0x1c2df80` and no access to its state words.
- The same tree holds **about 220 indirect (virtual) calls**, which a static walk cannot resolve. Any one of them can
  reach code that draws a random number or runs script.
- Exactness therefore cannot be shown. At best, B2 would be SIM.

**2. Write set: the step changes process-wide state around its own body** [E], `0xbaf83d..0xbaf90e`:
- It saves the byte at `0x2a29660`, sets it to 1, and saves the `+0x38` field of the engine's global log settings (the
  object `0x1cfb4b0` returns).
- It runs, then restores both.
- Two systems' tasks running at once would interleave those saves and restores. A task that saves the value another
  task has just set would "restore" it, leaving the flag at 1 and the log setting wrong after the join.
- This is a race on global state. It could be contained by setting the values once around the whole fork-join, but
  only if nothing else in the 220 unresolved calls does the same.
- The tree also writes 46 other globals, mostly the runtime library's allocator and static-initialisation guards, which
  are thread-safe, and the engine's log and database singletons.

**3. Why not ship it as SIM, off by default.** A SIM setting may change what the game simulates, but it must not
corrupt it.
- Without a write set, a missed write is a data race between two worker threads inside the engine's combat code: a
  crash or a broken save, not a different outcome.
- The project's safety net protects country objects. It does not cover writes to another system's fleets and ships, or
  to the engine's global containers.
- Against a gain the plan estimated at 0.4 to 0.7 s per game month, and only during wars, that risk is not worth
  taking.

**What would reopen it.** A trace of the virtual calls the step makes in a real battle, from the write watch (A3
diagnostic) or the sampler's stacks. It would show the actual targets. With those resolved, the write set and the RNG
question can be decided.

## B3. Target candidate lists shared per tick

The plan: keep each target selection's candidate list per (fleet, weapon class, enemy-set epoch) for the tick.

**The contract fails at the key** [E], from the weapon loop's selection `0xbb1590` (4.6.1 `0xbb2ed0`):
- A weapon first keeps the target it already has, read from the firing ship (`[ship+0xf00]` / `[ship+0xf04]`), when
  that target is still valid.
- The validity and candidacy check `0x730ba0` takes the weapon, **the firing ship** and the target.
- A candidate list therefore depends on the individual shooter. The plan foresaw this case: the key must add the ship,
  and sharing shrinks to several weapons of one class on one ship.
- **The gain shrinks further** [I]. The list is built only when a weapon retargets (its target died or left range),
  not every tick. The share of target selection spent building lists is not measured (the plan's capture 1 would
  measure it).
- The remaining case, weapons of one class on one ship retargeting in the same tick, would also need proof that no pick
  changes what the next one sees.

**What would reopen it.** The plan's capture 1, the sampler with split sites at `0xbb3bb0` and `0xbb2ed0` on 4.6.1. If
list building turns out to be a large share of target selection, a per-ship, per-class list for the tick is the form to
build.
