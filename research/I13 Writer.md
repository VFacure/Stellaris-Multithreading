# I13: who writes into freed heap blocks

B-37, Balthazar. The C-107 crash (`research/C-107 Heap Corruption.md`) was a write into a freed block: mimalloc's link
to the next free block, the block's first word, had been overwritten. This note says what the evidence now shows, what
every candidate feature was checked for, and what was added so the next occurrence names more of the writer. Nothing in
it ran in the game: the Star ran the game, and its runs are the evidence below.

**Result: the writer is not named.** It did not strike again in 3,649 game days with the detector on, and the static
audit found no feature that writes through an address past the engine's free. The free site is now recorded, so the
next report names the engine routine that freed the block, as well as the block and the bytes written.

## What the runs show

Step P is the player install: the loader starts the mod at the game's WinMain, from the 2352.02.08 save, at the fastest
speed.

| Run | Build | `mimalloc_heap` | Free list | Days | Result |
| --- | --- | --- | --- | --- | --- |
| 01:12 | `949c8a14` (C-106 + B-36) | on | plain | 1,538 | crash in `mi_malloc` (C-107) |
| 01:22 | `949c8a14`, the same DLL | **off** | none | 18,249 | 50 years, no crash |
| 03:22 | `515a74dc` (C-107) | on | checked | 3,649 | 10 years, no crash, **no corrupted free list entry reported** |

What follows from them:

- **The same DLL ran 50 years with only `mimalloc_heap` off** (the masks differ only in bit 48: `0xf0ff…` against
  `0xf0fe…`). Every other feature ran those 50 years on the Win32 heap.
- **A double free is unlikely to be the cause.** Windows' heap checks a block's header when it is freed and, in a
  64-bit process, fails fast (`0xC0000374`) on a block that is already free. A double free in any of those features
  would most likely have ended the 50-year run.
- **So it is most likely a plain write after free, and a rare one.** The Win32 heap tracks free blocks in a bitmap, outside the
  blocks, so a write into a freed block costs nothing there until the block is reused. mimalloc keeps the link inside
  the block and reuses freed blocks first, so the same write breaks its list.
- **The checked free lists saw nothing in 10 years.** With them, any write of almost any value into a free block's
  first word is reported. One event in 4.2 years would predict about 2.4 in 10, and none was seen. That happens about
  9 % of the time at that rate. Either the writer is rarer than the first crash suggests, or it depends on timing.
  The second fits a race better than a stale pointer, because the run replays the same save on the same game.

## The audit

For each default-on feature, the question was: does it name an engine object, or a block, by an address kept past a
point where the engine can free it, and then write through it (or make the engine write through it)? "Kept" includes a
pointer handed to the engine in place of a copy.

| Feature | Verdict | How it was checked |
| --- | --- | --- |
| `modifier_scratch` | No | Its hit is the engine's own inline-slot hit of `0x34ef50`, instruction for instruction: flags at TLS `+0x10404` bit 0, 30 slots at `+0x10410`, the slot index at descriptor `+0x10`, the token at `+8` compared. It returns what the engine returns and writes nothing. |
| `modifier_cascade_gate` | No | It rebuilds only the node the engine's call hands it, at once. Children are kept by full id in the dependency set (`research/Modifier Lifecycle.md`), and a stale id is skipped by the engine itself. A parent record owns its source name: the append (`0x2d7080`) moves the name into the record and leaves the empty name behind, so holding a cascade back leaves no record pointing at a freed name. |
| `modifier_coalesce` | No | It compares and keeps addresses only; the gate's node is always the engine's argument. The country is read at the node's fixed offset inside it. |
| `colony_monthly_batch` | No | The pop group replay of I11 is gone (B-36). Inside the pass it only drops rebuilds of the frozen node and the cached-value recomputation. After the pass it touches only its own argument, the colony. The engine's caller (`0xf67855`) resolves each colony by full id before the pass and never touches it after, so a colony freed by its own pass would be a risk. No path that frees a colony inside its monthly pass was found, and no run showed one. |
| `pop_jobs_node_batch`, `pop_jobs_single_pass`, `weekly_jobs` | No | They skip a call or leave a colony out of a pass. They keep no pointer. |
| `ai_build_plan_keep`, `ai_build_plan_skip` | No | Plan items are `{CBuildableBase*, weight}` that the plan owns. The walk (`0xccfd90`) resolves every colony by full id (`0xd0a660`), and an ordered item's ownership moves out of the plan (`mov [r14],0`) before it is queued. A kept item is the plan's own object, and the monthly `CreateBuildPlan` deletes what is left. |
| `split_enablers` (under `piece_projects`, `piece_diplomacy`, `research_split`) | No | A post inside a split is deferred and the caller is told "posted". At replay a refused message is destroyed by the hook. All 11 direct callers of `post` (`0x3c2620`) were read: each destroys a refused message on the spot or ignores the result, and none uses the message after a successful post. The 139 callers of post-or-destroy cannot see the message after the call either. A worker's own null message is destroyed exactly once, by its caller or by the hook. |
| `research_split` (the safety net) | No, as configured | A discarded run's engine frames are dropped. A free made before the fault would then leave a dangling pointer, but only if the run frees memory that persistent memory still names. The research modifier writes only its out pointer and its own scratch lists (`tools/verify_research_cadence.py`), so it frees nothing that outlives the run. A double free from such a case would also have ended the 50-year run. |
| `piece_projects`, `piece_diplomacy` | No evidence of one | The A3 re-verify with the heap fence (`research/Sitting 2026-11-27.md`) found no write outside each piece's own country and owned objects in 31 days. A rarer path cannot be ruled out statically; it is the leading place for a race. |
| `save_split` | No | The private writer, file and blob are cloned; the blob starts empty and its storage is its own. The file's name string is shared read-only. Section objects are game-state members, alive after the gamestate writer returns. The 62 parallel sections were clean under the save watch. |
| `combat_no_copy` | No | The patch at `0x2edbe8` passes the table entry's own `SCombatParticipants` as the `const&` that `CShip::MicroUpdateParallel` (`0xdb38f0`) takes. The two levels read (`0xdb38f0`, then the weapon loop `0x727c60`, which passes it on to `0xbb1590`) only read it and pass it on; none stores through it. A `const&` is written through only with a cast, and the engine's copy was there only to be passed this way. |
| `alloc_cache` | No | A block is kept only when the allocator's own size routine says it still holds its recorded capacity. C-107 also showed it never keeps the small blocks of the faulting path. |
| `mimalloc_heap` itself | No | The six code sites that read the C runtime's heap handle are the five hooked routines and the handle's own initialisation (`0x22169c8`). The other direct `HeapAlloc`/`HeapFree` callers (`0x1e62ac0`, `0x1e62da0`, `0x221efb0`) allocate and free their own blocks on the process heap. `_expand` is not linked. |
| `path_day_cache`, `path_keep_days`, `cursor_eta_throttle`, `route_line_throttle` | No | A kept path is waypoints that own no memory (a position and two dwords each). A hit writes them back with the engine's own append into the caller's fresh path. |
| `tooltip_cache` | No | It restores strings through the engine's own assign, and 16 bytes of state, into the tooltip the engine hands it. It never writes an object it kept. |
| `define_tuning` | No | Compare-and-swap on image globals only. |
| `fleet_power_cache`, `fleet_upgrade_cache`, `cursor_path_cache`, `ai_weight_cache`, `rule_cache`, `opinion_cache`, `scripted_trigger_cache`, `ai_threat_day_cache`, `mega_afford_cache`, `fleet_intel_cache`, `logistics_class_cache` | No | They keep answers (numbers, booleans) keyed by address or id, and write only the engine's own out value. |
| `fleet_reinforce_throttle`, `galaxy_offscreen_skip`, `render_cap`, `tick_batch`, `frame_day_batch` | No | They skip or space out a pass. The engine already lets ticks run between GUI passes; batching more of them adds no pointer of its own. |

## What was added: where the block was freed

`src/heap_swap.cpp`, on whenever `mimalloc_heap` is (`heap_swap_trace_frees`, called by `SMT_Initialize` beside
`heap_swap_watch`).

- Each thread remembers its last 1,024 frees of mimalloc blocks, realloc's moves included. For each, it keeps the block
  and the first return address on the stack that lies in the game's code: the engine routine that freed it. The `free`
  stub and, with `alloc_cache`, this DLL's own frames sit between.
- The free and realloc hooks are entered through two-instruction thunks that pass the engine's return-address slot on.
  The recording is out of line, so the free path keeps a short prologue.
- When mimalloc reports a corrupted block, a second line follows it in `stellaris_mt_crash.log`:
  `mimalloc: the block at 0x… was freed from 0x… (game+0x…); it holds b8 0b 00 00 …`. It names the engine routine that
  freed the block and gives the block's first 32 bytes, which hold what the writer left there.
- Cost, in the C-107 scratch loop (eight threads, sizes 8 B to 4 KB, a 4,096-block window, best of five, with the Star's
  game running on the same machine): 115 to 120 ns per malloc and free pair without the recording, 125 ns with it.
  The game's allocation rate is not measured. mimalloc's measured 4.4 % gain suggests 130,000 to 200,000 frees a game
  day, which would make this about 1 ms a day, under 1 % of main-thread time. The Star's next run measures it.

**Proof** (`tests/heap_swap_test.cpp`). The I11-pattern write case frees its blocks from a named routine. The report
must name that routine's return address and the bytes `b8 0b 00 00 2f 00 00 00 a0 0f 00 00`, the log must have the
line, and a block that realloc moves must be remembered as freed by the routine that grew it. Two mutations were each
seen to fail: with recording off, `FAIL: a thread remembers the engine routine that freed the written block`; with the
line dropped, `FAIL: the report names where the written block was freed and what was written`.

## For the Star

- **The next corruption report names the freeing routine.** With the written bytes and the heap dump, that is usually
  enough to name the writer. Send both lines to a worker.
- **Where to look first if it comes back:** the parallel pieces (`piece_projects`, `piece_diplomacy`) and the research
  split, the only default-on code that runs engine code on extra threads. A race is what best fits a crash that did not
  recur on the same save.
- **Speed.** The checked free lists cost about 30 ns per allocation pair (C-107) and the free sites about 6 to 10 more.
  Both exist to catch this writer. Once it is named and fixed, both can go together.
