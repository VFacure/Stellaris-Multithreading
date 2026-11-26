# Credits

Stellaris is © Paradox Interactive. This project is an unofficial, community engine extension.

## Original project

- **GPT-6 Astra (OpenAI)**, with the owner: the build-adapter framework, the exact-build safety checks, the
  differential testing method, and features 1–64 (v0.01).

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
    second call of each pair by its return address is their method;
  - the save's number formats written without the runtime's printf (bit 2^21, their `save_fast_format`). Hooking the
    two thunks and comparing each format with the runtime at start-up are their method; the format list is 4.6.0's;
  - the GUI's fleet power answers kept for up to a second (bit 2^23, their `ui_power_cache` and `fleet_manager_cache`);
  - the upgrade button's affordability answer kept while no input happens (bit 2^24, their `fleet_upgrade_cache`; the
    input rule follows their `perf_input`);
  - the fleet manager's reinforcement pass at most once a second (bit 2^25, their `fleet_manager_reinforce_ms`).

  The instruction patterns that locate these sites (`tools/code_patches.py`, `tools/render_cap.py`) and the replacement
  bytes of the two code patches follow their source closely, so their notice is reproduced below.
- **stellaris-engine-fixes** by Anodarai, MIT licence: <https://github.com/Anodarai/stellaris-engine-fixes>. Surveyed
  in `research/Prior Art - stellaris-engine-fixes.md`. Adopted so far:
  - empty combat participant entries not inserted (bit 262144, their `skip_empty_combat_entries`);
  - the megastructure affordability answer kept for one placement search (bit 2^27, their `mega_afford_cache`);
  - ticks batched up to the AI's tick or the day's tick at the fastest speed (bit 2^28, their `batch_ticks`).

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
