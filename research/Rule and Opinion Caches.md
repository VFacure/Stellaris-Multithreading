# Rule and opinion caches

Features `rule_cache` (bit 2^34) and `opinion_cache` (bit 2^39). Adopted from stellaris-perf by Yidhar (MIT), their
options of the same names, and re-implemented for Stellaris 4.6.0 (`6b23d65a…`) with a shorter life. Static work
only: no game was launched. Backlog tasks P2, C7 and C8.

## What they are in stellaris-perf

Both are per-game-day caches, off by default there:

- `rule_cache` keeps the answer of every scripted game rule per rule and scope;
- `opinion_cache` keeps one country's opinion of another.

They hand out a stale answer when the game state changes during the day. A day does not end while the game is paused,
so the player's interface could show a stale rule for as long as the pause lasts.

## What they are here

Both answers are kept only while one country's AI update runs on a thread. That is the window the AI weight cache
opens (`research/AI Weight Cache.md`). During that update the AI only queues its actions, so the game state does not
change, and a repeat gets the engine's own answer. Nothing is approximated.

- **`rule_cache`.** The game rule evaluator is hooked. Inside a country AI update, a rule asked without a reason is
  evaluated once per rule and scope key. The scope key is the AI weight cache's: the scope's identity and its three
  linked scopes, compared whole. A scope with saved targets or parameters is evaluated by the engine.
- **`opinion_cache`.** The opinion routine is hooked. Inside a country AI update, an opinion asked without a reason
  is computed once per pair of countries.

Every call that asks for the reason text is the engine's. Outside a country AI update every call is the engine's:
the player's interface, events and the daily simulation are never answered from memory.

The price of the shorter life is fewer repeats answered. The gain is that no answer can be stale.

## Where things are on 4.6.0

| What | Address | How it was found |
| --- | --- | --- |
| The game rule evaluator (`CScriptedRule::Evaluate`) | `0x626b20`, 575 bytes, 201 callers | In the code of `game_rules.cpp`; under the script profiler it names itself `CGameRules::<rule>.Evaluate` |
| The opinion routine (`CCountry::CalcOurOpinionOfOther`) | `0x7d2d30`, 1,313 bytes, 66 callers | It builds a scope for the two countries and calls the core `0x7d3260` |
| The opinion core | `0x7d3260` | For a country's opinion of itself it answers the define `OPINION_MAX` (global `0x3341794`) |

The evaluator takes `(rule, scope, reason, tooltip mode, tooltip flag)`, as on 4.5. It asks the trigger object at
rule `+8` through its virtual at table offset `0x10`. With a null reason it returns that answer. Its only other work
is behind the script profiler flag `0x3382023`.

`tools/ai_update_caches.py` checks these facts from the instructions.

Two more routines sit beside the evaluator, `0x626f70` (55 callers) and `0x626d60` (13 callers). They have not been
read and are not hooked.

## Open risks

Only a live game can measure these. The DLL counts what it did (`smt::ai_update_cache_counts`).

1. **An opinion call without a reason that does more than compute.** The opinion core is 9.5 KB and was not read to
   its end. If it changes something as a side effect, a remembered answer skips that. stellaris-perf skips it the
   same way.
2. **The scope key's limits** are the AI weight cache's (`research/AI Weight Cache.md`, *Open risks*).

Both are inexact AI decisions at worst, inside one update.

## Proof

- `tools/ai_update_caches.py`: two groups of facts hold on 4.6.0.
- `tests/ai_update_caches_test.cpp` runs the engine's game rule evaluator, country AI update and scope constructor,
  relocated. The opinion routine is a stand-in behind the production hook, because the engine's builds a scope and
  calls the 9.5 KB core. The planner the update jumps to asks rules and opinions.
  - Plain, and hooked outside an update, every question is computed.
  - Inside an update a repeat is not computed, and every answer equals the engine's.
  - A question with a reason, and a scope without a key, are computed every time and not kept.
  - A rule asked inside another rule, more pairs of countries than one place of the memory holds, many scopes that
    differ only at the end of the key, the next update, two threads, the counters and the restore behave as described.
  - Random updates agree with the engine's answers.
- The deliberate mutations of the source and the wrong manifest values, with their results, are in
  `SESSION_STATE.md`, in the entry of the item that built the features.

stellaris-perf gives no measurement for the opinion cache, and judges the rule cache per rule while the game runs.
The saving here is not measured.
