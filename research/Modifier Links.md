# The stale stamp's writer, and its root fix (I12, the modded load crash)

The second agent, 2026-11-29. Static work, our own dumps and the reviewer's logs only: no game was launched. The evidence is the
The reviewer's six boots of `build-merged` `c2b851c3…` (the earlier shield) with the 61 mods, 5 of which passed, and boot 6's crash
and minidump (`research/private/4_6_0_6b23d65a/shield_boots_2026-11-29/`).

## What the shield logged

Every trip in the six boots is the same key: `instruction game+0x1dc5c8`, a 32-bit write at `+0x280` of a freed
1,968-byte block, `value 0x1e870`, allocated at `game+0x21da18f <- game+0x4a0797`, freed at
`game+0x8615a6 <- game+0x16b207` on the writing thread, 256 to 511 times per boot. Boot 6 still crashed the old way
(`stellaris.exe+0x3da46b`, a vtable read as `0x7ff60001e873`).

## The writer: Init Game's modifier link pass

`0x1dc5c8` is `mov dword ptr [rax + 0x1a8], edx` in `0x1db8e0`, which "Init Game" (`0x1d9360`, a virtual) calls once,
at `0x1d9917`. Its return address, `game+0x1d991c`, is in every trip's stack. The loop around it (`variable_values.cpp`):

```
1dc24a  mov  r13, [rip+0x3341190]      ; the link registry {vtable, data, capacity, count}
1dc25a  mov  r14, [r13+8]              ; data
1dc25e  movsxd rax, dword [r13+0x14]   ; count
1dc280  mov  rsi, [r14]                ; a link
1dc283  cmp  qword [rsi], 0            ; no target: skip
1dc28d  lea  rdi, [rsi+0x48]           ; the modifier's name
1dc29e  call 0x3d3ef0                  ; name -> key, then a scan of the modifier table (0xb0 a row)
1dc5b3  mov  edx, [row+0x94]           ; the modifier's index
1dc5b9  cmp  edx, 0x7fffffff           ; not found: "Invalid modifier %s at %s"
1dc5c5  mov  rax, [rsi]                ; the target
1dc5c8  mov  [rax+0x1a8], edx          ; the stamp
1dc325  call 0x3e5fb0                  ; after the loop: free every link, count = 0
```

So the stamp is not a running count: it is a modifier's index. With the 61 mods the game has about 125,000 modifiers,
which is why every value seen is `0x1e848` (125,000) plus a little.

The links come from one routine, `0x3e2880`, the parser of a script value's keys. For `modifier = <name>` it looks
the name up; when the modifier is not defined yet it stores `0x7fffffff` at `this+0x1a8`, creates the registry on its
first use (`0x3341190`, its only other user) and appends a 0x68-byte link `{target: this, location, name}` at the index
the count holds. Init Game resolves them all at once, later.

## Why the target is dead

The script value is a 0x3c8-byte class (vtable `0x2527cb8`, constructors `0x2d8520` and `0x3e1070`, deleting
destructor `0x3e1140`, destructor `0x3e1180`, 167 direct callers). Owners embed it; the guarded one is a 0x7b0-byte
database object with the value at `+0xd8` (so `+0xd8 + 0x1a8 = +0x280`, the offset every guard saw). Its database is
cleared by `0x16b1e6`, which calls each element's deleting destructor (`0x861580`: `~X` at `0x8615c0`, which destroys
the value at `+0xd8` through `0x3e1180`, then frees 0x7b0 bytes at `0x8615a6`). Nothing removes the value's link from
the registry, so the link outlives its value and the pass stores into freed memory. Vanilla has the same bug; its heap
mostly leaves the memory unused until then (the earlier model: still 19 of 20 hits). With mods that replace definitions,
there are hundreds of such links.

## The reviewer's three questions

1. **Is our free hook in the writer's chain?** No. The trip's `stack` is a scan of every code-looking word from the
   stack pointer up, not an unwind, so it lists stale return addresses left in frames. `smt+0x38337` is the return from
   `quarantine_free` inside `release_block`, and `smt+0x3c26b` follows a call to `0x4a480` in a loop. Neither can call
   into the game. The true chain is `Init Game 0x1d9360 -> 0x1db8e0 -> 0x1dc5c8`. The order of free and stamp is the
   engine's own.
2. **What object, what count, why after the free?** A 0x7b0-byte database definition (allocated at `0x4a0797`) holding
   a script value at `+0xd8`. The store writes the value's modifier index. It comes after the free because the value's
   deferred link was never unregistered when its definition was cleared.
3. **What does the remaining crash hit?** Boot 6's dump has the stamp `0x7ff60001e873` at `…ba80` and `…e280`,
   `0x2800` apart (`≡ 0x280 mod 0x800`), in a page mimalloc had since given to 640-byte objects. It is the same pass,
   through an owner outside 1,793 to 2,048 bytes, which the shield never paged. The earlier crashes at page offsets `0x480`
   and `0x680` fit other owner sizes the same way. A size-class shield could never cover every owner, because 167
   routines destroy these values.

## The fix (`src/modifier_links.*`, part of `mimalloc_heap`)

The engine already skips a link without a target (`1dc283`). So each link whose value has died gets its target cleared
before the loop:

- **The destructor `0x3e1180` is hooked.** While the registry holds links, each destroyed value's address is recorded
  with the registry's count at that moment (the latest death per address wins), in a table of the DLL's own pages under
  one SRW lock. The table grows as needed. A death the table cannot keep is reported.
- **A mid-routine run replaces `1dc24a`**, the registry's load just before the loop (7 bytes, no branch lands inside
  it). It loads the registry into `r13` as the instruction did. Then it clears the target of every link at index `i`
  whose target died with a count above `i`, forgets the deaths, and writes one line,
  `stellaris_mt_modifier_links.jsonl` beside the DLL (`links`, `skipped`, `destroyed`, `lost`).
- **Exactness.** The registry only appends, so a link made before its value's death has an index below the count read
  at the death. A new value at the same address makes its links later, at higher indices, and they stay and resolve.
- **Every heap-hook rule applies.** The routines are hash-checked with the heap routines (a mismatch refuses the whole
  DLL), the hook stays on through the multiplayer latch like the earlier lock, and `tools/heap_swap.py` proves the shape
  from the instructions: the pass is the one routine that formats "Invalid modifier %s at %s" *and* stores through a
  link, the registry has exactly two users, the registration appends at the count, the constructors store one vtable
  with `0x7fffffff`, its first slot's first call is the destructor, and the run is whole. `tools/hook_overlaps.py` maps
  the new detour and the run.
- **Cost.** Only while the registry holds links (during the load): one lock and one table lookup per value destroyed.
  After Init Game the registry is empty, and the hook is one load and one compare. The pass's extra work is one lookup
  per link, once.
- **The 2 KiB shield is gone.** It covered one owner type out of many and cost about 2.4 µs per allocation and free of
  that class. `freed_block_guard` remains the diagnostic (off in a fresh install) and still pages that class.

Two options from the item were set aside. Patching the store to skip a freed object fails because the store cannot
tell a freed object from a live one. A deferred free on the `0x8615a6` path would cover the one owner type the shield
saw, and boot 6 shows there are others.

## Limits

- A value destroyed without `0x3e1180` would not be seen. None is known: the vtable is stored only by the two
  constructors and the destructor, and the deleting destructor calls it first.
- A value destroyed on another thread while the pass's loop runs is not seen. Init Game runs after loading, so none is
  expected.
- After a pass, a death before the engine's clear is kept with the old count, and dropped at the first death with a
  smaller count. If the registry filled up again and Init Game ran a second time with no death in between, that death
  could clear one link too many. The worst case is a modifier left unresolved, as a missing modifier is in vanilla.
  That needs script values parsed again between two Init Game runs; none is known.

## Proof

- `tests/modifier_links_test.cpp` (in `tools/test.ps1`, group `mimalloc_heap`), through the production heap hooks, the
  destructor entry and the run's handler, on the engine's layout. Without the fix, every replay's pass changes live
  896-byte objects (up to 32 in a replay), which is the crash. With it, none does, every link of a destroyed value is
  skipped, and every live value gets its own index. Also checked: address reuse, two links on one value, no registry,
  the window after a pass, eight threads destroying 24,000 values at once (the table grows), and the evidence line.
- 6 of 6 mutations caught (scratch copies of `src/`): no death recorded, the boundary `<=`, the run not loading the
  register, the table never growing, no reset after a pass, and the death keeping count 0.
- Suites 87 of 87 on `build-balthazar` and `build-merged`. One full run on `build-balthazar` stopped at the path cache
  test (timing under load); it passed 3 of 3 alone and in the rerun. It is in BACKLOG I15.

## For the reviewer

Boot `build-merged` with the 61 mods 6 times (`mimalloc_heap = on`, `freed_block_guard = off`, the release INI) and
send each boot's `stellaris_mt_modifier_links.jsonl` and any crash log or dump. Expected: `skipped` in the hundreds
with the mods, `lost: false`, and no crash. A boot that still crashes with this stamp's shape should be booted once with
`freed_block_guard = on`, and its `after_free` trips will name the path. Then run the 10-year step P from 2352 on
vanilla for the speed, with the shield's cost gone.
