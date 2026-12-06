# Versioning

Every build that reaches the game gets its own number, so no step of the work is lost between releases.

- **Major.minor** (`1.4`) is a release line. **Patch** (`1.4.N`) is one deployed build inside it.
- `1.4.0` is commit `d7a90a8`, the build deployed on 2026-12-04 (all of 1.3's features on, plus 1.4's additions).
- Each later build that is deployed for testing takes the next patch number, in the same commit:
  - `VERSION` is set to the number, which the loader prints as `Stellaris Multithreading loader 1.4.N`;
  - an annotated tag `v1.4.N` is pushed on that commit;
  - one line is added to the table below.
- A build that fails its test keeps its number and its tag. The next fix takes a new number; numbers are never reused.
- Release builds for players take the line's last good patch number.

| Version | Commit | What changed | Bench result (canon save, 1 year) |
|---|---|---|---|
| 1.4.0 | d7a90a8 | 1.3 features all on, plus 1.4 additions; activity lines for every feature | pending |
| 1.4.1 | 179fe2e | Patch versions accepted by the build; first build with the per-subsystem clock (it timed no day in the game: fixed in 1.4.2) | 491 ms/day vs 676 vanilla (1.38x) on BENCH_2368, 2368.03 to 2368.12 |
| 1.4.2 | 48de3f6 | The per-subsystem clock times the game; war fronts; AI decisions on planning days | 443 ms/day vs 681.5 vanilla (1.54x) on BENCH_2368, 2368.03 to 2368.12; AI economy, pops, planets and techs equal to vanilla within 0.3% |
| 1.4.3 | a2a608c | Work leaves the main thread through one framework; strike craft speeds computed on the workers (strike_craft_speed, evidence-gated) | 404 ms/day vs 681.5 vanilla (1.69x) with strike_craft_speed on, BENCH_2368; micro update -24 ms/day, 0 mismatches over the year; AI health equal to vanilla |
| 1.4.4 | d3b7b35 | Strike craft served through battles and on by default; ship steps and unchanged auras skipped; planet icon tables from the workers; the engine's parallel passes can use every hardware thread (engine_task_threads) | 348 ms/day vs 681.5 vanilla (1.96x) with engine_task_threads on, BENCH_2368; the game uses 406% of the CPU (1.4.3: 277%), 8 threads busy instead of 4; AI health equal to vanilla |
| 1.4.5 | 20c1a5c | The clock times the micro update with its offloads on; engine_task_threads on by default; idle strike craft skip the manager's update (strike_craft_skip, off); eight features that bought nothing are cut | Same speed as 1.4.4 on BENCH_2368 (356.6 vs 356.1 ms/day, the same day, corrected for the game's one ~5 s monthly event); with engine_task_threads now on by default the shipped settings get 1.4.4's best result |
| 1.4.6 | cf92993 | The script watch's freed-name crash fixed; pass_grain, fleet_prefetch and component_weights built; strike craft passes skipped whole when every craft is idle; all-or-nothing start-up (unknown build or any failing feature: the whole extension off, with a warning at launch; the stable build reads no settings file) | 343.2 ms/day on BENCH_2368 corrected for the game's monthly event (1.99x vanilla), process CPU 410%; on the same window 9.4% faster than 1.4.5 and 6.6% faster than 1.4.4; the micro update 38 ms a day lower; AI health unchanged |
| 1.4.7 | 9dc80d7 | The tech alternatives' research checks and carriers' hangar refills on the worker pool; offloaded passes cost the main thread less; the designer's weights repaired; fleets and ships read ahead in the micro update; strike craft angles wrapped in closed form (off in the bench: it stopped the extension, fixed in 1.4.8); two flaky tests fixed at their cause | 327.2 ms/day on BENCH_2368 (2.08x vanilla), process CPU 444%; on the same window as 1.4.6, 1.9% faster (inside noise), the countries' daily update 11 ms a day lower; AI health unchanged |
| 1.4.8 | b6b8d4c | Strike craft angles wrapped in closed form (its install check now reads beneath our own patches); a whole-pass strike craft skip stores its new speeds on the worker pool; the AI dispatch can start the costliest country first (measured, no gain, left off) | 305.8 ms/day on BENCH_2368 (2.23x vanilla), process CPU 428%; on the same window as 1.4.7, 3.2% faster, the micro update 12 ms a day lower; AI health unchanged |
| 1.4.9 | 2eabce8 | Strike craft sines in a fixed-point series; the megastructure placement searches score their systems on the worker pool; the strike craft loop, the day's ship loop and the micro update's fleet lookups read ahead or skip empty probes; a failed start names its feature, and the suites start the whole set at once. Tested and left off: the worker pool waking as a tree (no gain) | 299.2 ms/day on BENCH_2368 (2.28x vanilla), process CPU 455%; on the same window as 1.4.8, 4.1% faster, the micro update 8 ms a day lower; AI health unchanged |
