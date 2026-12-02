# Map end guard: the new-game crash in the engine's id sets

2026-12-01. Builds 4.6.1 (`9b78ebc2`) and 4.6.0 (`6b23d65a`). Static analysis of both executables and of one crash
dump. The game was not started for this note.

## Result

- **The crash.** A new 63-mod game with every feature on, the mimalloc heap included, faulted about 2 s after the
  first unpause: an access violation reading `0x4a508060000`, exactly a 64 KiB boundary, on a worker thread, at
  `stellaris.exe+0x3436f4`. A second identical start did not crash.
- **What the engine was doing.** Walking one of its small hash sets of 4-byte ids. Its iteration skips empty slots with
  no bound and stops only on reaching the set's end slot, which holds the end marker `0xff`. That set's end marker was
  0, so the walk went 256 KB past the set through zeroed memory into an unmapped page.
- **The marker is the engine's own.** The set's grow routine allocates the end slot and writes `0xff` into it, inside
  the set's own block. No allocator slack is involved, so no change to how blocks are allocated or padded can supply
  it. Something wrote over it.
- **Built: second word, bit 30, `map_end_guard`** (on by default, exact). Before the engine task that walks these sets
  runs an item, a set whose marker is 0 gets back the `0xff` its grow wrote. Each repair is logged in
  `stellaris_mt.log`, as evidence of the write that cleared it.

## The sets

A Robin Hood hash table of 8-byte slots [E, the grow and insert routines, 4.6.1 `0x2d2450` and `0x2d25d0`; 4.6.0
`0x2d1ca0` and `0x2d1e20`]:

- byte 0 of a slot is the probe distance plus one; 0 means empty;
- bytes 4 to 7 hold the id; the hash is FNV-1a over its four bytes;
- a set's record holds the slots at `+0x8`, the count at `+0x10`, the mask at `+0x14`, the maximum probe length at
  `+0x18` (a byte) and its allocator at `+0x20`;
- the grow allocates `capacity + probe + 1` slots, zeroes byte 0 of the first `capacity + probe`, and writes `0xff` to
  the last one (`0x2d251c`, `mov byte ptr [rcx], 0xff`);
- an empty set points at one shared static array in the executable's `.data`, whose end slot is set to `0xff` at run
  time.

Every iteration of these sets computes the end as `slots + (mask + 1 + probe) * 8` and skips empty slots as
`add r, 8 ; cmp byte ptr [r], 0 ; je` with no comparison against the end. It is correct only while the end marker is
non-zero.

## The routine that crashed

**The merge task** [E]: 4.6.1 `0x343600`, 4.6.0 `0x342e60`, 778 bytes each (one primary unwind entry and four chained
ones).

- **How it runs.** It is a task object's `Execute(this, index)`, called from the engine's task system on worker
  threads. Each item handles one record index.
- **First, the merge.** The head object is `[[this + 0x30] + 0x40]`. The item walks the chain of objects from
  `[head + 0x580]`, each at its record `object + index * 40`. Every id of each object's set goes into the head's set
  through the insert routine, then the object's set is cleared.
- **Then the head.** It walks the head's set, looks each id up in the task's object table, appends the objects found
  to this index's output array (`this + (index + 2) * 64`), and clears the head's set.
- **Its loops.** It holds four unbounded skip loops (`0x343664`, `0x3436f4`, `0x343764`, `0x343897` on 4.6.1).
- **No sharing between items.** Every write of an item lands on its own index's records, so items never share a set.

**The dump** [E] (`stellaris_mt_crash.dmp`, 34 MB, the project's own minidump):

| Record (index) | Slots | Count | Mask, probe | End slot |
|---|---|---|---|---|
| 1 | `0x4a508020260` | 0 | 7, 5 | `ff 00 00 00 00 00 00 00`: intact |
| 20, the one walked | `0x4a5080200a0` | 1 | 7, 5 | `00 00 00 00 00 00 00 00`: **cleared** |
| others | the shared empty set | 0 | 0, 0 | intact |

- Sets of this size are 0x70-byte blocks packed back to back by the allocator. Record 20's end slot, the last 8 bytes
  of its block, is zero; its one live id sits in slot 6.
- The registers agree: the end was `rsi = 0x4a508020108`, the walk was at `rbx = 0x4a508060000`.

## Why the marker was 0

Not settled by one dump. The candidates:

1. **A late write into a freed block.**
   - mimalloc hands a freed block back at once, so an engine write into memory it already freed lands on whatever
     took the block next. Here that was a set's last 8 bytes.
   - The system heap hands blocks back much later, and the same write usually hits nothing that matters. That
     matches "mimalloc only, intermittent".
   - The project met this class before: the modifier link fix in `heap_swap.hpp`.
2. **The clearing loop with a count larger than the set's live ids.**
   - The loop zeroes byte 0 of live slots until the count reaches 0, with no bound. A count one too high reaches
     the end slot, which is non-zero, zeroes it and stops.
   - That would need the count and the slots to disagree, which only a concurrent writer to the same set could
     cause. The merge task's own items never share a set.

Either way, restoring the marker is exact: the marker's only valid value is the `0xff` the grow wrote. The log line on
each repair, and the `freed_block_guard` diagnostic (it watches every freed mimalloc block) in a run that hits it, will
say which.

## The guard

- **Where.** A detour at the merge task's entry (4.6.1 `0x343600`, 4.6.0 `0x342e60`), on the worker running the item.
- **What it does.** For each set the item will walk (each chained object's record at the index, then the head's): when
  the byte at `slots + (mask + 1 + probe) * 8` is 0, it writes `0xff`. Nothing else is written.
- **What it leaves alone.** A set whose slots lie in the executable (the shared empty set), and a record with a
  negative mask. It walks a chain of at most 2^20 objects.
- **Why it cannot race.** The engine writes the same records without a lock in the same routine, one item per index.
- **Cost.** A few loads per object of one chain per task item.
- **Its log line:** `map_end_guard: restored N id set end marker(s) before the merge task, item I (T so far); a write
  had cleared them`. The first 16 repairs are logged; after that they are only counted.

**Proof.**

- **`tools/map_end_guard.py`**, run on each build:
  - finds the merge task as the one routine matching its instructions: the head and chain loads, the record index,
    the slots, mask and probe offsets, the end formula for the chain's sets and the head's, the four unbounded skip
    loops, and its one insert;
  - follows the insert to its grow, and proves the `capacity + probe + 1` allocation and the `0xff` write to the last
    slot;
  - writes or checks the manifest section `map_end_guard`, and writes the private fixture.
- **`tests/map_end_guard_test.cpp`** runs the engine's own 778 bytes:
  - **healthy sets:** a head and a chain of two objects; every live id is merged once in slot order, and every set is
    cleared;
  - **unguarded:** one set with its end marker 0, followed by 192 KB of zeroed memory and then an unmapped page, as in
    the crash. A child process runs the engine's task on it directly and must die with an access violation. It is
    started without a window, and its error dialog is suppressed;
  - **guarded:** the same set through the production detour. Exactly the live ids are merged, one marker is restored,
    and the set is cleared with its marker kept;
  - **left alone:** an intact set, a set in the executable's range and a negative mask are not written; on a repair,
    only the marker byte changes.

## The same loop elsewhere

The scan of 4.6.1 for `add r, 8 ; cmp byte ptr [r], 0 ; je` back to the `add` finds 10 loops in 4 routines [E]:

| Routine | Loops | What it walks | Guarded |
|---|---|---|---|
| `0x343600` (the merge task) | 4 | the sets above, on worker threads, without a lock | yes |
| `0x2d2070` | 2 | a set of the same kind at `+0x130` of another object, under a spin lock taken just before (`pause` loop, then state 2) | no |
| `0x347be0` | 2 | the same `+0x130` set, under a lock taken with `lock xadd` just before | no |
| `0x7af110` | 2 | a set of the same kind | no |

The other three walk the same kind of set and would fail the same way if a marker were cleared. They are not hooked: no
crash has been seen in them, and the two that run under a lock are not the parallel case. The guard's repair is one
function (`restore_map_end`), so another call site is a hook and a manifest entry, not new logic. The scan is
`tools/map_end_guard.py`'s rule set; a crash or a repair line elsewhere names the next site.

## Not done

- The writer that clears the marker is not identified. A sitting that logs a repair, run with `freed_block_guard` on,
  would name it.
- The fix is not tested in the game; the crash was intermittent, so one clean run proves nothing either way.
