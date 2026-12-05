# Stellaris Multithreading

A speed-up for **single-player Stellaris**. It makes the late game lag less: more of the engine's work runs on your
other CPU cores, the AI empires think less often, and the engine stops doing work twice.

It changes **no game file and no mod file**. It never writes to `common/`, events, defines, localisation or your mod
folder, so every mod you use keeps working as it is. Everything happens inside the running game. (It only reads the
mods' event files once at start-up, to name in its log which mod each costly event comes from.)

**Works with:** Stellaris Corona Borealis **v4.6.1 (419c)** and **v4.6.0 (3d1a)**, the Steam Windows 64-bit builds. With any other version it
does nothing, and the game starts normally.

**Single-player only.** In a multiplayer game it switches itself off, and that game is plain vanilla.

## Install

The zip holds three files. Put all three in your Stellaris folder, next to `stellaris.exe`. On Steam, that is the
folder that opens when you right-click Stellaris and choose **Manage → Browse local files**.

| File | What it is |
|---|---|
| `winmm.dll` | The loader. Windows loads it with the game, and it starts the speed-up. |
| `stellaris_mt.dll` | The speed-up itself. |
| `stellaris_mt.ini` | The settings. The safe speed-ups are on. You don't need to change anything. |

Then start Stellaris the way you always do.

**Updating from an earlier version?** The installer keeps your choices but turns off, and names, the features this
version turns off for safety. If you update by hand, replace all three files, `stellaris_mt.ini` included: an older
settings file keeps those features on, because the game does what the file says.

### Windows Defender

A DLL that loads itself into a game looks like malware to an antivirus, so Windows Defender may block or delete these
files. If that happens, add an exclusion for each one:

1. Open **Windows Security**, then **Virus & threat protection**, then **Manage settings** (under *Virus & threat
   protection settings*).
2. Scroll to **Exclusions** and choose **Add or remove exclusions**.
3. Choose **Add an exclusion → File**, and pick `winmm.dll` in your Stellaris folder.
4. Do the same for `stellaris_mt.dll`.

Exclude only these two files, never the whole Stellaris folder, and don't turn Defender off. If Defender already
removed a file, add the exclusion first, then copy the file back from the zip.

## Is it working?

Each time the game starts, the loader writes a short `stellaris_mt.log` next to `stellaris.exe`. Its `extension:` line
says `status 0 (ok)` when the speed-up is running. Any other status means it stayed off, and the game is running unmodified.

**All or nothing.** If the game is a version the extension was not made for, or any part of it cannot start, none of it runs and a warning at launch says so.
For example, `unsupported game build` means your Stellaris version is not the one above.

## Uninstall

Close the game, then delete these four files from your Stellaris folder: `winmm.dll`, `stellaris_mt.dll`,
`stellaris_mt.ini` and `stellaris_mt.log`. That's all. Nothing else was installed or changed.

Your saves are ordinary Stellaris saves. They load with or without the speed-up.

## Reporting a crash

Please send:

1. `stellaris_mt.log` and `stellaris_mt.ini` from your Stellaris folder, and, if they are there,
   `stellaris_mt_crash.log`, `stellaris_mt_crash.dmp` and `stellaris_mt_heap.dmp`. The speed-up writes these itself when
   something goes wrong; each game start replaces them. A `.dmp` file holds part of the game's memory at that moment,
   so send it only to us.
2. The game's own crash report: the newest folder in `Documents\Paradox Interactive\Stellaris\crashes\`, and
   `Documents\Paradox Interactive\Stellaris\logs\error.log`.
3. Your mod list (or say "no mods"), and roughly what was happening: the game year, the speed, and what you clicked.
4. Whether it also crashes without the speed-up. Move the three files out of the folder and try again. That one test
   tells us more than anything else.

## What it does

All of it is on by default, except what says "off by default" below. Each one is a line under `[features]` in
`stellaris_mt.ini`.

**More work on more cores**
- Off by default (`research_split`): the AI empires' research speed is computed for all of them at once, on your other
  cores, on the one day a month the game computes research. It saves almost nothing: the game does that work only once
  a month.
- Off by default (`piece_projects`, `piece_diplomacy`): whole pieces of each AI empire's day (special projects and
  situations; diplomacy) run on your other cores. They race the engine in ways that can corrupt the game's memory, so
  they stay off until that is fixed.

**The AI thinks less often**
- Each AI empire plans once a week, on its own day of the week, instead of every day. An empire at war still plans
  daily while the war reaches it (a battle, or fleets across a border with another empire at war, in the last 30
  days, or a war joined in that time), and your empire always plans daily.
- An AI empire that has not met any human player plans once a month.
- AI colonies reshuffle jobs once a week, and AI research speed is recomputed weekly.
- The monthly and yearly "pulse" checks that mods and the game use are spread across the month and the year for AI
  empires, instead of all firing on the 1st. Each one still fires once a month or once a year.
- Repeated questions inside one AI empire's thinking are answered once: script weights, game rules, scripted triggers
  and threat estimates.
- Full-strength AI ships out of combat refresh their repair rates weekly.
- An AI empire at war weighs its decisions only on its planning day, as an empire at peace does: once a week, or once
  a month if it has not met you. It still enacts at most one decision each time, and plans everything else as before.

**The engine stops doing work twice**
- The spam guard: an engine operation that runs far beyond its normal rate without getting anywhere is cut to a few
  passes a day. Some mods make the engine's ethics repair loop 1,000 times a day for nothing; the guard stops that, which
  is the largest gain in a heavily modded game.
- A faster memory allocator (mimalloc), and recycled memory blocks.
- Modifiers that are marked for recalculation many times in one day are recalculated once.
- Colonies' monthly updates batch their modifier refreshes, and the pop-job assignment that ran twice in a row runs once.
- Faster flag checks, string comparisons and number formatting. Empty combat entries are skipped, and ships that gain
  no experience today are skipped too.
- Fleet paths for AI fleets are kept for the day, until borders or hyperlanes change.
- Saving is faster and writes exactly the same save.
- At the fastest game speed, each frame runs more game ticks.
- Three engine settings are set to cheaper values while the game runs (`define_tuning`): how often triggered modifiers
  update, how often automated fleets search, and how readily pops change jobs. A mod that sets these keeps its own
  values.

**A lighter interface**
- While the game is unpaused, the screen redraws at most 10 times a second, so more of each second goes to the
  simulation (`render_cap`). Paused, in menus and while loading, it draws at full speed.
- The textures the game loaded on demand in earlier sessions (ships, planets, portraits, effects) are read ahead on a
  background thread at the next start, at most 2 GB, so loading them later comes from memory instead of the disk.
- Tooltips, the cursor's "can move there" check and fleet ETAs are refreshed a few times a second instead of every
  frame. Fleet power in the interface, and the fleet window's upgrade and reinforcement panels, refresh once a second.
- Systems off the edge of the galaxy map are not prepared until you scroll to them.

**AI fixes** (adopted from stellaris-engine-fixes)
- Idle colony ships and construction ships no longer block the AI from building or searching for more.
- The AI weighs war targets, hostile bosses, opportunist wars and war plans more sensibly, and stops planning wars the
  game would not let it declare.
- The AI's build plan lasts the month, and it skips items it can't order instead of stopping.
- AI science ships retry systems they could not survey every month instead of once a year.

**Big navies cost less**
- Idle AI fleets sleep: a full-strength ship of an AI fleet at peace, with nothing to move and out of combat, updates
  on its empire's weekday. Any move, battle, damage or war wakes it that day. Your ships never sleep.
- A modifier's value is found several modifiers at a time instead of one by one, with the same answer. Heavily modded
  games carry long modifier lists, and fleet upkeep looks them up for every ship.
- Ship upkeep remembers its economic modifier step when the inputs repeat (ships of one design in one fleet), and the
  engine's integer square roots (ship movement above all) use the processor's own instruction. Both give exactly the
  same numbers.

**A numbers fix**
- Resource totals above 2,147,483,647 no longer wrap round to negative.

## What you might notice

- **No country starts a warship once it uses 4,000 naval capacity or more**, you included. In ordinary games no country
  reaches it; it binds when a mod inflates AI economies. Your shipyard order is then not queued and nothing is spent,
  and `stellaris_mt.log` says why. To turn it off, set `naval_capacity = 0` under `[fleet_ceiling]` in
  `stellaris_mt.ini`.
- AI empires are as challenging as before, but their arithmetic is not exactly vanilla's: they plan weekly and keep
  some answers for a day. Your own empire is computed exactly as in vanilla, except for the three engine settings
  above, which apply to every empire: set `define_tuning = off` for vanilla's values.
- The map redraws at 10 frames a second while the game runs (see above). Set `render_cap = off` for a smooth map.

## If your modded game is slow

Play until it gets slow, close the game, and look at `stellaris_mt_script.log` beside `stellaris.exe`. Every 30 game
days it lists the events, scripted triggers and on_actions that cost the most time per day, each with the mod that
defines it. Send it, with `stellaris_mt.log`, with your report.

## Credits

Several of these speed-ups are our own re-implementations of ideas from two open-source (MIT) projects:
[stellaris-perf](https://github.com/Yidhar/stellaris-perf) by Yidhar and
[stellaris-engine-fixes](https://github.com/Anodarai/stellaris-engine-fixes) by Anodarai. The memory allocator is
[mimalloc](https://github.com/microsoft/mimalloc) by Microsoft and Daan Leijen (MIT), and the hooks use
[MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu (BSD 2-Clause). The full notices are in `CREDITS.md`.

Stellaris is a trademark of Paradox Interactive. This project is not affiliated with or endorsed by Paradox Interactive.
