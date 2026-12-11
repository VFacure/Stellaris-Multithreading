# Stellaris Multithreading

**Late-game single-player Stellaris, about 2.3 times faster.** A DLL that loads with the game and improves the engine
from the inside: more of the daily work runs on your other CPU cores, the AI empires stop recomputing what has not
changed, and the interface stops redrawing what nobody sees. It changes no game file, no mod file and no save.

On the project's benchmark, a 400-star late game with 52 mods on Stellaris 4.6.1, a game day takes **299.2 ms instead of
vanilla's 681.5: 2.28 times faster**, with four and a half of the machine's eight threads busy.

## Supported versions

**It runs only on the game code it was made for.** It checks the game's executable at every launch. The builds in this
table are the ones it was made and verified for. On any other build it looks for every piece of engine code it changes,
and starts only if each one is the same code, only moved. If even one piece has changed, it switches itself off
entirely: the game runs as plain Stellaris, and one warning at launch says so.

| Stable release | Stellaris | Store and platform | `stellaris.exe` SHA-256 | Verified |
|---|---|---|---|---|
| 1.0 (coming) | 4.6.1 (Corona Borealis, checksum 419c) | Steam, Windows | `9b78ebc2…948c8f` | by us |
| 1.0 (coming) | 4.6.0 (checksum 3d1a) | Steam, Windows | `6b23d65a…f0971c` | by us |

Other stores (GOG, the Microsoft Store and Game Pass) ship their own builds of the game, and we haven't tested them.
Reports and ports for them are welcome. A build we cannot get ourselves joins this table *verified by contributor*,
from the proofs its port attached ([how we accept a port](CONTRIBUTING.md#how-we-accept-a-port)).

### Your version isn't here? You can add it

Most Stellaris updates change some of that code and need a port, and every port someone sends in is one more version
that everyone can play with the speed-up. You don't have to wait for us, and you don't have to do it alone:

- **Port it with your coding agent.** Fork this repository, open it in your agent and hand it
  [docs/PORTING_FOR_AGENTS.md](docs/PORTING_FOR_AGENTS.md). The agent does most of the work; you play one short test.
- **Commit it and open a pull request**, as [CONTRIBUTING.md](CONTRIBUTING.md) shows. We verify every port on that game
  version ourselves, and the next stable release covers it, with your name in the changelog.
- **Can't port it? Tell us.** Open an
  [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
  issue and attach `stellaris_mt_start.txt` from your Stellaris folder. Porting helps more, because we can only build
  the versions we have.

## What it does

All its features run together, or none do: if one cannot start, the whole extension stays off. Single player only: in
a multiplayer game it switches itself off until you restart. [FEATURES.md](FEATURES.md) lists every feature with its
test. The main groups:

| | |
|---|---|
| **More work on more cores** | The engine's parallel passes use every thread. Strike craft, ships out of combat, fleet auras, research options, ship designs and megastructure placement are worked out on the other cores. Saves are written in parallel, byte for byte the same. |
| **The AI thinks less often, and only when it matters** | Each AI empire plans on its own day of the week, daily while a war reaches it, monthly before it meets a human. Idle AI fleets sleep, and AI answers are kept for the day. Your own empire is computed every day. |
| **Less work for the same result** | Faster modifier and flag lookups, square roots and sines without slow divisions, modifiers rebuilt once instead of many times, faster save writing and a faster allocator. |
| **A lighter interface** | More game ticks per frame at the fastest speed. While the game runs, the map redraws at most 10 times a second. Off-screen systems are not prepared, and tooltips are kept for a quarter of a second. |
| **AI and engine fixes** | Colony and construction ships, war scoring, build plans and surveys are fixed, resource totals no longer wrap, and a crash in new modded games is prevented. |

A few things you may notice, such as a fleet ceiling at 4,000 naval capacity and three cheaper engine settings, are
listed in the [player's guide](docs/RELEASE_README.md#what-you-might-notice).

## Install, update, uninstall

1. Download the latest [release](https://github.com/VFacure/Stellaris-Multithreading/releases). It holds `winmm.dll`,
   `stellaris_mt.dll`, the player's guide and `SHA256SUMS`.
2. Put `winmm.dll` and `stellaris_mt.dll` in your Stellaris folder, next to `stellaris.exe` (on Steam: **Manage →
   Browse local files**).
3. Start the game as usual. When it runs, `stellaris_mt.log` beside the game says `status 0 (ok)`.

**Update:** replace both DLLs with the new release's. **Uninstall:** delete both, and every file in that folder whose
name starts with `stellaris_mt`. Nothing else is installed, and your saves load with or without it. The
[player's guide](docs/RELEASE_README.md) covers Windows Defender, the launch warning and what each of its reasons means.

**Find which mods slow your game:** [profiler/](profiler/) is a separate tool in this repository. It runs the game's own
script profiler and ranks your mods, and their scripts, by the game time they cost.

## Something wrong?

Open a [Bug or crash](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=bug_report.yml) issue and
attach `stellaris_mt.log` and `stellaris_mt_start.txt` from your Stellaris folder. The
[player's guide](docs/RELEASE_README.md#reporting-a-problem) lists what else helps.

## For developers

Building, testing, the porting guides and the project's design notes are indexed in [docs/README.md](docs/README.md).

## Credits and licence

**Made with AI.** This mod was built with AI coding agents, and ports are made with them too:
[AI_DISCLOSURE.md](AI_DISCLOSURE.md) says how, and why.

Many features re-implement ideas from stellaris-perf (Yidhar) and stellaris-engine-fixes (Anodarai), and the extension
uses MinHook and mimalloc; [CREDITS.md](CREDITS.md) credits each one. The project's own code is under the MIT licence
([LICENSE](LICENSE)). Stellaris is a trademark of Paradox Interactive; this project is not affiliated with or endorsed
by Paradox Interactive.
