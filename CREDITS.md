# Credits

Stellaris is © Paradox Interactive. This project is an unofficial, community engine extension.

## Original project

- **GPT-6 Astra (OpenAI)**, with the project's author: the build-adapter framework, the exact-build safety checks, the
  differential testing method, and features 1–64 (v0.01).

## Libraries

- **mimalloc** 2.1.7 by Microsoft Corporation and Daan Leijen, MIT licence: <https://github.com/microsoft/mimalloc>.
  Its source is in `third_party/mimalloc-2.1.7` unchanged, with its `LICENSE` (Copyright (c) 2018-2021 Microsoft
  Corporation, Daan Leijen), and is compiled into the DLL for feature 2^48.

## Prior art we learn from and adopt

The ideas below are re-implemented in this project's own framework, not copied. Each one is credited in the
changelog entry that lands it. Where code is ported closely, the original MIT notice is reproduced here.

- **stellaris-perf** by Yidhar, MIT licence: <https://github.com/Yidhar/stellaris-perf>. Adopted so far:
  - one fleet per work chunk (bit 4096, their `fleet_parallel_grain1`);
  - the combat participants shared instead of copied (bit 8192, their `combat_no_copy`);
  - the frame cap while the simulation runs (bit 16384, their `tick_render_fps` and `render_cap_between_ticks`);
  - save text appended straight into the memory file (bit 2^19, their `save_fast_writer`). The hook logic is written
    anew around one all-or-nothing rule; the list of engine routines to hook and the layout fields follow their source;
  - the monthly pop-job assignment run once instead of twice (bit 2^20, their `pop_jobs_single_pass`). Telling the
    second call of each pair by its return address is their method. Cut in 1.4: it bought nothing measurable;
  - the save's number formats written without the runtime's printf (bit 2^21, their `save_fast_format`). Hooking the
    two thunks and comparing each format with the runtime at start-up are their method; the format list is 4.6.0's;
  - a country's children invalidated only when its rebuilt modifier changed (bit 2^22, their
    `modifier_cascade_gate`). Holding the cascade at the call site, rebuilding at once and comparing the content
    as a set, with a source name compared by its own hash, are their method; the decision runs inside the cascade
    hook here, and a taken lock or unreadable content falls back to the engine;
  - each thread's last big blocks kept and handed out again (bit 2^32, their `alloc_cache`). The address table and
    the size classes follow their source closely. The cache here asks the allocator's own size routine instead of
    the heap, and hooks `free` instead of the base release, so that it stacks on a replaced allocator. Cut in 1.4: it
    bought nothing measurable;
  - a colony's modifier node frozen during its monthly pass, with the forced refreshes made once at the end and the
    flush held (bit 2^33, their `colony_monthly_batch`). The hooks, the call sites and the order of the work at the
    end of the pass follow their source closely. Here the node is rebuilt once when the pass begins, and one
    invalidation ends the pass;
  - the two forced rebuilds after a promotion into a new pop group skipped (bit 2^35, their `pop_jobs_node_batch`).
    Telling the two calls by their return address on the shared rebuild hook is their method; here they are skipped
    for every caller of the promotion routine, not only inside a pop-job pass. Cut in 1.4: it bought nothing measurable;
  - a has-flag trigger's scan eight ids per step, and the daily flag update skipped for containers with no timed flag
    (bits 2^36 and 2^37, their `flag_simd` and `flag_expiry_skip`). The two SSE2 scans follow their source closely.
    Here a container without flags to count is passed to the engine only when it is small, and the counters are
    kept per thread. The daily update's skip, `flag_expiry_skip`, was cut in 1.4: it bought nothing measurable;
  - scripted weights remembered inside one country's AI update (bit 2^38, their `ai_weight_cache`). Keying a weight by
    the scope's identity and its three linked scopes, and leaving scopes with saved targets or parameters to the
    engine, are their method. Here the memory lasts for one country's update instead of the whole AI phase, and the
    full key is compared instead of a hash;
  - game rules and opinions remembered inside one country's AI update (bits 2^34 and 2^39, their `rule_cache` and
    `opinion_cache`). Which routines to hook, the key of a rule, and passing every call that asks for a reason to the
    engine are their method. Theirs keep an answer for a game day and can be stale; here an answer lasts for one
    country's AI update, where the game state does not change. The opinions, `opinion_cache`, were cut in 1.4: they
    bought nothing measurable;
  - the GUI's fleet power answers kept for up to a second (bit 2^23, their `ui_power_cache` and `fleet_manager_cache`);
  - the upgrade button's affordability answer kept while no input happens (bit 2^24, their `fleet_upgrade_cache`; the
    input rule follows their `perf_input`);
  - the fleet manager's reinforcement pass at most once a second (bit 2^25, their `fleet_manager_reinforce_ms`);
  - a tooltip's content kept while nothing that could change it happened (bit 2^26, their `tooltip_cache`). Redirecting
    the two provider calls, the stand-in handler and the keys (provider, virtual, object and class, text lengths,
    mouse, input, day) are their design; the redirect here is a real call through a relay, not their push-and-jump
    thunk;
  - the cursor's and the hover indicator's path check kept for up to half a second (bit 2^40, their
    `cursor_path_cache`).

  The instruction patterns that locate these sites (`tools/code_patches.py`, `tools/render_cap.py`) and the replacement
  bytes of the two code patches follow their source closely, so their notice is reproduced below.
- **stellaris-engine-fixes** by Anodarai, MIT licence: <https://github.com/Anodarai/stellaris-engine-fixes>. Surveyed
  in `research/Prior Art - stellaris-engine-fixes.md`. Adopted so far:
  - empty combat participant entries not inserted (bit 262144, their `skip_empty_combat_entries`);
  - the megastructure affordability answer kept for one placement search (bit 2^27, their `mega_afford_cache`);
  - ticks batched up to the AI's tick or the day's tick at the fastest speed (bit 2^28, their `batch_ticks`);
  - the C runtime heap served by mimalloc (bit 2^48, their `mimalloc`), here from the injected DLL: blocks of the old
    heap stay on it;
  - fleet automation's intel lookup answered from per-search tables (bit 2^29, their `fast_intel_lookup`). Which
    answers to keep per (country, owner), per country and per system is their decomposition. Cut in 1.4: on 4.6 it
    had no work;
  - the income target loop's rounds after the first counted, not run (bit 2^30, their `fast_income_target`). Setting
    the total and the count to the round before the last, at round 1, and letting the engine finish is their method.
    Cut in 1.4: it bought nothing measurable;
  - the war score's distance malus counted per jump above the malus distance (bit 2^49, their `war_distance_slope`);
    rewriting the comparison as a subtraction, so the engine's own multiply takes `d - DISTANCE`, is their method;
  - the survey blacklist emptied every month (bit 2^50, their `survey_blacklist_monthly`);
  - idle colony ships no longer blocking new ones, idle construction ships searching wider, the boss threat floor, the
    opportunist war weighing and the war plan check (bits 2^52, 2^53, 2^54, 2^60, 2^61; their `colonizer_idle_days`,
    `constructor_idle_days`, `boss_threat_floor`, `opportunist_wars`, `war_plan_check`);
  - the build plan kept through the month with blocked items deferred to its end, and the walk passing over items it
    cannot order (bits 2^62, 2^63; their `build_plan_keep`, `build_plan_skip_unaffordable`). Deferring before the walk
    and keeping the unordered items after it is their method;
  - `AddResource`'s whole units kept in 64 bits (second word, bit 42; their `resource_amount_rounding`). The two
    replacement instructions are theirs.

  The idea is re-implemented; their code and byte patterns are not copied. `tools/engine_fixes_sites.py` reads their
  patterns from a local checkout to measure which still match an executable; it ships none of them.

### stellaris-perf licence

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

## Third-party code shipped

- **MinHook 1.3.4** by Tsuda Kageyu, BSD 2-Clause licence: `third_party/minhook-1.3.4/LICENSE.txt`
