# Modded benchmark, 2026-11-30: 61 mods, multithreading against vanilla

The final check of the project: the release build, with every feature on and started the player's way (the three
files beside `stellaris.exe`, nothing injected), against plain Stellaris in a heavily modded game.

## Setup

- **Build:** `build-merged`, with `winmm.dll` `8429e940…`, `stellaris_mt.dll` `8543b87d…` and `stellaris_mt.ini`
  `b45c79e6…` (release defaults, every feature on).
- **Game:** Stellaris 4.6.0 (`stellaris.exe` `6b23d65a…`).
- **Mods: 61**, from the owner's large playset (82 entries).
  - 19 of the entries are unsubscribed, so they aren't installed.
  - 2 crash vanilla Stellaris at boot, so they were disabled after a bisect: Planetary Diversity - Ascension Worlds
    and WP's Planetary Features Expanded.
  - The rest includes Gigastructural Engineering, Planetary Diversity, UI Overhaul Dynamic, Real Space, Ancient Cache
    of Technologies and A Lot of Traditions.
- **The save:** a new game (United Nations of Earth preset, Small galaxy, 10 AI empires, Admiral, observe mode),
  aged in vanilla to 2260.02.03. The game state is 95 MB.
- **The runs:** both from that save, 5,475 days (2260 to 2275), at the fastest speed, through the sitting kit's
  player-install step and its vanilla step.

## Result

| | Multithreaded | Vanilla |
|---|---|---|
| Crashes | none | none |
| Wall time for 15 years | 7,973 s | 8,370 s |
| Main-thread CPU per day | 1.429 s | 1.494 s |
| Process CPU per day | 2.18 s | 2.48 s |

**Overall 1.05x faster**, and the gap grows as the galaxy fills:

| Years | Vanilla | Multithreaded | Speed-up |
|---|---|---|---|
| 2260 to 2263 | 1,600 s | 1,621 s | 0.99x |
| 2263 to 2266 | 1,606 s | 1,533 s | 1.05x |
| 2266 to 2269 | 1,661 s | 1,590 s | 1.05x |
| 2269 to 2272 | 1,708 s | 1,590 s | 1.07x |
| 2272 to 2275 | 1,795 s | 1,640 s | 1.09x |

For comparison, the same build on a vanilla save (VF's Buildings only, 2352 to 2362) runs 1.22x to 1.35x faster.
With this mod list, a game day costs about ten times as much, and most of that time goes to work the engine runs
single-threaded (scripted effects and triggers from the mods), which the current features don't spread across
threads.

## AI economy, on the same dates

Totals over every AI empire:

| | Start 2260 | Multithreaded 2268 | Vanilla 2268 | Multithreaded 2275 | Vanilla 2275 |
|---|---|---|---|---|---|
| Empires | 11 | 12 | 12 | 12 | 13 |
| Energy stockpile | 468,736 | 438,306 | 541,459 | 488,708 | 489,688 |
| Minerals stockpile | 392,707 | 533,670 | 535,331 | 617,128 | 624,342 |
| Food stockpile | 426,004 | 528,167 | 554,136 | 623,105 | 664,250 |
| Consumer goods stockpile | 386,162 | 500,718 | 474,973 | 605,099 | 555,412 |
| Alloys stockpile | 302,807 | 433,489 | 380,696 | 554,288 | 480,017 |
| Empires in energy deficit | 3 | 4 | 3 | 4 | 5 |
| VF's Buildings buildings | 649 | 961 | 861 | 1,017 | 997 |

**No effect on the AI economy.** The two runs differ in both directions, by about as much as two vanilla runs
differed from each other in the 2352 test. Every AI empire stays well in surplus in both.

## The modded load crash, found and fixed on the way

The first multithreaded boots of this game crashed while loading, in 3 of 5 boots (later 4 of 6). The cause is in
the engine:
- Init Game's modifier link pass stores each modifier's index into script values that registered a link to a
  modifier not yet defined.
- It never drops a link when its value is destroyed, so it writes into freed memory.
- On the Win32 heap that went unnoticed. The faster allocator reuses freed blocks at once, so the write landed in
  live objects.

The fix hooks the value's destructor and clears dead links before the pass runs (`src/modifier_links.*`).
Afterwards: 6 of 6 boots passed, both 15-year runs passed, and every boot cleared about 316 dead links. Notes:
`research/Trigger Node Writer.md` and the related notes.

## Deployed

The build above is in the owner's game folder: `D:\SteamLibrary\steamapps\common\Stellaris`. Nothing was there
before.
- **Checks:** hashes match the build, and a start to the main menu reports `status 0 (ok)` with every feature
  active.
- **Rollback:** close the game and delete `winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini` and any
  `stellaris_mt*.log` or `.jsonl` from that folder.
- **Restored:** the owner's mod list (VF's Buildings only) and `settings.txt`, checked by hash.
