# Main-thread offload, first half: AI evaluations, messages and the save (A8)

M-64 and M-65 (Melchior), 2026-11-27. Build `4_6_0_6b23d65a`. Static analysis only: Stellaris was not launched or injected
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
| 3 | Save serialization | **Yes.** One thread writes the whole gamestate while the game waits | A share of each autosave pause (the gamestate text), not of the daily tick | Built (M-65): the save watch (choice `save`) in step C, and the split (`save_split`, Feature2 bit 46), default off until the watch's verdicts |

M-64 took no feature bit. M-65 took Feature2 bit 46 (`save_split`). The save watch is a word of the write watch's choice, not a bit, so bit 47 stays unused.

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

## 3. The save: the save watch and the split (M-65)

**A correction to C10.** C10 (`research/Event Pulses and AI Maths.md`) called parallel serialization blocked because
it "needs a consistent snapshot of every object". It does not. The gamestate writer runs while the game waits, so the
game state stands still for the whole write. A section can be serialized on a worker straight from the live objects.
The hazard is something else: whatever the writers themselves change while they write.

**The writer.** `0x2e0c80(game state, writer)` is a virtual of the game state (slot at `0x2522c20`). It writes the
header itself (first key `version`, then the date, the player, flags and the rest). Its second argument, the writer,
lives in `rdi`. The routine makes 74 slot-1 virtual calls (`call [rax+8]`). 71 of them are sections, each a key token
followed by the `Write(writer)` of one object, with the writer passed by `mov rdx, rdi` right before the call. The other
three are not sections: two are predicates (`test al, al` follows), and one writes a date through a nested object
without the writer in `rdx`. M-64's count of 74 included them. Of the 71, 58 are databases held by the game state's
container (`[state+0x750]`). Among them:

| Key | Container offset | | Key | Container offset |
|---|---|---|---|---|
| `country` | `0xfd8` | | `ships` | `0x1668` |
| `galactic_object` | `0x10b8` | | `fleet` | `0x1048` |
| `pop_groups` | `0x1198` | | `leaders` | `0x1080` |
| `pop_jobs` | `0x11d0` | | `buildings` | `0x1588` |
| `species_db` | `0x16a0` | | `districts` | `0x15c0` |

The writer object holds its depth at `+8`, its file at `+0x10` and a binary flag at `+0x18`. The file is the memory
file of `save_fast_writer`: blob `+0x80`, position `+0x94`. The blob is `{vtable, storage +8, capacity +0x10,
size +0x14}`; its grow check allocates new storage and frees the old through the blob's own slot 3. The writer never
reads the file's size or position between sections: its direct uses of the file are the text write (slot `0x30`), a
yes/no query (slot `0x98`) and the file's name (`+0x20`).

`tools/save_sections.py` derives all of it from the instructions: each section's run (`mov rdx, rdi`, at most one more
`mov`/`lea`, the call: 6 to 13 bytes, no branch into it), the register moves the run makes, and the key. The
manifest's `save_sections` holds them, and `tests/test_save_sections.py` catches 9 kinds of wrong manifest.

### The save watch (choice `save`)

Each section call site is a mid-routine hook (`src/save_split.hpp`). Its handler replays the run's register moves,
then makes the call itself. With the write watch's choice `save`, the call runs inside its own watch window
(`country_write_watch.hpp`, the save window). That window has no subject country: every country and watched global is
protected, and with `heap` the rest of writable memory too, except the section's own output (the writer, the memory
file, the blob and its storage). Each window ends with a `save_section` line, so the log proves which sections were
watched. `tools/analyze_write_watch.py` gives each section a verdict as `save:<key>`, and lists the watched sections
that wrote nothing else under `save_parallel`. Only `clean` counts there: no per-country stream covers a random draw in
a save.

Step C of the sitting now asks the owner to save once at its end (`OWNER_SITTING.md`), with the choice
`research,projects,diplomacy,detection,save,heap`.

### The split (Feature2 bit 46, `save_split`, default off)

1. A section marked parallel is not written at its site. The handler keeps a copy of the writer as it is there (the
   depth), and where the text belongs (the blob's size).
2. When the gamestate writer returns, those sections are written on the worker pool (`parallel_pool.hpp`). Each goes
   into a private memory file over a private blob, clones of the real ones. The engine's own grow check allocates the
   private storage, and the blob's slot 3 frees it.
3. The texts are spliced into the real blob in section order (`splice_sections`), after one grow. The size and position
   move by what was inserted.

The save is then byte for byte the serial one, if two things hold:

- **A section's text depends only on the game state and the writer.** The first save of a process proves this on the
  live game. It writes every parallel section both ways, at its site and on the workers, and compares them. One
  difference turns the split off for the process, and saves stay serial.
- **No section writes what another reads.** This is the save watch's to show, and the reason no section is parallel
  before its verdict. The comparison cannot see it, because such a write changes the other section's text, not its own.

A session also refuses, and the save runs exactly as without the feature, when:
- the writer is binary;
- the file is not a plain memory file over a blob, written at its end;
- the blob's storage lies inside the blob;
- a writer copy would point into the writer itself;
- the token table is not built for every id.

**Which sections are parallel.** Each manifest section has a `parallel` flag, false until the sitting. For the
sitting itself, a file beside the DLL, `stellaris_mt_save_parallel.ini` (one key per line), replaces the flags, so the
Star can turn on the clean sections in the pause after step C without a rebuild. The kit writes it from the Star's go
and removes it afterwards. For release, the Star copies the verdicts into the manifest's flags.

**Proof (standalone).** `tests/save_sections_test.cpp` runs the engine's own writer routines (Caspar's save writer
fixture) behind the fast writer's hooks. Across random model saves and random parallel sets:
- the verifying save and every split save after it are byte for byte the serial save, size and position included;
- every private storage is released;
- a parallel section whose text depends on a later section's write is caught by the verifying save, which turns the
  split off;
- a binary writer, an unbuilt token table, a position before the end and a self-pointing writer each leave the save
  alone.

The splice is checked against a naive build. The section hook path is checked on a model routine with the 4.6.0 run
shape: replay, call, result and the restored bytes. The `watch` mode logs a section's store into a watched global
under `save`, with its key and site.

**Not proven here.** That the live writers keep to their output: the save watch shows it in the sitting. That a
section's text depends only on the state: the first live save shows it. And the gain. stellaris-perf measured a 4.5
save phase of 677 ms, and 375 ms with their fast writer. The split runs the parallel sections side by side after the
serial ones, so the pause shrinks by about the parallel sections' share, less one splice copy. That share is unmeasured.

**Risks left.** A section writer that throws, or that calls into engine code expecting the saving thread, would fail
on a worker. The `AccessCurrentGameState` guard (`0x7bddb7`) reads a global flag and a settings bit, not the thread,
so it is not such a check. Neither risk appears in the reviewed routines, and the live verifying save is the first
place either would show.
