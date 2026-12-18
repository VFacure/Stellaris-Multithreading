# Build adapters and supported builds

How the mod stores what it knows about each game build, which builds it supports, and the rules for adding one. A
native extension can't be promised to work on future engine builds, so it detects an unknown executable, leave its
engine alone, and qualify a separate adapter for it.

## When Stellaris updates

On an executable it doesn't know, the mod starts only if self-location finds the whole stable set. Otherwise it stays
off, so the game always runs, just without the speed-up until the port is done.

- [`NEW_GAME_BUILD.md`](NEW_GAME_BUILD.md): the order of work, from the update to a stable release, and the proof that
  release needs.
- [`UPDATING.md`](UPDATING.md): each step's commands, written for someone working from a fresh clone.

## The rule

Never make a new build work by adding its hash to a list or copying old addresses. A matching routine is a lead. Its
arguments, data layout, dependencies and behaviour still need checking.

A version string, nearby addresses or an old test result prove nothing about a new build. The 4.4.6 pathfinding
addresses, for example, point at unrelated code in 4.5.1.

## Supported builds

| Build id | Game | Store and platform | `stellaris.exe` SHA-256 | Status | Record |
|---|---|---|---|---|---|
| `4_6_2_acacab22` | Corona Borealis v4.6.2 (9281) | Steam, Windows 64-bit | `acacab222b23eac42b350ce6f0eb951b036cde3c6f282625dee33b2b3e710f38` | stable set, in 1.0.1 | [RECOVERY.md](../../research/builds/4_6_2_acacab22/RECOVERY.md) |
| `4_6_1_9b78ebc2` | Corona Borealis v4.6.1 (419c) | Steam, Windows 64-bit | `9b78ebc26d2a11e08a9d19bd158cae23e3b01797eb96505c775311f375948c8f` | stable set, in 1.0 | [RECOVERY.md](../../research/builds/4_6_1_9b78ebc2/RECOVERY.md) |
| `4_6_0_6b23d65a` | Corona Borealis v4.6.0 (3d1a) | Steam, Windows 64-bit | `6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c` | stable set, in 1.0 | [RECOVERY.md](../../research/builds/4_6_0_6b23d65a/RECOVERY.md) |
| `4_4_6_bc451c72` | Pegasus v4.4.6 (fdde) | Windows 64-bit | `bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a` | prototype: the first features only, no stable set | none |

Each build's manifest records its Steam depot manifests under `executable.steam_depots`, for downloading that
executable again ([`UPDATING.md`, step 2](UPDATING.md#2-get-both-executables)). The players' list of supported builds
is in `README.md`. Keep both tables in step.

## Where a build's knowledge lives

Use a build id with a hash prefix, never the version alone: two distributions or hotfixes can show the same version
with different executables. Keep their records apart until they're proven equal.

| File or folder | What it holds |
|---|---|
| `research/builds/<id>/manifest.json` | The executable's identity, every routine's address, size, hash and external references, layouts, each feature's state, and the `stable` list. The source of everything generated. |
| `research/builds/<id>/review.json` | The decisions a person made during the port ([below](#the-review-file)). |
| `research/builds/<id>/port_report.md` or `PORT_REPORT.md` | What the porter matched and what it left for review. |
| `research/builds/<id>/self_locate.json.gz` | The self-location plan for a build with a stable set. |
| `research/builds/<id>/RECOVERY.md` | The human record of the port ([below](#the-recovery-record)). |
| `research/private/<id>/` | Git-ignored: the executable, extracted routines, routine diffs, discovery reports, fixtures and suite records. |
| `src/adapters/` | Generated from the manifests by `tools/generate_build_adapters.py`, which also checks the schema. Never edit it by hand. |
| `src/build_adapter.hpp`, `.cpp` | The adapter type, the lookup by exact hash and by build id, and which features a build offers. |
| `src/smt_api.hpp` | Feature bits, status codes and the configuration format. |
| `src/build_guard.cpp`, `src/inject_main.cpp` | Refusing an unknown executable or an unqualified feature, and checking code before changing it. |
| `src/self_locate.cpp` | The stable start on an unknown executable. |
| `src/extension.cpp` | Installing the hooks from the chosen adapter. |
| `tests/ported_addresses.json` | Where each fixture test's addresses are on each build. |
| `tools/extract_test_kernels.py` | Manifest-driven private fixtures, and the harness patch points they must match. |
| `research/build_4_4_6.json` | Old 4.4.6 notes. The 4.4.6 manifest replaces them. |

Discovery tools (`tools/recover_build_routines.py`, `tools/map_parallel_tasks.py`) write reports, never manifests.
`tools/binary_query.py` checks the 4.4.6 hash unless you give `--expected-sha256` (or
`Binary(path, expected_sha256=...)`); that allows static reading of that file only, and approves no address.

### Feature states

Each manifest records a state per feature: `discovered`, `contract reviewed`, `standalone passed`, `runtime passed`,
`performance accepted` or `disabled`. A feature is compiled in as available only from `contract reviewed` on, and
`tools/test.ps1` runs its tests only then. Enable a feature only on a build where it passed every gate that applies.

Keep feature bits stable, and reject unknown bits and configurations of another version.

### Fixture tests on a new build

The fixture tests name engine addresses as 4.6.0 has them. On another build each one finds its place through
`tests/ported_addresses.json` (`P()` in `tests/ported.hpp`, and the fixture harness), keyed by the build id `test.ps1`
sets. A test whose harness is bound to a routine hash, or whose model is sized to a layout, needs a variant for the new
build, and the suite names it.

A harness that patches a routine's external references at fixed offsets is listed in the extractor's `HARNESS` table,
one variant per fixture size. When a new build moves those references, add a harness variant (in the table and in the
C++ test, which binds it to the reviewed routine hash). Don't loosen the table.

## The review file

`research/builds/<id>/review.json` holds what a person proved during the port. The porter applies it on top of every
draft, so a rerun keeps it. `research/builds/4_6_1_9b78ebc2/review.json` is a complete example.

| Key | Shape | What it is |
|---|---|---|
| `set` | `{path: value}` | A value a person proved, with the reason under the same path in `notes`. |
| `notes` | `{path: text}` | Why each `set` value is right. |
| `from_discovery` | `[[report, path, into]]` | A value a feature tool's discovery mode derived for this build: `path` inside `<report>_discovery.json` (or a named JSON file) in `research/private/<id>/`, copied to `into` in the manifest. |
| `write_tools` | `[tool]` | Feature tools whose `--write` mode owns their section. The porter runs them on every pass. |
| `features` | `{name: {state, note}}` | Each reviewed feature's state, with the reason. |

## What to check in a changed routine

1. Find candidates through callers, strings, call tables and control flow. Byte signatures only narrow the search, and
   an ambiguous match is a failure.
2. Recover the whole body: split unwind ranges, forwarding jumps, cold blocks and exceptional exits. One `.pdata` entry
   may cover only part of a function.
3. Compare old and new behaviour: argument order, return conventions, preserved registers, stack alignment, object
   fields, TLS layout, globals and indirect calls.
4. Look again at ownership, reentrancy, initialisation, destruction, invalidation, worker coordination and exceptions.
   The same arithmetic doesn't prove the same lifecycle.
5. Record the exact byte ranges and hashes of hooks and the code they depend on, with assumptions and paths left
   unresolved.
6. If the engine's contract changed, reject or redesign the replacement. Features that can't be qualified keep the engine's
   own code.

The oldest features have their own things to check:

| Feature | What must hold again |
|---|---|
| `byte_compare`, `string_equal` | String representation, bounds, return values, overlap behaviour, and hook overhead across input sizes. |
| `economic_batch` | Claim protocol, batch-scoped reads, callback mutation, output aliasing and atomic accumulation. Positive chunk caps are already proven not equal. |
| `task_context` | TLS slot and offsets, flag meaning, initialisation, pointer replacement, registry ownership and exceptions. |
| `task_trace` | The full callback ABI, forwarding bodies, one- and two-argument entries, activation status and timing overhead. |
| `modifier_scratch` | Token and index lifecycle, inline capacity, null hits, the overflow path, teardown and the real registry behaviour. |
| `resource_scale` | Signed counts, integer wrapping, division, scalar overlap order, pointer reloads and skipped accesses. |
| Pathfinding changes | The full cache key, topology and access invalidation, the failed-search sentinel, tie-breaking, intermediate-pair writes and scratch lifetime. |

Two things are still unknown in this engine. Don't infer modifier invalidation from construction-time tokens, and
don't infer a pathfinding cache's lifetime from the fact that a result is stored.

## Beyond the fixtures

Passing fixture tests, a matching game checksum and a few equal resource totals don't qualify a build on their own.

- Runtime: use copies of saves. Test start-up first, then save and reload, long runs, and work that invalidates
  caches often. Compare the game's state and its random number sequence where you can see them. Run a mutating engine
  routine once only; never run it twice to compare.
- Claims: multiplayer, Ironman, achievements and mod compatibility each need their own evidence before I claim them.
  The mod refuses multiplayer.
- Speed: bench the untouched game against the mod on the same build, with the same save and settings, by the rules in
  [`DIRECTION.md`, How to test](../DIRECTION.md#how-to-test). Never compare across game builds: that mixes the mod's gain
  with the engine's changes. Turn off a feature that regresses or stops paying for itself; the engine may have made it
  unnecessary.

## Releases and rollback

- A release names the exact executables it supports, with their game labels, store and platform, the DLL's hash and
  the validation evidence. It ships the mod's code and the notices of its dependencies, never extracted game code.
- On an unknown executable that self-location can't fully match, the mod installs no hooks and says so at launch.
  The list of known builds changes only through a reviewed release.
- Keep the last qualified release and its build record. To roll back, restart the game without the mod. An older
  release still refuses a newer build it can't fully match.
- The DLL stays loaded until the game closes. Unloading it while the game runs isn't supported.
- Keep copies of saves from before a test: a newer game's saves may not load in an older game.
- Port again after every game patch, however small it's said to be, and test the features together as well as one by
  one. Drop a build explicitly when I can no longer test it.

## The recovery record

Every port writes `research/builds/<id>/RECOVERY.md`. Cover these points:

```text
Build ID / game label / distribution:
Executable SHA-256 / PE architecture / image size / timestamp:
Previous supported build:
Source revision / toolchain / dependency versions:
Changed routine contracts and offsets:
Feature status and disabled features:
Generated metadata and fixture hashes:
Suite record and tested DLL hash:
Runtime state, RNG, save/reload and long-run evidence:
Baseline and modified timings, spread and workload:
Compatibility claims and open limits:
Release decision / date / release file hashes:
Rollback instructions and kept reference inputs:
```

A build is ready when its exact executable and its enabled features pass the correctness and speed checks, and
another maintainer can reproduce the evidence. Updating addresses is only part of that.
