# Stellaris Multithreading

A performance mod for single-player Stellaris. It makes the late game run faster by spreading the engine's daily work
across your CPU cores, having the AI re-plan less often, and skipping UI work you can't see. It doesn't touch your game
files, mods or saves. Everything happens in memory while the game runs.

This is version 1.0. There are no settings: every feature runs, or none do.

Source, issues and the full docs: <https://github.com/VFacure/Stellaris-Multithreading>

## Supported versions

| Stellaris | Store, platform | `stellaris.exe` SHA-256 | Verified |
|---|---|---|---|
| 4.6.1 (Corona Borealis, checksum 419c) | Steam, Windows | `9b78ebc26d2a11e08a9d19bd158cae23e3b01797eb96505c775311f375948c8f` | by us |
| 4.6.0 (checksum 3d1a) | Steam, Windows | `6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c` | by us |

On any other build the mod looks for all the engine code it changes. If even one piece is different, it stays off, the
game runs as plain Stellaris, and a warning at launch tells you so.

GOG, the Microsoft Store and Game Pass ship their own builds, and we haven't tested them. Reports and ports are
welcome. A build we can't get ourselves is listed as *verified by contributor*.

## Install

1. Put `winmm.dll` and `stellaris_mt.dll` in your Stellaris folder, next to `stellaris.exe`. On Steam: Manage →
   Browse local files.
2. Start the game as usual.
3. To check it's running, open `stellaris_mt.log` in the same folder. Its `extension:` line should say
   `status 0 (ok)`.

`SHA256SUMS` has each file's hash, if you want to check your download.

Windows Defender sometimes flags a DLL that loads into a game. If it does, add exclusions for `winmm.dll` and
`stellaris_mt.dll` only (Windows Security → Virus & threat protection → Manage settings → Exclusions → Add an
exclusion → File). Don't exclude the whole folder, and don't turn Defender off.

## Update

Close the game and replace both DLLs with the new release's. Always both, from the same release. If there's a
`stellaris_mt.ini` in the folder (from a development build), delete it. The release doesn't read it.

The mod never updates itself and downloads nothing. If a Stellaris patch doesn't touch the engine code the mod
changes, the mod keeps working. Otherwise it switches off and warns you at launch, and you can keep playing without it
until we catch up. See [Unsupported versions](#unsupported-versions).

## Uninstall

Close the game. Delete `winmm.dll`, `stellaris_mt.dll` and every file starting with `stellaris_mt` from your Stellaris
folder. Nothing else was installed, and your saves load with or without the mod.

## The launch warning

If the mod doesn't start, a box titled "Stellaris Multithreading" pops up once at launch:

> Stellaris Multithreading is off: *reason*.
>
> The game runs without it. stellaris_mt.log beside the game says more.

Click OK and play. The game is plain Stellaris for that session. The box always shows when the mod is off, console or
no console.

| Reason | What happened | What to do |
|---|---|---|
| this version of the game is not one it was made for | Stellaris updated, or you're on a beta or an older version. | See [Unsupported versions](#unsupported-versions). |
| the game's code is not the code it was made for | Something else changed the game's code, often another engine fix with its own `winmm.dll`, or a damaged install. | Remove the other tool, or verify the game files in Steam. If it keeps happening, report it. |
| not every part of it could start, so none of it runs | One feature couldn't install, so they all stayed off. | Report it, with `stellaris_mt.log`. |
| it is for single-player games only | You started a multiplayer session. | Nothing. It's single player only. |
| stellaris_mt.dll cannot be loaded | The file is missing, or an antivirus blocked it. | Put the file back from the release. See Windows Defender under [Install](#install). |
| stellaris_mt.dll and winmm.dll come from different versions | One file was updated and the other wasn't. | Replace both with the files from one release. |
| stellaris_mt.dll is not complete | The file is damaged. | Download the release again. |
| anything else | An error the mod couldn't recover from. | Report it, with `stellaris_mt.log`. |

## The start report

Every launch writes `stellaris_mt_start.txt` next to `stellaris.exe`, replacing the last one, even when the mod stops
early. It has the game version and the SHA-256 of `stellaris.exe`, the mod's version and the SHA-256 of
`stellaris_mt.dll`, one line per feature (on or off, and why), and where to send the file if something's wrong. There
are no folder paths or user names in it.

The same text shows in a console window at launch. The window doesn't steal focus, and closing it never closes or
stalls the game. To hide it, set the environment variable `SMT_NO_CONSOLE=1`. The file is still written.

## Reporting a problem

Open a [Bug or crash](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=bug_report.yml) issue
and attach these two files from your Stellaris folder:

- `stellaris_mt.log`
- `stellaris_mt_start.txt`

Also tell us the warning's text if you got one, your game version (it's on the main menu), and your mods, or "no mods".

If the game crashed, add `stellaris_mt_crash.log`, any `stellaris_mt_*.dmp` file, the newest folder in
`Documents\Paradox Interactive\Stellaris\crashes\` and `Documents\Paradox Interactive\Stellaris\logs\error.log`, and
say roughly what was going on. A `.dmp` file holds part of the game's memory, so only attach it to your own issue.

The most useful test of all: does it crash without the mod too? Move `winmm.dll` out of the folder and try again.

## Unsupported versions

After a Stellaris patch the warning may say "this version of the game is not one it was made for". The game runs
without the mod until a release covers the new version, and most patches need a port first.

- If you have an AI coding agent, you can port it yourself and open a pull request. We'd love that, because we can
  only build the versions we have.
  [CONTRIBUTING.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md) shows how, with a
  prompt for your agent, and the agent reads
  [docs/PORTING_FOR_AGENTS.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md)
  first.
- If you can't, open an
  [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
  issue and attach `stellaris_mt_start.txt`. It tells us your version and your executable's hash.

We check every port before a release includes it.

## Known differences

These are part of this release and can't be turned off.

- No country starts a new warship once it uses 4,000 naval capacity or more, and that includes you. Ships it already
  has stay, and science, construction and colony ships are never blocked. Normal games don't get there. It only
  matters when a mod inflates AI economies. Your shipyard order is then not queued, nothing is spent, and
  `stellaris_mt.log` says why.
- While the game is running, the map draws at most 10 frames a second. Paused, in menus and while loading it runs at
  full speed.
- Three engine settings are cheaper for every empire, yours too. Triggered modifiers update every 10 days instead of
  5, automated fleets look for work every 60 days instead of 30, and pops change jobs at a threshold of 1.10 instead
  of 1.05. A mod that sets one of these keeps its own value.
- The AI isn't exactly vanilla. AI empires plan on their own day of the week and reuse some answers for a day, so their
  choices can differ a little. They're just as capable. Your own empire is computed as in vanilla, apart from the
  points above.
- Your fleets' route lines and travel times on the map can lag by up to a quarter of a second, and so can tooltips.

## Safety

- It never changes the game's files, your mods, your saves or your settings. Saves come out exactly as the game writes
  them.
- Before it patches anything, each feature checks that the engine code is exactly the code we reviewed and tested. If
  one check fails, or one feature can't start, nothing runs.
- Work moved to other cores is checked against the engine's own result. On the first passes, and on one in 64 after
  that, the engine does the work too and we compare. The first mismatch hands that work back to the engine for the
  rest of the session, with a line in the log.
- Every feature is tested against the engine's own machine code before release, and the whole mod is benchmarked in
  the game.
- If something goes wrong, it writes a crash report and a memory dump next to the game so we can trace it.
- Multiplayer needs every player's game to compute exactly the same thing, and the AI changes deliberately don't. So
  in multiplayer the mod switches itself off until you restart the game.

## What it does

- More work on more cores. The engine's parallel work uses every thread, and strike craft, idle ships, fleet auras,
  research options, ship designs and megastructure placement are worked out on the other cores. Saves are written in
  parallel and come out identical.
- Less AI busywork. Each AI empire plans once a week, on its own day, instead of daily. It goes back to daily while a
  war reaches it, and plans monthly until it meets a human. Idle AI fleets sleep, and some AI answers are kept for the
  day. Your own empire is computed every day.
- Faster engine routines. Quicker modifier and flag lookups, square roots and sines without slow divisions, modifiers
  rebuilt once instead of many times, faster save writing and a faster memory allocator.
- A lighter UI. More game ticks per frame at top speed, the map capped at 10 fps while the game runs, off-screen
  systems skipped, and tooltips kept for a quarter of a second.
- AI and engine fixes. Colony and construction ships, war scoring, build plans and surveys work better, resource
  totals no longer wrap negative, and a crash in new modded games is gone.

[FEATURES.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/FEATURES.md) lists every feature with its
test.

## Speed

In our test a game day takes 299.2 ms with the mod and 681.5 ms without it, 2.28x faster. The test is an observer game
on Stellaris 4.6.1 at 2368.01.01: 400 stars, the 52 gameplay mods of a 63-mod playset, one game year at the fastest
speed (leaving out the first 60 days after loading), on an Intel i7-7700 (4 cores, 8 threads) at low graphics. Over
that year the AI empires' economies and tech kept pace with vanilla.

Your own gain depends on your game. Bigger, older galaxies and CPUs with more cores gain more. Our test is an observer
game, so the features that hold back AI empires that haven't met a human help more there than in a game you play. A
game that spends most of its day in mod scripts gains less, since scripts run on one thread. The
[profiler](https://github.com/VFacure/Stellaris-Multithreading/tree/main/profiler) shows which mods those are.

## Credits

Many features re-implement ideas from stellaris-perf by Yidhar (MIT) and stellaris-engine-fixes by Anodarai (MIT). The
mod uses MinHook by Tsuda Kageyu (BSD 2-Clause) and mimalloc by Microsoft and Daan Leijen (MIT).
[CREDITS.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/CREDITS.md) has the details.

Stellaris is a trademark of Paradox Interactive. This project isn't affiliated with or endorsed by Paradox
Interactive. Our own code is under the MIT licence.
