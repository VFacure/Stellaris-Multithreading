# The multithreading crash while a heavily modded game loads

The first agent. With the owner's 61-mod playset, the player install (`build-merged`, `stellaris_mt.dll` `e299d5b5`,
every release feature on) crashed while the game loaded the mods, before the main menu, in three boots of five (the
The reviewer's runs, 09:44, 10:39 and 10:44). The same 61 mods without the extension booted eight times of eight. Nothing in this note
ran in the game: the reviewer ran it, and its runs and dumps are the evidence.

**Result.** The engine builds its shared scripted trigger instances on several threads while it loads, through a global
cache that no lock guards. A new instance goes into the cache before it is read in, and shared uses are counted with a
plain increment. That is a real race in the engine's own code, and `mimalloc_heap` now serves those two routines under
one lock. **But the three crashes share a sign it does not explain:** each bad children pointer keeps the high half of
a real heap pointer, and its low 32 bits hold a small, nearly fixed number (`0x0001e87a` twice, `0x0001e920` once).
Something writes a 32-bit value into `+0x80` of a live trigger node: a stale or type-confused write, the kind I13's
unnamed writer makes. That writer is not found. The crash evidence now writes its own minidump
(the game froze after the first crash, with the dbghelp dump half written), and keeps every thread's stack.

## The two crashes

Both are in `stellaris.exe` `0x3dcc80`, slot 25 of the engine's composite trigger (vtable `0x26c51a0`, 0xc8 bytes): the
recursive "is this trigger safe to evaluate on a worker thread" walk (`trigger.cpp`, "Unsynchronized trigger usage!").
It loads the trigger's children list at `+0x80`, with its count at `+0x8c`, and calls slot 25 of each child.

| | 09:44 (first) | 10:39 (second) |
| --- | --- | --- |
| Fault | `+0x3dcd03`, reading child 0 of the list: `0x100000001` | `+0x3dcd00`, reading the list itself: `0x5000001e87a` |
| The node | a composite whose 2-entry list block holds `{1, 1}`: a freed 16-byte block, reused | a live composite of class `0x27513a8` (constructor `0x1aef480`, base fields sane), whose `+0x80` holds `{0x5000001e87a, capacity 1, size 1}`: a misaligned pointer |
| Dump | unusable: the stream directory was never written, and the game froze | complete (28.9 MB, every thread) |
| Reached from | not known (no stack) | the end-of-load check `0x650c60` → `0x3da420` (each registered definition, slot 12) → `0x3dde60` (flag `+0xd0`) → the walk |

A third boot (10:44) crashed at `+0x3dcd03` reading `0x0`. Its list pointer is `0x3bb0001e87a` with 2 entries, and the
dump holds zeros there. The node it walked sits at `0x3bb5682fa00` (the second crash's at `0x500e298fa00`), outside
the dump.

**The low half of the pointer was written.** Each boot's mimalloc arena has its own high bits (`0x3ff…`, `0x500…`,
`0x3bb…`), and each bad pointer keeps them. Its low 32 bits are always about `0x1e87a`, and misaligned twice. A freed
and reused block would leave a random value; a whole bad pointer would not keep the arena's high half. So a 32-bit
store of an id-like number (125,050 and 125,216: a token, line or table index, the same in two boots) landed on the
low half of a live node's children pointer, at `+0x80`. In the second crash the next word, `{capacity 1, size 1}`,
looks written too. No stack at the crash holds the writer, because it ran earlier.

## The engine's race on shared scripted trigger instances

A scripted trigger call site (`CScriptedTrigger`, vtable `0x27514a0`) holds an instance of its template at `+0xd0`. The
builder, `0x1af29e0`, resolves the template by name. For a shared template, the instance comes from a global cache keyed
by (template, parameter text): globals `0x334cca0`, `0x334ccac` and `0x334ccb0`, lookup `0x1bab080` (it grows the table
in place), release `0x1b9a7d0`.

- **The cache's only users** are the lookup and the release, plus a static constructor and destructor that nothing calls.
  The release is called by the builder, the call site's read (`0x1af2550`) and its destructor (`0x1af2470`).
- **It publishes before it fills.** On a miss it allocates a composite, stores it in the cache entry (`0x1af2bfd`, entry
  `+0x20`) and in the call site, and only then reads the template into it (`0x1af2eb9`, `call [rax+0x28]`). A hit takes
  the entry's instance at once and counts the use with `inc qword [rsi+0x28]` (`0x1af2c33`), not an atomic.
- **None of the three calls a lock or wait import.**
- **It runs on several threads at once.** The builder prints "Scripted Trigger %s is invalid at %s" (`0x1af2a55`). The
  crashed boot and a later boot printed the same 150 such lines in different orders, interleaving districts, events,
  species classes and portraits.
- **The mods are why it bites.** Mod scripts name scripted triggers that do not exist (`pop`, `has_level`,
  `has_megacorp`…), and every such call site falls back to the same template, so many threads meet the same entries.

So a second call site can take an instance that is still being read in, and walk a children list that the first thread
is about to grow, freeing the old block. The Win32 heap leaves a freed block's contents in place for a while, so the
stale walk reads the old, still valid pointers. mimalloc hands the block out again at once, which is the first crash's
`{1, 1}`. A lost increment of the count has the same effect for a whole instance: the release frees it while call sites
still point at it.

`tools/heap_swap.py` checks all of the above on the executable (`instance_cache` in its report). The manifest records
both routines and the evidence under `mimalloc_heap`, and `tools/generate_build_adapters.py` refuses another shape.

## The fix

`src/instance_lock.cpp`, part of `mimalloc_heap`: the builder and the release run under one mutex (recursive for its
owner, because a template's read meets nested call sites on the same thread). An instance is visible only once it is
built, and the count is exact. A wait is bounded at 5 s. Past that bound the call goes on without the lock, as the
engine's own code would, is counted, and is reported once to `stellaris_mt_crash.log`, so a lock order the engine holds
elsewhere can slow a load but never hang it. The multiplayer latch leaves both hooks on, like the heap's own five.

It belongs to `mimalloc_heap`, not to a new bit: only mimalloc's at-once reuse turns this engine race into a crash, and
the feature's contract is to behave like the engine's own heap.

## The crash evidence

The first crash's dump has its header and a thread list but an all-zero directory, and the game then froze at 0 % CPU.
`MiniDumpWriteDump` (dbghelp, run inside the game) was writing it. **What froze is not known.** In
`tests/crash_dump_test.cpp`, dbghelp completed while another thread held the loader's and the process heap's locks. The
second crash's dbghelp dump completed.

`src/crash_dump.cpp` now writes the minidump itself, from reads of its own process's memory:

- no dbghelp, and no thread suspended, so a lock a running thread holds only delays it;
- nothing allocated by the writer (static buffers), and every wait finite;
- the directory and stream records first, so a copy taken while it is written still reads;
- streams: system, thread list, exception, modules (each with its file name and CodeView record) and memory. The memory
  is the faulting thread's stack from its stack pointer, every other thread's committed stack next to its limit (read
  from its TEB; those threads are listed without a context), the TEB and PEB, 64 KiB around each register and around a
  reported block, and the writable sections of the game and of this DLL.

## Proof

- `tests/instance_lock_test.cpp` runs a model of the builder (look up, publish, fill; a plain count) on mimalloc, with
  both threads stopped at the two points of the race. Called as the engine calls it, the second call site's walk reads
  the reused block (`0x100000001`): the race is real on mimalloc. Through the production hook entry, the second call
  site waits and walks the whole instance. A nested build on the same thread completes, and a wait past its bound goes on
  without the lock, counted and reported once.
  - **Mutations, each caught:** no lock taken; the lock let go before the routine runs; an unbounded wait.
- `tests/crash_dump_test.cpp`: a child holds the loader's and the process heap's locks on another thread and faults. It
  must die of its fault within seconds, and its dump must read as a minidump: the exception and its address, the context
  at the fault, a stack from the stack pointer holding a return address into the child, the other thread with its stack,
  and modules with their debug records. A heap report's dump must hold the reported block.
  - **Mutations, each caught:** no stack, no exception, no directory, no modules.
  - **A second reader:** the Python `minidump` package reads the new dump (threads, exception, modules, stack, PEB).
    That is the reader that could not open the first crash's dump.

## What is not found

**The writer of those 32-bit stores.** The lock serves the shared-instance cache, but the shared instances are 0xc0
bytes and the second crash's node is 0xd8, which mimalloc keeps in another size class. So the cache race cannot be the
direct writer of that node. It is still a real race and stays fixed, but **the modded load crash may well remain**.
What would catch the writer: put the trigger nodes the end-of-load check walks (classes `0x26c51a0` and `0x27513a8`)
on guarded pages, or watch their `+0x80` for a 32-bit store, and break the first time anything other than the
vector's own growth writes it. That is a diagnostic build for the reviewer's boots; it was not built.

## What the reviewer should run next

The crash is intermittent (2 of 4 boots), so one boot proves little: at that rate, 4 clean boots in a row happen by
chance about 6 % of the time.

1. `build-merged` (this fix), every feature on, the 61 mods: boot at least 6 times to the main menu. Three of five
   crashed before, so 6 clean boots would happen by chance well under 1 % of the time. A crash now leaves a complete
   dump with every thread's stack; send it to a worker.
2. If it still crashes, run the same boots with `mimalloc_heap` off. On the Win32 heap a stale store lands in a block
   that is not reused at once, which would explain why vanilla boots load. Then the guarded-page diagnostic above.
