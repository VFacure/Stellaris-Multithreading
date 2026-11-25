# Decisions waiting for the owner

## Decided: single-player only (owner, 2026-11-25; recorded by C-91)

The mod is single-player only and refuses multiplayer. Multiplayer limits (desync, cross-machine determinism) are no
longer constraints; correctness within one game still is (no races, no corruption, no crashes). Enforcement, all keyed
to the engine's own `is_multiplayer` evaluator (`0x1b22c40` on 4.6.0, reading the pointer at `0x3341140`, byte `+0x180`):

- `SMT_Initialize` returns status 8 (`multiplayer_session`) and hooks nothing when the game is in multiplayer.
- Every parallel feature (bit 128 and up) re-checks the flag before each split and runs the original serial code
  otherwise, so a game that becomes multiplayer after the DLL loaded (the future installer's loader starts it with the
  game) gets no parallel work. `SMT_MultiplayerState` exports the reading for that loader.
- `smt_inject.exe` reads the same flag in the target before loading anything and refuses with exit code 9.
- A build without a reviewed guard routine offers no parallel feature (the adapter generator refuses it).

Open for a later item: the exact-replacement features 1 to 64 do not re-check live, because they change no result; if
the owner wants them off in a session that turns multiplayer after load, they need the same per-call check.

## Make this project a git repository (raised 2026-11-25, C-65)

Stellaris Multithreading has no version control. The workspace rule is that a project without `.git` gets no commit, so
the C-65 work (4.6.0 build adapter, generator, extractor, tests, TESTING.md) exists only in this folder. The maintenance
guide also asks for a source revision in every release record.

The existing `.gitignore` already keeps out everything that must not be published: extracted game code and private
evidence (`research/private/`), build output, the toolchain, the virtual environment and the runtime profile.

Proposal: `git init` here and create a private GitHub repository, as for the other projects. Waiting for your yes, because
this project is not one of the CNC3 repositories covered by the standing order.

## Windows Defender removed a test DLL (raised 2026-11-25, M-51)

During the M-51 standalone run, Defender flagged `build-m51\smt_injection_payload.dll` as
`Behavior:Win32/DefenseEvasion.A!ml` (a behaviour-based machine-learning detection) and deleted it. That file is the
project's own nine-line test payload (`tests\injection_payload.cpp`); the owned-process injection test loads it into a
test executable made by this project, and that test had just passed. Nothing else was flagged, and `build\` was not
touched. No agent changed Defender settings.

The same technique (loading a DLL into a running process) is how `smt_inject.exe` loads `stellaris_mt.dll` into the game,
so Defender may also react during your live tests. Your choice: restore the file from Defender's protection history and
allow it, add an exclusion for this project folder, or leave it. Until then, `tools\test.ps1 -BuildDirectory build-m51`
stops at the injection test and does not run the tests after it; M-51 ran those directly (see `SESSION_STATE.md`).

## Lift the no-execution restriction when convenient

The 4.6.0 build is ready for its first live test (see `TESTING.md`). Until you say so, no agent launches Stellaris,
injects into it or benchmarks it.
