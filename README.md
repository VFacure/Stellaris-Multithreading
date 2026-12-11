# Stellaris Multithreading

A performance mod for Stellaris that works on the engine instead of the scripts. It spreads more of each game day
across your CPU cores, makes the AI re-plan less often, and skips UI redraws you can't see. In our late-game test
(400 stars, 52 mods, 4.6.1) days run about 2.3x faster.

It's a DLL that loads with the game and leaves your game files, mods and saves alone.

Single player only. Windows, Steam, Stellaris 4.6.0 and 4.6.1.

## Supported versions

| Release | Stellaris | Store, platform | `stellaris.exe` SHA-256 | Verified |
|---|---|---|---|---|
| 1.0 | 4.6.1 (Corona Borealis, checksum 419c) | Steam, Windows | `9b78ebc2…948c8f` | by us |
| 1.0 | 4.6.0 (checksum 3d1a) | Steam, Windows | `6b23d65a…f0971c` | by us |

It only works on these builds. On any other build it looks for the engine code it changes, and if one piece is
different, it switches itself off and warns you at launch. It never runs half on.

We haven't tested the GOG, Microsoft Store or Game Pass builds. Reports and ports are welcome. A build we can't get
is listed as *verified by contributor* ([how we accept a port](CONTRIBUTING.md#how-we-accept-a-port)).

### Not on the list? Port it

Most game patches need a port, and we can only port builds we have. Every port you send in is a version everyone
gets to play.

- Fork this repo, open it in your AI coding agent and give it
  [docs/PORTING_FOR_AGENTS.md](docs/PORTING_FOR_AGENTS.md). The agent does most of the work. You play one short test.
- Open a pull request ([CONTRIBUTING.md](CONTRIBUTING.md)). We check every port, and the next release covers your
  version, with your name in the changelog.
- No agent? Open an
  [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
  issue with `stellaris_mt_start.txt` from your Stellaris folder.

## What it does

Strike craft, idle ships, fleet auras, research, ship designs, megastructure placement and saving run on your other
cores. AI empires plan weekly on their own day, or daily while a war reaches them, and idle AI fleets sleep. Your
own empire still runs every day. It also speeds up busy engine routines, lightens the UI at top speed, and fixes a
few AI and engine bugs.

Every feature runs or none do. In multiplayer it switches itself off until you restart. [FEATURES.md](FEATURES.md) has
the full list, and the [player's guide](docs/RELEASE_README.md#known-differences) covers the few things that play
differently, like a fleet ceiling at 4,000 naval capacity.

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

## Credits

Built with AI coding agents. [AI_DISCLOSURE.md](AI_DISCLOSURE.md) says how and why.

Many features re-implement ideas from [stellaris-perf](https://github.com/Yidhar/stellaris-perf) by Yidhar and
[stellaris-engine-fixes](https://github.com/Anodarai/stellaris-engine-fixes) by Anodarai, and the mod uses MinHook and
mimalloc. [CREDITS.md](CREDITS.md) has the details and licences.

## License

MIT ([LICENSE](LICENSE)). Stellaris is a trademark of Paradox Interactive. This project isn't affiliated with or
endorsed by Paradox Interactive.
