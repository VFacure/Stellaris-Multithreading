# Contributing

The project: https://github.com/VFacure/Stellaris-Multithreading

The contribution we need most is a **port**: Stellaris Multithreading working on a Stellaris version it does not
support yet. Every Stellaris update changes the game's executable, and the extension switches itself off on an
executable it does not know. A port is mostly one command and a careful review, and a coding agent can do most of it
for you.

Bug reports are welcome too: see [Reporting a problem](https://github.com/VFacure/Stellaris-Multithreading/blob/main/README.md#reporting-a-problem) and the issue forms. Feature work
is closed for now (1.4.9 is the stable version), so please open an issue before writing other code.

## First, tell us

Open an [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
issue and attach `stellaris_mt_start.txt` from your Stellaris folder. The extension writes that file at every launch.
It names your game version and the executable's SHA-256, which is how we tell builds apart. Someone may already be
porting your version, and the file lets us check your executable against ours.

## Porting it yourself

### With your coding agent

Fork the project on GitHub, clone your fork, open it in your agent (Claude Code, Codex or any other that can run
commands on your PC), and give it this:

> Read `docs/PORTING_FOR_AGENTS.md` (https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md) and follow it to port this repository to my Stellaris executable at
> `<path to stellaris.exe>`. Do not start the game: ask me when the in-game test is due. Stop and ask me before you
> leave a feature off or change any source file.

The brief holds the rules the agent must keep, the order of work and what counts as proof. You will be asked to do one
thing yourself: start the game with the built files, play a few game months on a copy of a save, and hand back two
files.

### By hand

Follow [`docs/NEW_GAME_BUILD.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/NEW_GAME_BUILD.md), the order of work, with
[`docs/UPDATING.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md) for each step's commands. In short:

1. Set up once: Windows 10 or 11, Git, Python 3.11 or later, PowerShell 7, Stellaris from Steam, then
   `tools\bootstrap.ps1`.
2. Triage: `tools\port_triage.py --new-exe <your stellaris.exe>` says how big the port is.
3. Port: `tools\port_new_build.py ... --checks --fixtures` writes the draft manifest and `port_report.md`.
4. Review every row of the report that is not `unique`, and record each decision in `review.json`.
5. Regenerate, build, and run the suite for your build.
6. Test in the game, then write `RECOVERY.md`.

A newer one-command porter, `tools\port.py <stellaris.exe>`, is being built. When your clone has it, use it for steps 3
and 4: it writes `research\builds\<build id>\PORT_REPORT.md`, the report to attach.

## Your pull request

Use the pull request template's checklist. In short, the pull request holds:

- `research/builds/<new build id>/`: the manifest with its `stable` list, `review.json`, the port report and
  `RECOVERY.md`;
- the regenerated files (`src/adapters/`, `FEATURES.md`, `tests/ported_addresses.json`);
- a source change only where a feature's tool required one, each explained;
- in the description: your game version and the executable's SHA-256, every feature you left off and why, the suite's
  summary line, and `stellaris_mt_start.txt` and `stellaris_mt.log` from your game test.

It never holds:

- the game's executable, any `.exe`, `.dll` or `.bin` file, or any bytes extracted from the game;
- anything under `research/private/`;
- a save, or any file of the game.
The game belongs to Paradox; the repository holds only what was learned about each build.

## How we accept a port

We verify every port on that game version ourselves before it joins a release. Steam keeps the files of every
Stellaris version, so we download your exact executable and check its SHA-256 against your report. Then we run the port
again, rerun every feature tool and the suites, play-test it, and run our benchmark. When that passes, the port is
merged and the next stable release covers your version. If something does not hold, we say what in the pull request.
You are credited in the changelog and in `CREDITS.md`.

## Licence

The project's own code is under the MIT licence (`LICENSE`). By contributing you agree that your contribution is
under it too.
