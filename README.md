# Stellaris Multithreading

Stellaris Multithreading goes after something other Stellaris performance mods don't try: moving the game's work off
the main thread and onto your other CPU cores. The daily passes the engine already runs in parallel now use every
thread you have and share out their work more evenly. Strike craft, carrier hangars, research options, ship designs
and megastructure site searches are worked out on the other cores, and saves are written on several threads at once.

On top of that, it cuts the cost of the work that stays on the main thread. Lookups get faster, AI empires re-plan
only when they need to, and the UI stops redrawing what you can't see.

In our tests, that resulted in a range of 1.3x faster game speeds in early game up to 2.3x on late game! [Evidence](#evidence) can be found here.

There are no script changes. It's an engine injection, a DLL that loads with the game, so it doesn't touch your game
files or any mod, and it works with all of them.

The one catch is multiplayer, which is impossible with it. Multiplayer keeps everyone in step by having each player's
game do exactly the same calculations. This mod changes what runs and when, so players would go out of sync every
tick. It switches itself off in multiplayer until you restart.

Windows, Steam, Stellaris 4.6.0, 4.6.1 and 4.6.2.

## Supported versions

It works with all mods. What it needs is a game build it knows.

| Release | Stellaris | Store, platform | `stellaris.exe` SHA-256 | Verified |
|---|---|---|---|---|
| 1.0.1 | 4.6.2 (Corona Borealis, checksum 9281) | Steam, Windows | `acacab22…710f38` | by me |
| 1.0 | 4.6.1 (checksum 419c) | Steam, Windows | `9b78ebc2…948c8f` | by me |
| 1.0 | 4.6.0 (checksum 3d1a) | Steam, Windows | `6b23d65a…f0971c` | by me |

Every Stellaris patch is a new compile of the game, with a new `stellaris.exe` and a new hash, and the engine code
this mod changes usually moves or changes with it. So the mod only runs on builds it knows. On any other build it
looks for every piece of engine code it changes, and if one is different, it switches itself off and warns you at
launch. It never runs half on.

I want to support as many builds as I can, and that's what ports are for. I haven't tested the GOG, Microsoft
Store or Game Pass builds. A build I can't get is listed as *verified by contributor*
([how I accept a port](CONTRIBUTING.md#how-i-accept-a-port)).

### Not on the list? Port it

Most game patches need a port, and I can only port builds I have. Every port you send in is a version everyone
gets to play.

- Fork this repo, open it in your AI coding agent and give it
  [docs/PORTING_FOR_AGENTS.md](docs/PORTING_FOR_AGENTS.md). The agent does most of the work. You play one short test.
- Open a pull request ([CONTRIBUTING.md](CONTRIBUTING.md)). I check every port, and the next release covers your
  version, with your name in the changelog.
- No agent? Open an
  [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
  issue with `stellaris_mt_start.txt` from your Stellaris folder.

## Evidence

Every run is a small galaxy (400 stars) with 10 AI empires, in observer mode at the fastest speed, on one PC (Intel
i7-7700, 4 cores).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/img/speed-by-year-dark.png">
  <img alt="Real time per game year from 2200 to 2400 for an unmodded and a modded game, each without and with the mod: solid where measured, averaged over 27 runs, and dashed where it's a trend for years that weren't timed" src="docs/img/speed-by-year-light.png">
</picture>

Real time per game year, averaged over 27 runs. Solid lines are measured. Dashed lines are trends for the years a
setup wasn't timed.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/img/late-game-bench-dark.png">
  <img alt="One game year on the same 2368 save: 4 min 5 s with 52 mods, 1 min 48 s with Stellaris Multithreading added, 2.28x faster" src="docs/img/late-game-bench-light.png">
</picture>

The same 2368 save, one game year each way. This is the like-for-like result.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/img/century-time-dark.png">
  <img alt="Real time for a whole game, 2200 to 2400: in a modded game 7 h 45 min without the mod and 4 h 13 min with it; in an unmodded game 3 h 09 min without and 2 h 28 min with an early version of the mod. Part of each bar is trend." src="docs/img/century-time-light.png">
</picture>

A whole game, 2200 to 2400, added up from the first chart. The faded part of each bar is trend.

- Modded, with the mod against without it, measured: 1.31x for 2200-2224, 1.35x for 2225-2249, 1.48x for 2250-2274,
  1.59x for 2275-2299 and 2.2x at 2365-2369.
- Unmodded: I haven't timed 1.0 on an unmodded game. An early version of the mod, with fewer of its changes, ran 1.2x
  to 1.5x faster on the same saves.
- Most runs are different random galaxies, and those differ a lot, so read the gap between the lines as a guide.
- It wins back most of what a big playset costs. A heavily modded late game is still slower than an unmodded one,
  though.

[tools/make_evidence_charts.py](tools/make_evidence_charts.py) draws the charts from the timing files and says how
the trends are fitted.

## Install

1. Download `winmm.dll` and `stellaris_mt.dll` from the
   [latest release](https://github.com/VFacure/Stellaris-Multithreading/releases/latest).
2. Put both next to `stellaris.exe`. On Steam: Manage → Browse local files.
3. Start the game. `stellaris_mt.log` in the same folder should say `status 0 (ok)`.

To update, replace both DLLs. To uninstall, delete both and every file whose name starts with `stellaris_mt`. Your
saves load fine either way. The [player's guide](docs/RELEASE_README.md) covers Windows Defender and the launch
warning.

## Reporting bugs

Open a [Bug or crash](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=bug_report.yml) issue and
attach `stellaris_mt.log` and `stellaris_mt_start.txt` from your Stellaris folder.
[Here's what else helps](docs/RELEASE_README.md#reporting-a-problem).

## Mod profiler

[profiler/](profiler/) is a separate tool. It ranks your mods by how much game time their scripts cost.

## Building

[docs/README.md](docs/README.md) covers building, testing and the design notes.

## What it does

These all run together, or none do, and there's no settings file. [FEATURES.md](FEATURES.md) explains each one and
names its test. The [player's guide](docs/RELEASE_README.md#known-differences) covers the few that play differently,
like the fleet ceiling.

- Parallel passes use every hardware thread
- Parallel passes hand out smaller pieces of work
- Ship updates split one fleet per chunk
- Economy pass with an optional chunk limit
- Strike craft top speeds on worker threads
- Carrier hangar refills on worker threads
- Research option checks on worker threads
- Ship designer weights on worker threads
- Megastructure site scores on worker threads
- System view planet icons on worker threads
- Saves written on several threads
- Worker threads write results in place
- Faster task context lookup
- AI empires plan weekly, each on its own day
- AI at war plans daily only while the war reaches it
- AI that hasn't met a player plans monthly
- AI weighs decisions only on planning days
- AI monthly and yearly pulses spread out
- AI colonies reshuffle jobs weekly
- AI research speed updated weekly at peace
- AI modifiers rebuilt at most once a day
- Idle AI ships update weekly
- AI ships at peace recompute repairs weekly
- AI fleet paths cached for the day
- AI fleet paths kept until something changes
- AI threat sums kept for a day
- AI game rule checks cached per update
- AI scripted weights cached per update
- AI scripted triggers cached per update
- AI megastructure cost checks once per type
- Idle strike craft skip their update
- Ships out of combat skip the experience update
- Ships without hangars skip an idle step
- Fleets with unchanged auras skip the update
- Lighter combat map lookups
- No empty combat entries for fleets out of combat
- Ships in combat read the combat list in place
- Ship upkeep reuses repeated results
- Upkeep remembers logistics answers
- Memory read-ahead in the strike craft loop
- Memory read-ahead in the daily ship update
- Memory read-ahead in two fleet loops
- Memory read-ahead in the engagement and ship loops
- Faster strike craft turning math
- Faster square roots in ship movement
- Map capped at 10 frames a second while unpaused
- A day in 2 frames at top speed, not 5
- Off-screen systems skipped in the galaxy view
- Tooltips rebuilt only when something changes
- Fleet power display reused for a second
- Fleet upgrade cost reused for a second
- Fleet manager reinforces at most once a second
- Cursor move check reused for half a second
- Cursor travel time kept for 250 ms
- Fleet route lines kept for 250 ms
- Textures preloaded in the background at start-up
- mimalloc memory allocator
- Faster byte comparison
- Faster string comparison
- Flag checks eight at a time
- Modifier lookups four at a time
- Faster common modifier lookup
- Planets, pops and ships refreshed only on change
- Colony modifiers settled once a month
- Faster resource scaling math
- Faster sine and cosine
- Faster save writing
- Faster number writing in saves
- Three update defines raised, unless a mod changed them
- Engine work that repeats uselessly capped per day
- Crash guard for broken id sets
- Resource amounts no longer overflow
- AI war distance penalty fixed
- AI retries failed surveys monthly, not yearly
- Idle colony ships no longer stop the AI building more
- Idle construction ships look farther for work
- AI no longer underrates hostile bosses
- Opportunist AI counts its target's other wars
- AI drops war plans the rules forbid
- AI build plans last the month
- AI build pass skips what it can't order
- No new warships past 4,000 naval capacity

## Credits

Built with AI coding agents. [AI_DISCLOSURE.md](AI_DISCLOSURE.md) says how and why.

Many features re-implement ideas from [stellaris-perf](https://github.com/Yidhar/stellaris-perf) by Yidhar and
[stellaris-engine-fixes](https://github.com/Anodarai/stellaris-engine-fixes) by Anodarai, and the mod uses MinHook and
mimalloc. [CREDITS.md](CREDITS.md) has the details and licences.

## License

MIT ([LICENSE](LICENSE)). Stellaris is a trademark of Paradox Interactive. This project isn't affiliated with or
endorsed by Paradox Interactive.
