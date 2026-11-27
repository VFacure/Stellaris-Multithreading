# Work ahead (A5) and the empire and economy panels (C9)

B-31 (Balthazar), 2026-11-26. Build `4_6_0_6b23d65a`. Static analysis only: Stellaris was not launched or injected
into. `tools/work_ahead_map.py` derives every address below from the instructions and checks it. Its report is
`research/private/4_6_0_6b23d65a/work_ahead_discovery.json`.

## Result

- **A5: nothing built.** No candidate passes both tests below. Every candidate reads state that day N+1 rewrites
  before it uses the result, and no engine computation can run beside the main thread's serial work without racing it.
  The reasons for each candidate are in *Candidates*.
- **C9 panels: nothing built.** The empire window's per-frame update is light, and the budget tab shows the budget that
  the economy tick already computed. The one heavy routine found, the empire view's sector list, rebuilds every entry
  each time it runs. It is not throttled, because I could not show that it runs every frame. The C1 profile settles that
  (see *Empire view*).

## The day, in order

The day driver is `0x2ecf40`, which loads `It is a new day: `. It is the only caller of `CGameState::DailyUpdate`
(site `0x2ed46c`) and of `CGameState::MonthlyUpdate` (site `0x2ed559`). Before DailyUpdate it makes about forty direct
calls of its own (`0x2ecde0`, `0x2effb0`, `0x2ee400`, `0x33b350`, `0x300080` and others). These calls were not mapped
one by one.

Inside DailyUpdate, the parallel-for launches and the A2 serial stretches come in this order:

| Site | What | Kind |
| --- | --- | --- |
| `0x2f8c52` | Peace offers `0x9e62a0` | serial |
| `0x2f8c86` | Wars `0x9e6a00`: war end and outcomes | serial |
| `0x2f8ed4` | Lambda 1, kernel `0x3a6820` | parallel-for |
| `0x2f9f3c`–`0x2fa4f6` | Lambdas 25 to 33 | parallel-for |
| `0x2fa6d9` | `CCountry::DailyUpdate` `0x7bdd90`, every country (A2 #1) | serial |
| `0x2fa848`–`0x2fac2e` | Lambdas 34, 35, 36, 41, 42 | parallel-for |
| `0x2faef0` | Lambda 44, task 102: the per-ship triggered modifiers | parallel-for |
| `0x2fb179`, `0x2fb1e8` | Lambdas 45, 46 | parallel-for |
| `0x2fb2c5` | Per-fleet daily `0xd76150` (A2 #2) | serial |
| `0x2fb5a9` | Lambda 47 | parallel-for |
| `0x2fb638` | Per-army daily `0x8ecc90` (A2 #7) | serial |
| `0x2fc133` | Galactic community `0x6cbec0` (A2 #3) | serial |

A parallel-for blocks the main thread until it joins. So the engine never runs one beside its own serial code. The
engine's parallel bodies are named for that contract: `DailyUpdateSelfDontReadOthers`, `OnlyChangeSelfPrivate`.

## The two tests

A result computed ahead for day N+1 can be used only when both hold:

1. **It can run beside the main thread.** Work ahead means engine code on the workers while the main thread runs
   serial code: the day's tail (galactic community, delayed events, debris, megastructures), then the driver's own calls
   before the next DailyUpdate. That serial code fires script effects, and it creates and destroys objects (see
   *What makes a stretch serial* in [Serial Targets](Serial%20Targets.md)). A worker that reads a fleet, a ship list or
   a country while the main thread destroys or grows it reads freed memory. The engine has no snapshot of the game
   state (C10 in [Event Pulses and AI Maths](Event%20Pulses%20and%20AI%20Maths.md)). The safety net
   ([Country Daily Split](Country%20Daily%20Split.md)) cannot help here: it abandons a candidate run that writes, and
   here the writer is the main thread, which cannot be abandoned.
2. **Its inputs are final when day N ends.** The first serial work of day N+1 is peace offers and wars (`0x2f8c52`,
   `0x2f8c86`). The country update (`0x2fa6d9`) comes before task 102 and before the fleet passes. A result that
   depends on war state, country flags, modifiers or fleet positions is rewritten after day N ends.

## Candidates

| Candidate | What it reads | What rewrites that before day N+1 uses it | Verdict |
| --- | --- | --- | --- |
| Fleet daily kernels 101, 103, 105, 108–112 ([Fleet Performance](Fleet%20Performance.md)) | The ship's or fleet's own state, position and orders; auras read nearby ships | Orders change between days (the player) and during the day (the AI). Movement changes positions. Wars at `0x2f8c86` change hostility | Fails test 2. Fails test 1 when run beside the tail |
| Task 102, the triggered ship modifiers (`0x2faef0`) | Scripted triggers, which can read any scope | The country update at `0x2fa6d9` runs earlier the same day and fires on_actions and edicts. Wars at `0x2f8c86` | Fails both. It is already staggered one ship in `TRIGGERED_MODIFIER_UPDATE_DELAY`, and define tuning doubles that delay |
| Pre-warming `path_day_cache` (2^44) | The fleet's context, both positions, hyperlanes, borders, wars, cosmic storms | Wars at `0x2f8c86`. The war and storm writers have no hook (B-29), which is why the game day is in the key. A moving fleet's start position changes every day | Fails test 2. A kept path cannot be shown valid on the next morning |
| Pre-warming `ai_threat_day_cache` (Feature2 44) | The fleets in the system, their power, hostility | Movement, combat, and wars at `0x2f8c86` | Fails test 2 |
| A2 stretches that read only settled state | — | None qualifies. Every A2 stretch is serial because it fires script, posts messages, draws random numbers, or creates and destroys objects | Their pure parts are A6's splits within the day (Caspar) |
| Lambda 1 (`0x2f8ed4`), the first parallel-for of the day | Not decoded. Kernel `0x3a6820` reaches its body only through the lambda | It runs after the wars and after the driver's own calls | Fails test 1 when run beside the tail. Its inputs were not traced |

### The wait between days

At speeds below the maximum, the main thread may wait between days. This was not checked here. If it does, engine code
on the workers during that wait would see settled state, except for the player's actions. This was not built, for two
reasons:

- **There is no wait under lag.** A day that overruns its slot starts the next day at once. So the gain exists only
  when the game already keeps up.
- **The safety proof is missing.** Every main-thread writer between days (player commands, GUI actions that change
  state) would have to join the early work first. Those writers were not mapped, and one missed writer is a crash.

### What would change the verdict

Hooks on the war list's writers and on the storm movers would give `path_day_cache` an epoch for each of them. The
cache could then keep a path across days for as long as no epoch moves. That would be a longer-lived cache, not work
ahead, and it needs those writers first (open since B-29).

Built in B-32 as `path_keep_days` (second word, bit 22): the search reads wars and access through three per-country
tables that only three engine rebuilders write, and storms through a field that two storm virtuals and the load fixup
write. Their entries are hooked; what has no writer is hashed at each request, and a computation that reads live
fleets keeps the day. See [Fleet Performance](Fleet%20Performance.md), B-32. It does not change A5's verdict: nothing is
computed ahead.

## C9: the empire and economy panels

All of these run inside `RenderFrame` on the simulation thread. `render_cap` limits that to 10 frames a second while
the game runs.

### The empire window (`government_view`)

- **Where it is.** Constructor `0x14946a0`, vtable `0x261a658`, 186 slots. Its vtable shares base slots 54 and 78–81
  with the fleet manager's (`0x25f3178`). The fleet manager's per-frame update, `CFleetManagerView::Update`
  (`0x125b660`, in the manifest), is its slot 55. So the empire window's per-frame update is its slot 55, `0x1495ac0`.
- **What runs per frame.** The update sets the heading from the player's empire (`0x1495c80`, 355 bytes, no loop). It
  shows the open tab, one of government, budget, demographics or advisor (`0x14963a0`; its largest callee is 456
  bytes). Then it forwards to two virtuals of the open tab. Nothing heavy runs per frame.
- **The budget tab.** `0x1491850` (incomes and expenses), `0x1491d00` (the income, expense and balance values) and
  `0x1492260` (their labels) loop only over resources. Their largest callee is 822 bytes. They show the country budget
  that the economy tick computed; they do not recompute it.
- **The government tab's text.** `0x1490230` (4,649 bytes: elections, heir, authority), `0x148ede0` and `0x148d950`
  build text keyed on `*_DESC` and `HEADER`, the tooltip form. They are reached only through the vtable. If they run as
  hovered tooltips, `tooltip_cache` (2^26) already serves them through `CTooltipManager::Update`.

No throttle was built: nothing here recomputes game data per frame.

### The empire view (`empire_view`)

- **Where it is.** Constructor `0x14ab760`, vtable `0x261c510`, 35 slots.
- **The sector list.** Slot 6, `0x14ac270`, removes every entry and builds each sector's entry again (`0x16e9d70`,
  3,037 bytes) with its value rows (`0x16eae50`, 2,164 bytes). It compares the player's sector count (`+0x19d4`) with
  its kept copy (`+0x69c`) only to keep a value; the rebuild runs either way.
- **Why it is not throttled.** I could not show that slot 6 runs every frame. This vtable shares no slot with the fleet
  manager's, so the update slot cannot be aligned. If the rebuild runs on events (a sector created or renamed), a time
  throttle would drop that refresh until the next event.
- **What settles it.** The C1 profile. If `0x14ac270` shows up with the sectors view open, the rebuild runs per frame,
  and the fix is to rebuild only when something the list shows has changed (the sector count, a name, the date).

The outliner was not located.
