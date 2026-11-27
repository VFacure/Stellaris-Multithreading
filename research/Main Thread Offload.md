# Main-thread offload, first half: AI evaluations, messages and the save (A8)

M-64 (Melchior), 2026-11-27. Build `4_6_0_6b23d65a`. Static analysis only: Stellaris was not launched or injected
into. Addresses are RVAs of that executable. Balthazar's B-33 takes the other half (GUI, map, outliner, tooltips, UI
path requests).

Every fact below is re-derived from the executable's instructions by `tools/main_thread_offload.py`, which compares it
with the value this note states. `tests/test_main_thread_offload.py` (in `test.ps1`) runs it, and catches 16 of 16
mutations: 12 wrong claims, and 4 byte changes made to in-memory copies of the executable. The derived section list is in
`research/private/4_6_0_6b23d65a/main_thread_offload.json`.

## The ranking

| # | Candidate | Runs on the main thread today? | Main-thread time a move would save | Decision |
|---|---|---|---|---|
| 1 | AI evaluations: candidate scoring, threat and war planning, build planning | **No.** Every country AI update already runs as a job on the engine's workers | None | Nothing to move. The serial remainder is the AI's commands, which are actions |
| 2 | Message building and checks | Only the player's messages are posted, with a short duplicate check and an append | Tens of microseconds a day at most | Not built. The display side belongs to B-33 |
| 3 | Save serialization | **Yes.** One thread writes the whole gamestate while the game waits | A share of each autosave pause (the gamestate text), not of the daily tick | Mapped (74 sections). Running the sections in parallel needs the write set of their writers, which only the sitting's heap watch can give. Routed to the A7 run |

No feature bit was taken. Feature2 bits 46 and 47 stay unused.

## 1. AI evaluations already run on the workers

**What the tick does.** At sub-tick 4 the tick calls the AI update `0x300080` (`research/Weekly AI.md`, *When the AI
runs*). That routine runs in three steps:

1. It makes sure every country has its AI object (the engine's `AI_ACTIVATE` bucket).
2. It hands the AI list to the dispatcher `0xc91d10` (`AI_PARALLEL`).
3. On the main thread, it gives each AI's queued commands (list `+0x530`, count `+0x53c`) to the session's command
   queue (`AI_COMMANDS`).

Everything the AI computes before it decides happens in step 2, inside each country's update (`0xc79860`, vtable slot
8, which tail-calls the planner and its ministers). Candidate scoring, threat (`0xcb0e90`), war planning and build
planning are all inside it.

**How the dispatcher runs them.** It reads three switches:

| Condition | Path | Where the updates run |
|---|---|---|
| AI debug console toggle on (`0x3380e14`; zero at load, set only by the handler `0xff46c0` that prints `AI Debugging on.`) | `0xc91f70`, the engine's parallel-for, mode 3, one AI per item | workers |
| `Threading.EnableTaskThreads` off (`0x2a296d8`, default **1**) | a plain loop calling slot `0x40` of each AI | main thread |
| `Enable.FrameSmoothing` on (`0x2a1c840`, default **1**) and `ticks_per_turn` (`0x2a1c844`, default **1**) equal to 1: the defaults | `0xc92050` | workers. The main thread steals unclaimed jobs (`lock cmpxchg` on the job state `+0x4c`) and steps frames (`0x2e6fb0`) while it waits |
| otherwise | `0xc91f70`, mode 3 | workers |

The worker count `0xc92050` uses is the job system's thread count plus one (`[0x382ff90]+0x6c8`). It runs serially
only when that count is 1, which means a one-core machine.

**So nothing of the AI's thinking is left on the main thread.** Its share of the AI phase is only the jobs it steals
while waiting. Moving more would mean running the AI beside the main thread's own serial work. B-31
(`research/Work Ahead.md`) showed that this races: the AI reads fleets, countries and wars that the main thread
changes in the sub-ticks between AI phases.

**What stays on the main thread, and why.**

- The activation loop is a lookup and a vtable test per country. A new AI object is created only once per country.
- The commands are the AI's actions: they become session commands and execute in the tick. They create, move and
  destroy objects and fire script, so they must stay on the main thread.

The direct-call graph agrees. Of the 30 routines that carry an `ai\*.cpp` source path, none is reached from the daily,
monthly or yearly update or the tick by direct calls. The one exception is `0xc79080`, which the activation step
reaches through `0xc79330`. The ministers are reached through virtual calls from the update.

## 2. Messages: nothing worth moving

- **The post wrapper** `0x3c2770` looks up the message's country. If no human plays it (`+0x35dc == 0`, the `is_ai`
  test) and the debug flags `0x2a2a193`/`0x2a2a1a3` are off, it deletes the message through its vtable's slot 0 and
  returns. It has 139 builders (direct calls and tail jumps).
- **The post** `0x3c2620` is the only routine that carries `message_system.cpp`, and it has 12 direct callers. It
  checks that the message is valid. If asked, it compares the message with each pending one (`0x3be480`, over the game
  state's list `+0x288`). Then it gives the message an id and appends it (`0x2965e0` into `+0x280`).

The cost on the main thread is building messages for AI empires that are then thrown away: scope targets
(`TARGET_PLANET`, `TARGET_SYSTEM`, `TARGET_FLEET`) and a few strings each. With dozens of such messages a day, that is
tens of microseconds. It cannot move to a worker, because each builder runs inside serial engine code that is changing
state at that moment. Skipping it would mean patching 139 call sites for a gain below the cost of the patches. Turning
message texts into display text happens when the GUI shows them, which is B-33's half.

## 3. The save: sections mapped, the parallel split waits for the watch

**A correction to C10.** C10 (`research/Event Pulses and AI Maths.md`) called parallel serialization blocked because
it "needs a consistent snapshot of every object". It does not. The gamestate writer runs while the game waits, so the
game state stands still for the whole write. A section could be serialized on a worker straight from the live objects.
The hazard is something else: whatever the writers themselves change while they write.

**The writer.** `0x2e0c80(game state, writer)` is a virtual of the game state (slot at `0x2522c20`). It writes the
header itself (first key `version`, then the date, the player, flags and the rest). It then writes 74 sections, each as
a key token (`0x1d61de0`) followed by a virtual `Write(writer)` (slot 1) of one object. 58 of the 74 are databases
held by the game state's container (`[state+0x750]`). Among them:

| Key | Container offset | | Key | Container offset |
|---|---|---|---|---|
| `country` | `0xfd8` | | `ships` | `0x1668` |
| `galactic_object` | `0x10b8` | | `fleet` | `0x1048` |
| `pop_groups` | `0x1198` | | `leaders` | `0x1080` |
| `pop_jobs` | `0x11d0` | | `buildings` | `0x1588` |
| `species_db` | `0x16a0` | | `districts` | `0x15c0` |

The full list, with each call site, is in the report. The writer object holds its depth at `+8`, its file at `+0x10`
and a binary flag at `+0x18`. The file is the memory file of `save_fast_writer`: blob `+0x80`, position `+0x94`.

**The split that would work.**

1. Hook `0x2e0c80`.
2. Inside it, catch each database's `Write` when it is called with the top-level writer, from a section site.
3. Run that `Write` on a worker into a private memory file, with the writer's depth and mode.
4. Before `0x2e0c80` returns, join the workers and splice the private blobs into the real one, in section order.

The text would be byte for byte the engine's, as long as each section's output depends only on the state and the
depth.

**Why it was not built: the blocker, with evidence.**

- **The writers' write set is unknown.** The 58 `Write` targets are known only at run time: the container
  constructor sets their vtables, and no direct reference names them. Each reaches the objects' own writers through
  further virtual calls. A static proof would have to cover every database class and everything it calls.
- **There are known shared-state touches.** These include the token table's lazy rebuild (`0x1d6a4a0` on the global
  table `0x3830150`, taken while it is incomplete) and the engine's thread checks (`Illegal call to
  AccessCurrentGameState!`, which reads the `0x3341108` flag and a thread-local bit). Any lazily filled cache in an
  object's getter is a third kind, and a static scan cannot rule it out.
- **No standalone test can run the section writers**, because they need a live game state. The project's gate is
  standalone tests plus caught mutations, so the move could not be proven here. The C-99 safety net does not cover it
  either: it fences countries and named globals, not the planets, pops, fleets and caches the sections read.

**What would unblock it: the sitting's heap watch.** Caspar's C-101 widens the write watch to general heap memory
(`heap`), and step C of the sitting now runs it. If the watch also gets a `save` candidate, it can record every write
the gamestate writer makes during one save in step C. That candidate is a watch window around `0x2e0c80` and is
Caspar's to add. The kit would also have to ask for one save in step C: today it tells the owner not to save, and the
save would go to the sitting's copy of the save folder, which the kit restores afterwards. If the run shows no shared
write apart from the token table and the thread checks, the split above can be built on that evidence, exactly as A7
(1) does for country pieces. The hand-off is recorded in Melchior's queue for the Star.

**The cheap parts.** Splitting off a static-database snapshot (`species_db`, `random_name_database`, `name_list`)
would gain nothing on its own, because those sections are small. The pause is dominated by the large live databases.
The `save_fast_writer` and `save_fast_format` features already make every section cheaper. The engine already zips and
writes the file on a job (`CSaveGameTaskManager`, C10).

**Gain, honestly.** This applies only to the autosave pause, never to the daily tick. stellaris-perf measured a 4.5
save phase of 677 ms, and 375 ms with their fast writer. Splitting the largest databases across the workers could take
a further large share of what remains. That is unmeasured, and it depends on the evidence above.
