# Defines quick wins (feature 32768)

Feature `32768` (`define_tuning`) sets three engine defines to cheaper values in memory, after the game has read its
defines. It ships no script or defines file. A define a mod changed is left exactly as the mod set it, because the DLL
writes only over the vanilla value.

| Rank | Define | Vanilla | Tuned | Expected gain | Risk |
| --- | --- | --- | --- | --- | --- |
| 1 | `NGameplay.TRIGGERED_MODIFIER_UPDATE_DELAY` | 5 | 10 | Halves triggered-modifier re-evaluation, the largest of the three: it runs for every game object on the daily tick, with 19 read sites in the engine. Feeds fewer dirty marks into the modifier flush (C4's target). | Low. Triggered modifiers (planet conditions, empire states) react within 10 days instead of 5, for the player too. Stability, amenities and similar figures can lag by up to 10 days after a change. |
| 2 | `NGameplay.AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS` | 30 | 60 | Halves the galaxy-wide target searches of idle automated fleets (pathfinding-heavy, scales with fleet count). | Low. An idle automated fleet that found no work waits up to 60 days before looking again. |
| 3 | `NPop.DEFAULT_CHANGE_JOB_THRESHOLD` | 1.05 | 1.10 | Fewer pops switching jobs on small weight differences, so fewer job reshuffles and the modifier and economy recalculations each switch causes. | Low to medium. Pops keep a job unless another is 10% better instead of 5%, so a planet can sit slightly below its best job mix. |

Gains are estimated from how often and how widely each value is used. They are not measured: the owner's end-of-plan
vanilla-against-modded profile (`PROFILING.md`) measures them.

## How it works

Every engine define is registered by a 29-byte thunk that loads the section name, the key, the address of the
define's global and the typed reader, then jumps to that reader. 2,491 such thunks exist in 4.6.0. Integer defines are
read with `%i` into an `int32`. Decimal defines are stored as a 64-bit fixed-point value times 100,000, so 1.05 is
105,000.

The build manifest (`research/builds/4_6_0_6b23d65a/manifest.json`, `defines`) records, for each tuned define, its
thunk, global, kind, vanilla value and tuned value, plus both readers. Before writing anything, the DLL checks:

- both readers' bytes and every thunk's bytes against their reviewed hashes;
- that each thunk's own RIP-relative loads name the recorded global and the reader of the recorded kind.

Then it covers both ways the DLL can start:

- **Injected into a running game:** the defines are already loaded, so each global holding its vanilla value is set
  to the tuned value at once.
- **Started with the game, or defines read again:** the two readers are hooked. Each hook calls the engine's reader,
  then tunes the global it just wrote, if that global is in the table and holds the vanilla value.

Every write is an atomic compare-and-exchange from the vanilla value, so a value a mod set is never overwritten.

**When each value takes effect.** The triggered-modifier delay and the fleet search cooldown are read from their
globals at every check, so they act at once. The job-change threshold is copied into each object when the object is
created (`0x448b49`). It reaches every object when the DLL starts with the game, but only objects created later when
the DLL is injected into a running game.

**Known limit.** A mod that sets one of these defines to exactly its vanilla value is indistinguishable from vanilla,
so its value is tuned too.

## Evidence

- `tools/verify_define_tuning.py` reads the installed executable and `common/defines/00_defines.txt`. For each tuned
  define it decodes the thunk, checks the section and key strings, the global and the reader, checks the vanilla value
  against the game's own file, and writes the private fixture `define_tuning.bin` and the report
  `research/private/4_6_0_6b23d65a/define_tuning_verification.json`. It refused four deliberately wrong manifests:
  wrong vanilla value, wrong global, wrong section, and wrong kind.
- `tests/define_tuning_test.cpp` (test group `define tuning` in `tools/test.ps1`) runs the vanilla-only write rule for
  both widths with guard words, the thunk decoder, the image check on the reviewed 4.6.0 bytes mapped at their RVAs,
  and the reader hooks: a vanilla read is tuned, a mod value is kept, a re-read is tuned again, and an unrelated
  global is untouched. Seven deliberate mutations were each caught: an unconditional write (both widths), the decoder
  ignoring the global, the hook ignoring the address, a skipped thunk hash, a skipped reader hash, and a missing
  hook call.
- No game was launched or injected.

## Considered, not applied

| Define | Why not |
| --- | --- |
| `NAI.COLONY_AUTOMATION_COOLDOWN`, `NAI.AI_TRADE_INTERVAL`, `NInterface.OUTLINER_UPDATE_EVERY_N_FRAMES` | Each global's only direct reference is its registration thunk. The engine may read the value through a base register or copy it elsewhere. Until that consumer is found, writing the global is not shown to change anything. The outliner refresh is a C9 target. |
| `NAI.FLEET_MAX_DISTANCE_LOOKUP` (`_LARGE`, `_HUGE`) | Shorter AI fleet mission searches would weaken the AI's reach. The owner wants a challenging AI. |
| `NPop.POP_GROUP_COLLAPSING_THRESHOLD` | Merging more pop groups would cut per-group work, but which group keys a merge preserves is not established. Needs recovery first. |
| `NGameplay.POP_ETHOS_DIVERGENCE_INTERVAL` | The owner's installed *Ethics and Civics Classic* already sets it to 360. The vanilla-only rule would leave it anyway. |
| `NGameplay.NUM_COMMANDS_PER_TURN` | Its effect on the simulation is not established. |
| `NGraphics.MAX_GFX_PROJECTILES` and other combat effect limits | The owner's *More Particles* mod raises them on purpose. |

## Next candidates

The thunk table makes every define's global known. A follow-up pass can rank the remaining cadence defines by their
read sites (a `div` or `idiv` by the global on a daily path is the signature found here), and find the consumers of
the three skipped globals above.
