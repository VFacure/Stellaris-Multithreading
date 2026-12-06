# Launch draft (not linked; not the live README)

> **Status, 2026-12-06: superseded for the stable release.** The stable release is 1.4.9, and its player pages are
> `README.md` and `RELEASE_README.md`: the benchmark (299.2 ms a game day against vanilla's 681.5, 2.28x), install,
> update, uninstall, the launch warning, reporting, and the fixed set of 82 features with no settings file. The
> numbers below are the 1.4 draft's and are out of date; so is everything that mentions `stellaris_mt.ini`, which the
> stable release does not read. Answered since: problems are reported on the project's GitHub Issues. Still open for
> the owner: the announcement (section 3) at 1.4.9's numbers, the download link, Ironman and achievements, and the
> update promise after a Stellaris patch.

A draft of the player-facing pages for the first public release on Stellaris 4.6.1. Each number names the note it
comes from. **TODO** marks what is not measured or not known yet; nothing here may be published while a TODO stands
in its section.

**State:** the 1.4 build and its release defaults (`CHANGELOG.md`, 1.4: "Release defaults reviewed for risk"). The
public release is this build, presented as 1.0.

Contents:
1. The README for players
2. FAQ
3. An announcement (Workshop or forum)
4. Sources and open items

---

## 1. The README for players

### Stellaris Multithreading

**Late-game Stellaris, faster. Play with whatever you want.**

A free speed-up for single-player Stellaris. It loads with the game and makes the engine do its daily work on more of
your CPU cores, stop recomputing what has not changed, and stop drawing what nobody sees.

- **No mod files, no game files.** It never writes to the game's folders, your mods or your saves. Every mod you use
  keeps working as it is.
- **Nothing to set up.** Put three files next to `stellaris.exe` and play.
- **It checks before it touches.** It starts only on the exact game build it was made for, and each part checks the
  engine code it changes against a reviewed copy first. On anything else it stays off, and the game runs as usual.

#### How much faster

Wall-clock time for the same game days of the same save, at the fastest speed: once with the game as it ships, once
with the speed-up.

| Your game | Faster | Setup | Source |
|---|---|---|---|
| Vanilla, late game | **1.22x to 1.35x** (single years up to 1.43x) | One small content mod, a 2352 save: 10 years, and the first 3,553 days of a 50-year run | `README.md`, "Speed"; `research/Modded Benchmark 2026-11-30.md` |
| 61 mods, 2275 to 2300, observer | **1.68x** (304 ms against 510 ms per game day) | 25 game years from one save, with the project on and without it | **TODO:** the run log is private (`final_test/RUNS.md`); publish a summary note before quoting it |
| 61 mods, 2260 save, with one mod stuck in a loop | **3.43x** (0.462 s against 1.583 s per game day) | Ethics and Civics Classic made the engine repeat its ethics repair about 1,000 times a day; the spam guard cuts it to 2 | `README.md`, "Speed"; `research/Spam Guard.md` |

**What sets your gain:**
- **Vanilla gains steadily, and more as the galaxy fills.**
- **Heavily modded games vary most.** Their day is mostly the mods' own scripts, which the game runs on one thread.
  The speed-up helps most where a mod makes the engine repeat work: the spam guard finds and cuts that.
- **Huge AI fleets are the other big cost.** On a 2274 save where a mod's AI difficulty gave each AI empire up to
  22,500 naval capacity:
  - a game month took 15.0 s with the speed-up on;
  - deleting every warship took it to 7.8 s.

  That is why the fleet ceiling exists (below). **Source:** `research/Fleet Ceiling.md` for the cause. The 15.0 s and
  7.8 s come from the zero-fleet experiment, which is private (`final_test/ZERO_FLEETS_RESULT.md`). **TODO:** publish a
  summary, and measure the same save with the ceiling on from the start of the campaign. The experiment removed every
  ship, which is a bound, not a measured gain from the ceiling.

**TODO, the headline.** The mission is "4 or 5 times faster at no cost". No measurement shows that yet:
- the best measured gain, 3.43x, needs a broken mod;
- a typical modded game measured 1.68x.

Before launch, either measure a typical modded late game on the final 4.6.1 build that reaches it, or headline the
measured range. A projection (`research/Modded Engine Plan.md`: 2.3x to 3.9x for planned work) is not a measurement.

**What 1.4 adds** (`CHANGELOG.md`, 1.4). Exact speed-ups, the same results computed faster. **Their gains are
estimates; TODO (the benchmark):** measure the 1.4 build against the game as it ships, and against 1.3, on the same
save, before quoting any figure.
- **`isqrt_exact`:** the engine's integer square roots use the processor's square root, with the same result to the bit.
  Estimated about 0.4 s a game month on the 61-mod save (`research/Plan 1.4.md`, item 1). Measured 11x faster per root
  in a microbenchmark (`research/Exact Square Root.md`).
- **`modifier_scan`:** modifier lookups check four modifiers per step. The two lookups cost about 225 M cycles a game
  day on the 61-mod save, 86 M of it on the main thread (`research/Plan 1.4.md`, item 2). The plan's 0.6 to 0.8 s a
  month is for the full lookup index, which is not built; the scan takes a share of it.
- **`resource_table_memo`:** a ship's upkeep step is remembered when its inputs repeat, as for ships of one design in
  one fleet. It runs only for categories with no triggered modifier (`research/Resource Table Memo.md`).

#### What it never does

- **It never writes a file of the game's or a mod's.** It reads each mod's event files once at start-up, only to name
  in its log which mod a costly event comes from.
- **It never changes your saves.** Saves made with it load without it, and the other way round. (`README.md`, "Safety")
- **It never runs in multiplayer.** In a multiplayer session it switches itself off (see the FAQ).
- **It changes one thing you see.** `render_cap`, on by default, draws the map at most 10 frames a second while the
  game runs, so more of each second goes to the simulation. Paused, in menus and while loading it draws at full speed.
  Players who prefer a smooth map set `render_cap = off` in `stellaris_mt.ini`.

#### What changes the game itself, and how to turn each off

Most features are exact: the same results, computed faster. The ones below change the simulation on purpose. Each is
one line in `stellaris_mt.ini`, next to `stellaris.exe`. Change `on` to `off` and restart the game.

| Setting | What it does | Why | Turn it off |
|---|---|---|---|
| `fleet_ceiling` | No country (any AI empire, you, Fallen Empires, crises) can start a new warship once it uses 4,000 naval capacity. Ships it already has stay. Science, construction and colony ships are never stopped. | Mods that hand the AI huge economies can build fleets that cost several seconds a game month. Without such a mod it does not bind: in a 75-year test game with 63 mods and no AI-bonus mod, no country reached it (`README.md`, "Limits"; `research/Fleet Ceiling.md`). | `naval_capacity = 0` under `[fleet_ceiling]`, or any other number for another ceiling |
| `fleet_hibernate` (**TODO:** stays on only if the difficulty test reads clean) | An idle AI warship at peace (no orders, out of combat, at full strength) runs its daily update on its empire's weekday. Any move, battle, damage or war wakes it the same day. Your ships never sleep. A drive cooldown or timed effect on such a ship can end up to six days late. | Big AI navies sitting in port stop costing a full update every day. (`README.md`, "Every feature") | `fleet_hibernate = off` |
| `weekly_ai` | Each AI empire plans on its own day of the week. Empires at war, and yours, plan daily. | Spreads the heaviest AI work across the week. (`research/Weekly AI.md`) | `weekly_ai = off` |
| `ai_unmet_monthly` | An AI empire that has met no human player plans once a month. | Far-away empires stop costing a planning pass every week. | `ai_unmet_monthly = off` |
| `weekly_jobs`, `ai_ship_regen_weekly` | AI colonies reassign jobs, and idle full-strength AI ships refresh their repair rates, on the empire's weekday. | Daily recalculations a seventh as often for the AI. | the same name `= off` |
| `research_cadence` | Hold an AI empire's research speed between its weekdays. | Nothing on Stellaris 4.6: the game computes research once a month (`research/Research Monthly and Fleet Intel.md`). | `research_cadence = off` |
| `pulse_spread` | AI empires' monthly and yearly pulse events fire on each empire's own day instead of all on the 1st. Each still fires once. | No spike on the first of the month. | `pulse_spread = off` |
| `define_tuning` | Three engine settings get cheaper values in memory, for every empire, yours included: triggered modifiers update every 10 days instead of 5, automated fleets search for work every 60 days instead of 30, and pops change jobs at a slightly higher threshold. A mod that sets them keeps its values. | Less periodic work, with no file changed. (`research/Defines Quick Wins.md`) | `define_tuning = off` |
| The AI fixes: `ai_colony_ships`, `ai_construction_ships`, `ai_boss_threat_floor`, `ai_opportunist_wars`, `ai_war_plan_check`, `ai_war_distance`, `ai_build_plan_keep`, `ai_build_plan_skip`, `ai_survey_monthly` | Fixes to how the AI weighs colony and construction ships, hostile bosses and wars, keeps its build plan, and surveys. | The AI makes better use of what it has. (`README.md`, "AI and engine fixes") | each name `= off` |

#### Off by default, and why

Each is one line in `stellaris_mt.ini`; set it to `on` to use it.

| Setting | What it does | Why it starts off |
|---|---|---|
| `piece_projects` | Runs each AI empire's special projects and situations on the worker threads. | A race with the engine during new games: a situation that ends on a worker sends modifier changes into a set the engine writes from other threads. Under the Windows heap that corrupted the heap (3 crashes in 6 new-game starts with it on). |
| `piece_diplomacy` | Runs each AI empire's diplomacy piece (federation law votes, incoming transmissions) on the worker threads. | It can reach the same engine path when a federation law vote passes, and it has not been tested mid-game on the Windows heap. |
| `research_split` | Computes the AI empires' research speed on the worker threads on the one day a month the game computes research. | No measurable gain: the game does this work only once a month. |

**The AI stays as hard.** **TODO:** state the result of the A/B war-and-peace test (`research/private/ab_kit/PROTOCOL.md`)
before launch.
- Known so far: AI warship builds were equal with the project on and off on a 61-mod save. One war that ended in the
  project-off run kept going in both project-on runs, and that is being tested.
- Do not claim "no effect on difficulty" until that test reads clean.

#### Supported game builds

- **Stellaris 4.6.1 (Corona Borealis, 419c)**, Steam, Windows 64-bit.
- **Stellaris 4.6.0 (3d1a)** too: every feature is qualified on both builds (`FEATURES.md`, `research/builds/`). If
  the public release drops 4.6.0, this line goes.
- On any other build it does nothing, and the game starts normally.
- When Stellaris updates, the speed-up stays off until it is ported (FAQ).

#### Install

1. Download the release zip. It holds `winmm.dll` (the loader), `stellaris_mt.dll` (the speed-up) and
   `stellaris_mt.ini` (the settings).
2. Put all three in your Stellaris folder, next to `stellaris.exe`. On Steam, right-click Stellaris → **Manage → Browse
   local files**.
3. Start the game as usual. `stellaris_mt.log` appears next to `stellaris.exe`; its last line says `status 0 (ok)` when
   the speed-up runs.

**Windows Defender** may flag a DLL that loads itself into a game. Add an exclusion for `winmm.dll` and
`stellaris_mt.dll` only (Windows Security → Virus & threat protection → Manage settings → Exclusions). Never exclude the
whole folder, and never turn Defender off. (`RELEASE_README.md`)

#### Uninstall and roll back

- **Uninstall:** close the game, then delete `winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini` and
  `stellaris_mt.log`. Nothing else was installed or changed.
- **Roll back to an earlier release:** close the game and put the earlier release's three files over these.
- **Turn it off without removing it:** set every feature to `off` in `stellaris_mt.ini`. The loader still starts, and
  the log reads `active features 0x0`.

#### Ironman and achievements

**TODO: not known; do not claim either way.** No test has been run in an Ironman game or for achievements
(`VERSION_MAINTENANCE.md`: "Multiplayer, Ironman, achievements and mod compatibility each need their own evidence
before being claimed").
- What is known: it changes no game file, so the game's checksum is unchanged. That alone does not prove achievements
  work.
- Test before launch:
  - an Ironman game saves and loads with the speed-up;
  - an achievement unlocks in a vanilla Ironman game with the speed-up running.

#### If the game crashes

The speed-up writes its own crash report next to `stellaris.exe`. Please send:
- `stellaris_mt.log` and `stellaris_mt.ini`;
- `stellaris_mt_crash.log`, `stellaris_mt_crash.dmp` and `stellaris_mt_heap.dmp`, if they are there;
- your Stellaris version, and your mod list if you use mods.

(`RELEASE_README.md`, "Reporting a crash")

**TODO:** where to send them (GitHub issues, a forum thread, or both).

#### If your game is slow

Play until it gets slow, close the game, and send `stellaris_mt.log` and `stellaris_mt_script.log`:
- `stellaris_mt.log` names any engine work a mod makes repeat for nothing, where it happens, and whether it was cut;
- `stellaris_mt_script.log` lists every 30 game days the events that cost the most, each with its mod and Workshop id,
  and a sampled section: which events, scripted triggers and on_actions the game spent its time in, and the mods behind
  them. It is rotated at 5 MB, keeping one previous file (`CHANGELOG.md`, 1.4).

Together they usually name the mod. Both only watch. (`README.md`, "If your modded game is slow")

---

## 2. FAQ

**Does it work with my mods?**
- **Yes, as far as we know, because it never touches mod files.** It changes the engine's own code in memory, so it does
  not compete with mods for files.
- **Evidence:** in-game runs on a 61-mod playset, including 25-year runs in observer mode (`README.md`, "Safety";
  `research/Modded Benchmark 2026-11-30.md`).
- **Mods that change the engine itself may conflict.** These are other DLL or executable patches. Use one engine
  extension at a time. Two are known:
  - **stellaris-engine-fixes** also ships a `winmm.dll` loader, so installing one replaces the other
    (`research/Prior Art - stellaris-engine-fixes.md`).
  - **stellaris-perf** hooks many of the same engine routines; this project re-implements several of its fixes
    (`research/Prior Art - stellaris-perf.md`).

**Does it work in multiplayer?**
- **No, by design.** Multiplayer needs every player's computer to compute exactly the same game, and the AI and caching
  features deliberately do not.
- When a multiplayer session starts, it switches every feature off by itself. The one exception is the memory allocator,
  which keeps serving blocks it already handed out (`research/Lifecycle Robustness.md`, section 4).
- **TODO:**
  - confirm in a real multiplayer session that a game started with the speed-up installed connects and stays in sync;
  - until then, advise removing it before playing multiplayer.

**Can I remove it in the middle of a campaign?**
- **Yes.** Saves are ordinary Stellaris saves and load with or without it (`README.md`, "Safety").
- What changes after you remove it:
  - the game runs at vanilla speed;
  - the fleet ceiling no longer holds, so AI empires above 4,000 naval capacity build again;
  - AI empires plan every day again.

**Is it safe?** It starts only on the exact executable it was built for (SHA-256 checked). Every feature checks the
bytes of each engine routine it changes before changing it. Any difference leaves that feature off. (`README.md`,
"Safety")

**Why does Defender flag it?** It is a DLL that loads itself into a game, which is what malware does too. The source is
public in this repository, and you can build it yourself (`README.md`, "Building from source").

**Stellaris updated. Now what?**
- **It switches itself off on the new build.** Your game runs as vanilla until a port is released.
- **TODO, the update promise:** how soon after a Stellaris patch a port is released, and who does it.
- **You can port it yourself:** `docs/UPDATING.md` walks through it from a fresh clone, mostly one command and a review
  of what it reports.

**Can I fork it?** Yes. It is under the MIT License (`LICENSE`). `docs/UPDATING.md` covers porting, and `TESTING.md`
the test suite.

**Does it change the game's difficulty?** See "The AI stays as hard" above. **TODO:** the A/B result.

---

## 3. Announcement draft (Workshop or forum)

> **Stellaris Multithreading: a free speed-up for late-game single player**
>
> Late-game lag is mostly the engine doing its daily work on one core, and doing some of it twice. Stellaris
> Multithreading is a small engine extension that loads with the game. It runs more of that work on your other cores,
> lets the AI skip recalculating what has not changed, and cuts the loops some mods send the engine into.
>
> - **Measured:** 1.22x to 1.35x faster in a vanilla late game, 1.68x on a 61-mod game, and up to 3.43x on a modded
>   game where a mod made the engine repeat work. **TODO:** update to the final build's numbers.
> - **No mod or game files touched.** Play with whatever mods you want. Your saves stay ordinary saves.
> - **Single player only.** It switches itself off in multiplayer.
> - **Open source** under the MIT License: <https://github.com/VFacure/Stellaris-Multithreading>.
>
> If your modded game is still slow, it can tell you why: send us `stellaris_mt.log` and `stellaris_mt_script.log`, and
> they usually name the mod.
>
> Stellaris 4.6.1 (Steam, Windows). **TODO:** download link, and where to report problems.

**TODO (the owner):**
- **Where to post.** The Workshop does not host DLLs, so the Workshop item, if any, can only link to the release.
- **Paradox rules.** Check the forum rules on posting tools that load into the game.

---

## 4. Sources and open items

| Claim | Source |
|---|---|
| Vanilla 1.22x and 1.35x; years 1.24x to 1.43x | `README.md` "Speed"; `research/Modded Benchmark 2026-11-30.md` |
| 3.43x on the 2260 61-mod save; the ethics loop | `README.md` "Speed"; `research/Spam Guard.md` |
| 1.68x, 61 mods, 2275 to 2300 (A 304.2 ms, C 510.5 ms per day; project 1.0, game 4.6.0) | private `final_test/RUNS.md`. **TODO:** publish a summary |
| 15.0 s and 7.8 s per month, all fleets against none (1.3, 4.6.1) | private `final_test/ZERO_FLEETS_RESULT.md`. **TODO:** publish a summary |
| Fleet costs and the 4,000 ceiling; normal play 1,000 to 4,700 | `research/Fleet Ceiling.md` |
| Multiplayer switch-off; what stays | `research/Lifecycle Robustness.md` §4 |
| Saves load with and without it; exact-bytes checks | `README.md` "Safety" |
| Crash files; Defender | `RELEASE_README.md` |
| Ironman, achievements and multiplayer need their own evidence | `VERSION_MAINTENANCE.md` §5 |
| AI builds equal; the open peace question | private `AI Fleet Audit 2026-12-02.md`; test: `ab_kit/PROTOCOL.md`. **TODO:** result |

**Open items, for the maintainers:**
1. A headline measurement on the final 4.6.1 build: a typical modded late game, with the project on and off.
2. Publish public summaries of the 1.68x run and the zero-fleet experiment.
3. The A/B difficulty result.
4. Ironman and achievements.
5. A live multiplayer check.
6. Where crash reports go.
7. The update promise.
8. Where to announce.

The defaults for the public release are being reviewed for risk separately; the settings tables above describe the
current defaults and will follow that decision.
