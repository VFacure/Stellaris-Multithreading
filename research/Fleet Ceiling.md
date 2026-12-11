# Fleet ceiling

2026-12-01, builds 4.6.0 (`6b23d65a`) and 4.6.1 (`9b78ebc2`). The feature `fleet_ceiling` (second mask word, bit 27): no
country may start a new military ship once it uses a set naval capacity, 4,000 by default. Static analysis of both
executables (`tools/fleet_ceiling.py`) and a test on the engine's own bytes; the game was not run. **[E]** marks
evidence, **[I]** inference.

## Why

- **The cause.** A mod's AI difficulty option gives every AI empire +7,500 naval capacity and +100 alloys per
  metallurgist ("hard"). In one campaign, nine AIs held 14,000 to 22,500 naval capacity each.
- **The cost.** That fleet cost about 6 of the 14 seconds per game month.
- **Normal play stays below 4,000** [E], by the saves read:
  - AIs use 1,000 to 4,700, and dormant Fallen Empires about 2,000;
  - the Contingency reaches 3,600, and monsters up to 2,550.
- **What a ceiling keeps.** A ceiling of 4,000 leaves a hard AI about 200k to 450k fleet power, still 2 to 3 times a
  normal AI's.

## Where the engine starts a ship [E]

- **One command.** The player's shipyard (the interface routine that plays "queuing_ship") and the AI's build routines
  both create the command whose log line is "CAddBuildableToQueueCommand id %u adding %s" (vtable `0x25a2038` on
  4.6.0).
- **Its execute** (`0xbd4af0`; 4.6.1 `0xbd6430`) does four things:
  - looks up the country (`[cmd+0x28]` in the country registry);
  - moves the buildable (`[cmd+0x20]`) out of the command;
  - calls the queue add (`0x8992c0`), which pays the buildable's cost (`0x899df0`, the cost from the buildable's slot
    `+0x48`);
  - returns.
- **The command's destructor** (`0xbd4700`) deletes a buildable still in the command.
- **The buildable's type** is the token its slot `+0x80` returns. They are the engine's token ids, read by name from
  the token registration (the same on both builds):

| Type | Token | Ceiling |
|---|---|---|
| `buildable_ship` | `0x3e44` | military, unless its ship size uses no naval capacity |
| `buildable_federation_ship` | `0x3e45` | military |
| `buildable_ship_reinforcement` | `0x3e59` | military |
| `buildable_federation_ship_reinforcement` | `0x3e5a` | military |
| `buildable_galactic_community_ship` | `0x3f10` | military |
| `buildable_galactic_community_ship_reinforcement` | `0x3f11` | military |
| `buildable_colony_ship` | `0x3e46` | never |

Armies, buildings, starbase modules and upgrades, defence platforms and ship upgrades are other types and always pass.

## The country's naval capacity [E]

- **Where it lives.** Used naval capacity is an int64 in fixed point (100000 = 1) at `country+0x33e8` on both builds:
  the value the save stores as `used_naval_capacity`.
- **The proof.** The AI's over-capacity penalty (`0x819960`) loads it (`mov rdi, [rcx+0x33e8]`) and compares it with
  the maximum the max-capacity routine (`0x80d4c0`, "NAVY_SIZE_MAX") returns.

## Civilian ships [E]

- **The problem.** Science and construction ships are `buildable_ship` too.
- **Reaching the ship size.** The ship buildable's queue hook (`0xde8df0`) shows the path:
  - the design is slot `+0x18` of the object at `buildable+8`;
  - the growth stage index is at `+0x52c` of that object;
  - the stages are at design `+0x20` (count `+0x2c`, `0x110` bytes each);
  - a stage's ship size is at `+8`.
- **Reading its cost.** The design stat "SHIP_STAT_NAVAL_CAP" (`0xe876b0`) reads a ship size's base naval capacity
  usage at `+0x6a8`.
- **The rule.** A ship buildable whose ship size uses none passes. Anything the DLL cannot read is treated as civilian:
  the ceiling never blocks what it cannot classify.

## The decisions

- **Where:** the command's execute, hooked with MinHook.
  - When it refuses, it does not run the original. Nothing is queued and nothing is paid.
  - The command keeps the buildable and its destructor frees it.
  - The result is the "no item" id (`0xffffffff`), which the engine's registry lookups map to their fallback object.
- **Ships in a queue** when a country reaches the ceiling finish: they were paid for when queued, and cancelling them
  would need a refund the engine has no clean path for.
- **The player** gets the same refusal: the order does not appear in the queue and nothing is spent. The engine has no
  "cannot build" reason for naval capacity, and the build button is drawn from interface state the extension does not
  touch, so the player sees an order that does not appear. `stellaris_mt.log` names the country and its capacity.
- **Script-created ships** (crisis spawns, Fallen Empire awakenings, guardians, ACoT bases, `create_ship`) do not use a
  construction queue and are never blocked. An event chain that waits for its fleet always gets it.
- **Existing ships** are never deleted or disbanded. Below the ceiling nothing changes. Multiplayer sessions run the
  engine alone.
- **Logging:** one line per country when it is first stopped, per loaded game, at most 32. Every 30 game days, a line
  counts the orders stopped.

## The leak and its fix (2026-12-02)

**What the first test (2026-12-01) showed** [E]. In a 63-mod game with an AI bonus mod on, 2200 to 2275, the 13 regular empires used
51,597 naval capacity at 2275, against about 130,000 uncapped. But 11 of them sat above 4,000, up to 6,091. The log
named only one country ever stopped. The half-year autosaves show two causes:

- **Batches queued just below the ceiling.**
  - The engine's `used_naval_capacity` counts finished ships only.
  - Empire `16777221` went from 3,803 used with 22 warships queued, to 4,154 with 14 queued, to 4,429.
  - Empire `16777219` went from 3,829 with 15 queued, to 4,069, to 4,649.
  - Each order passed the check because the country was below 4,000 when it was given. Repeated losses and rebuilds
    ratcheted them up.
- **Reinforcements that never touch the command.**
  - Empire `16777223` sat above 4,000 for a whole half-year with nothing queued at either end. Yet 8 cruisers of one
    templated fleet were built on one day, and no stop was ever logged for it.
  - The fleet template's reinforcement (built by `0xf6fe20`) is queued through `0x898eb0`, not through the add-to-queue
    command.

**The fix.**
- **Where:** the hook moved from the command's execute to the queue add itself (`0x8992c0`; 4.6.1 `0x89a960`). The
  command, the AI and the templates all end there. Its arguments give the queue, the result id, the paying country (the
  same one the item records, `+0x24`) and the slot holding the buildable, which it always takes (`mov rax, [r14]; mov
  [r14], 0`).
- **What it counts:** used capacity plus the country's queued military capacity. Each item in the construction item
  registry (4.6.0 `0x3340ea0`, 4.6.1 `0x334cf38`; id at `+8`, buildable at `+0x18`, paying country at `+0x24`) whose
  buildable is a military type adds:
  - its ship size's usage, for a new ship;
  - one fixed-point unit, for a reinforcement or a federation ship, whose size the item does not carry in a known place.
- **A refusal** deletes the buildable the engine's way (slot 0 with flag 1, unless it is the engine's null object) and
  returns the "no item" id. Nothing is queued or paid.
- **What stays the same:** queued ships still finish, and existing ships stay. Script-created ships never use a queue
  and still pass.
- **Overshoot:** at most one order's ship.

## The test

`tests/fleet_ceiling_test.cpp` runs the engine's own execute bytes (from `tools/fleet_ceiling.py --fixture`, hash
checked) in a stand-in image behind the hook. The type functions are the engine's too, and the routines the execute
calls are stubs. On both builds:
- **Below 4,000:** every ship order goes through the engine's execute to the queue add.
- **At or above 4,000:** every military type is refused. The original never runs, the command keeps its buildable,
  and the result is "no item".
- **Always passing:** colony ships, civilian ships (size usage 0) and other buildables.
- **Untouched:** the country's capacity and its existing ships.
- **Off and edge cases:** 0 is off; multiplayer and unknown countries pass.
- **Logging:** one line per country, and the 30-day count.

## What to look for in a game

- In `stellaris_mt.log`, after load:
  - `fleet_ceiling day N: country <id> uses <n> naval capacity, at or above the ceiling of 4000; it starts no new
    military ship until it is below (its ships stay)`, once for each AI over the ceiling;
  - every 30 game days, `fleet_ceiling days A-B: <k> military ship orders stopped at 4000 naval capacity (...)`.
- **In a save,** no AI's `used_naval_capacity` should rise above about 4,000 plus one ship's capacity, except through
  event-created fleets or ships already queued.
