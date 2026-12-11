# Contributing

The project: https://github.com/VFacure/Stellaris-Multithreading

The contribution we need most is a **port**: Stellaris Multithreading working on a Stellaris version it does not
support yet. On an executable it does not know, the extension starts only if every piece of engine code it changes is
the same code, only moved; most Stellaris updates change some of it, and then the extension switches itself off.

**Ports are made with an AI coding agent. We require it, and we want it**
([AI_DISCLOSURE.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/AI_DISCLOSURE.md)). If you have an
agent, please port your own version and open the pull request; open an issue only if you can't. Porting is the better
help because we can only build what we have: a version we don't own, a Mac build for example, can only come from
someone who does. Mac and Linux are bigger jobs than a new Windows version, because they are different programs.

Bug reports are welcome too: see [Reporting a problem](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/RELEASE_README.md#reporting-a-problem)
and the issue forms. Feature work is closed for now (1.4.9 is the stable version), so please open an issue before
writing other code.

## Port it with your agent

Fork the project on GitHub, clone your fork, open it in your agent (Claude Code, Codex or any other that can run
commands on your PC), and give it this:

> Read `docs/PORTING_FOR_AGENTS.md` (https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md) and follow it to port this repository to my Stellaris executable at
> `<path to stellaris.exe>`. Do not start the game: ask me when the in-game test is due. Stop and ask me before you
> leave a feature off or change any source file.

The brief holds the rules the agent must keep, the order of work and what counts as proof. You will be asked to do one
thing yourself: start the game with the built files, play a few game months on a copy of a save, and hand back two
files.

### What your agent will do

It follows [`docs/dev/NEW_GAME_BUILD.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/NEW_GAME_BUILD.md),
the order of work, with [`docs/dev/UPDATING.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md)
for each step's commands. In short:

1. Set up once: Windows 10 or 11, Git, Python 3.11 or later, PowerShell 7, Stellaris from Steam, then
   `tools\bootstrap.ps1`.
2. Triage: `tools\port_triage.py --new-exe <your stellaris.exe> --old-exe <the previous build's>` says how big the
   port is.
3. Port: `tools\port.py <your stellaris.exe>` writes the build's manifest and `PORT_REPORT.md`, the report to attach.
   It needs only your executable; given the previous build's too (`--old-exe`), it also ports the features outside
   the stable set.
4. Review every feature the report marks NEEDS REVIEW, record each decision in `review.json`, and run
   `tools\port.py` again: it applies `review.json`. A feature left off loses its sections from the manifest, and every
   feature that needs it is left off too; the porter does both.
5. Regenerate, build, and run the suite for your build.
6. Test in the game (your part), then write `RECOVERY.md`.

The older porter, `tools\port_new_build.py ... --checks --fixtures`, needs both executables and writes
`port_report.md`; `docs/dev/UPDATING.md` describes it. On Windows that is the same file as `PORT_REPORT.md`, and it
replaces the manifest: use one porter, not both.

## Can't port it? Tell us

Open an [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
issue and attach `stellaris_mt_start.txt` from your Stellaris folder. The extension writes that file at every launch.
It names your game version and the executable's SHA-256, which is how we tell builds apart, and it lets us check your
executable against ours. If someone is already porting your version, the issue for it says so.

## Your pull request

Use the pull request template's checklist. In short, the pull request holds:

- `research/builds/<new build id>/`: the manifest with its `stable` list, `review.json`, the port report and
  `RECOVERY.md`;
- the regenerated files (`src/adapters/`, `FEATURES.md`, `tests/ported_addresses.json`);
- a source change only where a feature's tool required one, each explained;
- in the description: which AI agent made the port, your game version and the executable's SHA-256, every feature you
  left off and why, the suite's summary line, and `stellaris_mt_start.txt` and `stellaris_mt.log` from your game test.

It never holds:

- the game's executable, any `.exe`, `.dll` or `.bin` file, or any bytes extracted from the game;
- anything under `research/private/`;
- a save, or any file of the game.

The game belongs to Paradox; the repository holds only what was learned about each build.

## How we accept a port

We verify every port before it joins a release.

- **A build we can get ourselves**, as with every Steam version of the Windows game (Steam keeps the files of every
  version): we download your exact executable and check its SHA-256 against your report. Then we run the port again,
  rerun every feature tool and the suites, play-test it, and run our benchmark. When that passes, the port is merged,
  the next stable release covers your version, and its row in the supported-versions table is marked *verified by us*.
- **A build we cannot get** (another store, a Mac or Linux version): we take it in good faith. Your pull request must
  give the executable's SHA-256 with its store and platform, and attach `stellaris_mt_start.txt` from a real launch,
  showing every feature located and injected and the status ok. We review the diff ourselves. The row joins the
  supported-versions table marked *verified by contributor*, and becomes *verified by us* if we ever get that build.

If something does not hold, we say what in the pull request. You are credited in the changelog and in `CREDITS.md`.

## Licence

The project's own code is under the MIT licence (`LICENSE`). By contributing you agree that your contribution is
under it too.
