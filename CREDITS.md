# Credits

Stellaris is © Paradox Interactive. This is an unofficial community mod.

Many features re-implement ideas from two other Stellaris engine projects. We wrote them again in our own framework
rather than copying them, and each one is also credited in the changelog entry that added it. Where our code follows
theirs closely, their licence is reproduced below.

## stellaris-perf

By Yidhar, MIT licence: <https://github.com/Yidhar/stellaris-perf>

| Our feature | Theirs | What we took |
|---|---|---|
| `fleet_parallel_grain` | `fleet_parallel_grain1` | One fleet per work chunk. |
| `combat_no_copy` | `combat_no_copy` | Combat participants shared instead of copied. |
| `render_cap` | `tick_render_fps`, `render_cap_between_ticks` | The frame cap while the simulation runs. |
| `save_fast_writer` | `save_fast_writer` | Save text appended straight into the memory file. The list of engine routines to hook and the layout fields follow their source. The hook logic is our own, built around one all-or-nothing rule. |
| `save_fast_format` | `save_fast_format` | The save's number formats written without the runtime's printf. Hooking the two thunks and checking each format against the runtime at start-up is their method. The format list is 4.6.0's. |
| `modifier_cascade_gate` | `modifier_cascade_gate` | A country's children invalidated only when its rebuilt modifier changed. Holding the cascade at the call site, rebuilding at once, and comparing the content as a set (a source name by its own hash) is their method. Ours decides inside the cascade hook, and falls back to the engine when a lock is taken or the content can't be read. |
| `colony_monthly_batch` | `colony_monthly_batch` | A colony's modifier node frozen during its monthly pass, with the forced refreshes made once at the end and the flush held. The hooks, the call sites and the order of the work at the end follow their source closely. Ours rebuilds the node once when the pass begins, and one invalidation ends it. |
| `flag_simd` | `flag_simd` | The has-flag trigger scans eight ids per step. The two SSE2 scans follow their source closely. Ours passes a container with no flags to count to the engine only when it's small, and keeps its counters per thread. |
| `ai_weight_cache` | `ai_weight_cache` | Scripted weights remembered inside one country's AI update. Keying a weight by the scope and its three linked scopes, and leaving scopes with saved targets or parameters to the engine, is their method. Ours keeps them for one country's update instead of the whole AI phase, and compares the full key instead of a hash. |
| `rule_cache` | `rule_cache` | Game rules remembered inside one country's AI update. Which routines to hook, a rule's key, and passing every call that asks for a reason to the engine are their method. Theirs keeps an answer for a game day and can go stale. Ours keeps it for one country's AI update, while the game state can't change. |
| `fleet_power_cache` | `ui_power_cache`, `fleet_manager_cache` | The UI's fleet power answers kept for up to a second. |
| `fleet_upgrade_cache` | `fleet_upgrade_cache` | The upgrade button's affordability kept while there's no input (the input rule follows their `perf_input`). |
| `fleet_reinforce_throttle` | `fleet_manager_reinforce_ms` | The fleet manager's reinforcement pass at most once a second. |
| `tooltip_cache` | `tooltip_cache` | A tooltip's content kept while nothing that could change it has happened. Redirecting the two provider calls, the stand-in handler and the keys (provider, virtual, object and class, text lengths, mouse, input, day) are their design. Ours redirects through a real call and a relay, not their push-and-jump thunk. |
| `cursor_path_cache` | `cursor_path_cache` | The cursor's and the hover indicator's path check kept for up to half a second. |

We also adopted five more and cut them before release, because they bought nothing measurable: `pop_jobs_single_pass` (telling
the second call of each pair by its return address was their method), `alloc_cache` (the address table and size
classes followed their source closely), `pop_jobs_node_batch`, `flag_expiry_skip` and `opinion_cache`.

The instruction patterns that find these sites (`tools/code_patches.py`, `tools/render_cap.py`) and the replacement
bytes of the two code patches follow their source closely, so their licence is reproduced
[below](#stellaris-perf-licence).

## stellaris-engine-fixes

By Anodarai, MIT licence: <https://github.com/Anodarai/stellaris-engine-fixes>. Our survey of it is
`research/Prior Art - stellaris-engine-fixes.md`.

| Our feature | Theirs | What we took |
|---|---|---|
| `combat_skip_empty` | `skip_empty_combat_entries` | Empty combat participant entries not inserted. |
| `mega_afford_cache` | `mega_afford_cache` | The megastructure affordability answer kept for one placement search. |
| `tick_batch` | `batch_ticks` | Ticks batched up to the AI's tick or the day's tick at the fastest speed. |
| `mimalloc_heap` | `mimalloc` | The C runtime heap served by mimalloc, here from the injected DLL. Blocks of the old heap stay on it. |
| `ai_war_distance` | `war_distance_slope` | The war score's distance malus counted per jump past the malus distance. Rewriting the comparison as a subtraction, so the engine's own multiply takes `d - DISTANCE`, is their method. |
| `ai_survey_monthly` | `survey_blacklist_monthly` | The survey blacklist emptied every month. |
| `ai_colony_ships` | `colonizer_idle_days` | Idle colony ships no longer block new ones. |
| `ai_construction_ships` | `constructor_idle_days` | Idle construction ships search wider for work. |
| `ai_boss_threat_floor` | `boss_threat_floor` | The boss threat floor. |
| `ai_opportunist_wars` | `opportunist_wars` | The opportunist war weighing. |
| `ai_war_plan_check` | `war_plan_check` | The war plan check. |
| `ai_build_plan_keep` | `build_plan_keep` | The build plan kept through the month, with blocked items deferred to its end. Deferring before the walk and keeping the unordered items after it is their method. |
| `ai_build_plan_skip` | `build_plan_skip_unaffordable` | The build plan's walk passes over items it can't order. |
| `numeric_resource_amount` | `resource_amount_rounding` | `AddResource`'s whole units kept in 64 bits. The two replacement instructions are theirs. |

We also adopted `fleet_intel_cache` (their `fast_intel_lookup`: answers kept per country and owner, per country and per
system, which is their breakdown) and `income_target_rounds` (their `fast_income_target`: the rounds after the first
counted, not run), and cut both before release. On 4.6 the first had no work, and the second bought nothing measurable.

We re-implemented their ideas. Their code and byte patterns aren't copied. `tools/engine_fixes_sites.py` reads their
patterns from a local checkout to see which still match an executable, and ships none of them.

## Libraries

- mimalloc 2.1.7 by Microsoft Corporation and Daan Leijen, MIT licence: <https://github.com/microsoft/mimalloc>. Its
  source is in `third_party/mimalloc-2.1.7`, unchanged, with its `LICENSE` (Copyright (c) 2018-2021 Microsoft
  Corporation, Daan Leijen). It's compiled into the DLL for `mimalloc_heap`.
- MinHook 1.3.4 by Tsuda Kageyu, BSD 2-Clause licence: `third_party/minhook-1.3.4/LICENSE.txt`.

## Original project

GPT-6 Astra (OpenAI), with the project's author, built the first prototype (November 2026): the build-adapter
framework, the exact-build safety checks, the differential testing method, and features 1 to 64.

## Ports

People who port the mod to a new game version are credited here and in the changelog.

## stellaris-perf licence

```
MIT License

Copyright (c) 2026 Yidhar

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
