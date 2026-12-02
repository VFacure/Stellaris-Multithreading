# Exact Square Root

Feature `isqrt_exact` (second mask word, bit 33), on by default. Code: `src/isqrt_exact.cpp`; sites:
`tools/isqrt_sites.py`; test: `tests/isqrt_exact_test.cpp`.

## What the engine does

The engine computes floor(√n) inline, as Newton's method from n/2 with a 64-bit `idiv` per step:

```
    cmp N, 1 ; jle SKIP
    mov rax, N ; cqo ; sub rax, rdx ; sar rax, 1 ; mov X, rax        X = n / 2
LOOP:
    mov rax, N ; mov P, X ; cqo  (in the site's own order)
    idiv X ; add rax, X ; cqo ; sub rax, rdx ; sar rax, 1 ; mov X, rax ; cmp rax, P
    jl LOOP
EXIT:
```

A 64-bit divide costs tens of cycles, and from n/2 the loop needs about log2(n)/2 steps before it converges. Profiling
a late-game save with 61 mods put these loops at about 110 M cycles a game day across threads, 47 M on the main
thread, 97 M of the 110 M in per-ship movement (4.6.1 `0xdb9140`).

## The thunk, and why it is exact

For n ≥ 2, Newton's steps from n/2 decrease until the first step that does not, and that last step always starts
from s = floor(√n). So each site's first 6 bytes at `LOOP` become `jmp thunk ; nop`, and the thunk:

1. computes s with `cvtsi2sd` and `sqrtsd`, then corrects it exactly in integers (down while s² > n, up while
   (s + 1)² ≤ n, capped at 3,037,000,499, the largest root an int64 has);
2. puts s in the loop's iterate register X;
3. runs the loop body's own bytes once, copied from the game after the routine's hash check;
4. jumps to `EXIT`.

Every general register and every flag therefore ends as the loop leaves them. Before the replay the thunk uses only
rax and rdx, which the body writes anyway, and the low half of xmm0, which it puts back with `pinsrq` (SSE4.1; without
SSE4.1 the feature stays off). It touches no memory and does not move the stack pointer. n ≤ 1 never reaches the loop,
because the engine's own guard skips it.

`tools/isqrt_sites.py` finds every loop by this exact shape. It proves the guard, the start value, the body and its
registers for each site, and that no branch of the routine lands inside the 6 bytes the jump covers. The DLL checks
each routine's SHA-256 and that each body ends in `jl LOOP` before it writes anything. The jumps are undone with every
other change when a multiplayer session starts.

## Tests

`tests/isqrt_exact_test.cpp` loads every routine holding a site at its own address in a fake image, then:

- runs each of the 62 loops for real against its thunk on 443 values each (small n, perfect squares ± 1 up to
  3,037,000,499², 2^31, 2^32, 2^62, 2^63 − 1 and random values of every magnitude), comparing all general registers and
  the six arithmetic flags: 27,466 runs per build, all equal;
- checks the thunk's root against an exact integer root for every n from 2 to 2^24 − 1, and on 10^8 random 64-bit
  values;
- refuses a routine with one byte changed, and a site whose body does not end in `jl LOOP`.

Both suites pass on 4.6.1 and 4.6.0 with it.

## Measured

Microbenchmark on an i7-7700 (3.6 GHz base): 2,000,000 roots of random n below 2^40 (ship distances squared), entered
through the same register-loading harness for both (three runs each):

| | 4.6.1 | 4.6.0 |
|---|---|---|
| engine loop | 274 to 277 ns | 273 to 275 ns |
| thunk | 24 to 27 ns | 25 to 28 ns |

That is about 250 ns, roughly 900 to 1,000 cycles, saved per root; the thunk is about 11 times faster, harness included.
Applied to the profile above, that would remove most of the 110 M cycles a day. That figure is a projection from the
profile and has not yet been measured in a game.

## The sites

62 loops in 45 routines on both builds. The plan counted 58 in 43; the exact-shape scan finds 4 more. Registers and
body lengths are identical on both builds, and each loop sits at the same offset in its routine. The
routines' bytes differ between the builds (44 of 45 hashes), so each build has its own reviewed hashes.

| # | 4.6.1 routine | 4.6.1 loop | 4.6.0 routine | 4.6.0 loop | N, X, P | body bytes |
|---|---|---|---|---|---|---|
| 1 | `0x309cb0` | `0x30a020` | `0x309510` | `0x309880` | r10, rcx, r8 | 28 |
| 2 | `0x309cb0` | `0x30a0f0` | `0x309510` | `0x309950` | r10, rcx, r8 | 28 |
| 3 | `0x3e11b6` | `0x3e11f2` | `0x3e0836` | `0x3e0872` | rdi, r8, r9 | 28 |
| 4 | `0x6b863e` | `0x6b8930` | `0x6b71ee` | `0x6b74e0` | r14, rcx, r8 | 28 |
| 5 | `0x6b8af0` | `0x6b8d60` | `0x6b76a0` | `0x6b7910` | rbx, rcx, r8 | 28 |
| 6 | `0x6b8af0` | `0x6b8e10` | `0x6b76a0` | `0x6b79c0` | r12, rcx, r8 | 28 |
| 7 | `0x6b9944` | `0x6b9980` | `0x6b84f4` | `0x6b8530` | rdi, rcx, r8 | 28 |
| 8 | `0x6bb349` | `0x6bb3c0` | `0x6b9ef9` | `0x6b9f70` | rcx, r8, r9 | 28 |
| 9 | `0x6be960` | `0x6be990` | `0x6bd510` | `0x6bd540` | r8, rcx, r9 | 28 |
| 10 | `0x8e5b40` | `0x8e5f30` | `0x8e4550` | `0x8e4940` | r10, rcx, r8 | 28 |
| 11 | `0x8e5b40` | `0x8e62c0` | `0x8e4550` | `0x8e4cd0` | r8, rcx, r9 | 28 |
| 12 | `0x91a7c0` | `0x91a8d0` | `0x9191d0` | `0x9192e0` | r8, rcx, r9 | 28 |
| 13 | `0x91b360` | `0x91b8f0` | `0x919d70` | `0x91a300` | r8, rcx, r9 | 28 |
| 14 | `0x96b910` | `0x96b980` | `0x969fd0` | `0x96a040` | r8, rcx, r9 | 28 |
| 15 | `0x977e3e` | `0x977f60` | `0x9764fe` | `0x976620` | rcx, r8, r9 | 28 |
| 16 | `0x987810` | `0x987920` | `0x985ed0` | `0x985fe0` | rbx, rcx, r8 | 28 |
| 17 | `0x987810` | `0x987fc0` | `0x985ed0` | `0x986680` | r8, rcx, r9 | 28 |
| 18 | `0x9c8eb0` | `0x9c9060` | `0x9c7570` | `0x9c7720` | r8, rcx, r9 | 28 |
| 19 | `0xa8b550` | `0xa8ba30` | `0xa89c10` | `0xa8a0f0` | r9, rcx, r8 | 28 |
| 20 | `0xa8b550` | `0xa8bad2` | `0xa89c10` | `0xa8a192` | r10, rcx, r11 | 28 |
| 21 | `0xa8b550` | `0xa8bb20` | `0xa89c10` | `0xa8a1e0` | r10, rcx, r8 | 28 |
| 22 | `0xa8e740` | `0xa8ead0` | `0xa8ce00` | `0xa8d190` | r8, rcx, r9 | 28 |
| 23 | `0xa9a730` | `0xa9a9c0` | `0xa98df0` | `0xa99080` | rbx, rcx, r8 | 28 |
| 24 | `0xb47470` | `0xb474f0` | `0xb45b30` | `0xb45bb0` | r9, rcx, r8 | 28 |
| 25 | `0xb97b10` | `0xb97d60` | `0xb961d0` | `0xb96420` | r8, rcx, r9 | 28 |
| 26 | `0xb97b10` | `0xb97e60` | `0xb961d0` | `0xb96520` | r8, rcx, r9 | 28 |
| 27 | `0xc08500` | `0xc08540` | `0xc06bc0` | `0xc06c00` | r9, rcx, r8 | 28 |
| 28 | `0xcf9ec7` | `0xcf9fa0` | `0xcf8507` | `0xcf85e0` | r8, rcx, r9 | 28 |
| 29 | `0xdb7b60` | `0xdb8200` | `0xdb60b0` | `0xdb6750` | rcx, r8, r9 | 28 |
| 30 | `0xdb7b60` | `0xdb8420` | `0xdb60b0` | `0xdb6970` | r9, rcx, r8 | 28 |
| 31 | `0xdb7b60` | `0xdb8800` | `0xdb60b0` | `0xdb6d50` | r9, rcx, r8 | 28 |
| 32 | `0xdb9140` | `0xdb9212` | `0xdb7690` | `0xdb7762` | r8, rcx, r9 | 28 |
| 33 | `0xdb92b0` | `0xdb9320` | `0xdb7800` | `0xdb7870` | r8, rcx, r9 | 28 |
| 34 | `0xdb92b0` | `0xdb94d2` | `0xdb7800` | `0xdb7a22` | rcx, r8, r9 | 28 |
| 35 | `0xdb92b0` | `0xdb9590` | `0xdb7800` | `0xdb7ae0` | r8, rcx, r9 | 28 |
| 36 | `0xdb92b0` | `0xdb9832` | `0xdb7800` | `0xdb7d82` | r8, rcx, r9 | 28 |
| 37 | `0xdc3090` | `0xdc3140` | `0xdc15e0` | `0xdc1690` | rcx, r8, r9 | 28 |
| 38 | `0xdf7750` | `0xdf79b0` | `0xdf5ca0` | `0xdf5f00` | r8, rcx, r9 | 28 |
| 39 | `0xe00250` | `0xe003e0` | `0xdfe7a0` | `0xdfe930` | r8, rcx, r9 | 28 |
| 40 | `0xe15150` | `0xe15340` | `0xe136a0` | `0xe13890` | r8, rcx, r9 | 28 |
| 41 | `0xe8e080` | `0xe8e800` | `0xe8c5d0` | `0xe8cd50` | r8, rcx, r9 | 28 |
| 42 | `0xe9592d` | `0xe95ac0` | `0xe93e7d` | `0xe94010` | r8, rcx, r9 | 28 |
| 43 | `0xe9592d` | `0xe95cd0` | `0xe93e7d` | `0xe94220` | r8, rcx, r9 | 28 |
| 44 | `0xe9592d` | `0xe95d80` | `0xe93e7d` | `0xe942d0` | r8, rcx, r9 | 28 |
| 45 | `0xe9592d` | `0xe95e40` | `0xe93e7d` | `0xe94390` | r8, rcx, r9 | 28 |
| 46 | `0xe96fc0` | `0xe97020` | `0xe95510` | `0xe95570` | r8, rcx, r9 | 28 |
| 47 | `0xec0dd0` | `0xec0ef2` | `0xebf3e0` | `0xebf502` | rcx, r8, r9 | 28 |
| 48 | `0xf476d0` | `0xf47840` | `0xf45b70` | `0xf45ce0` | r8, rcx, r9 | 28 |
| 49 | `0xf77de0` | `0xf780a0` | `0xf76280` | `0xf76540` | r8, rcx, r9 | 28 |
| 50 | `0xf78190` | `0xf78630` | `0xf76630` | `0xf76ad0` | rdi, rcx, r8 | 28 |
| 51 | `0xf78190` | `0xf78720` | `0xf76630` | `0xf76bc0` | r8, rcx, r9 | 28 |
| 52 | `0xf95310` | `0xf954f0` | `0xf937b0` | `0xf93990` | rbx, rcx, r8 | 28 |
| 53 | `0xf9ffb0` | `0xfa0260` | `0xf9e3f0` | `0xf9e6a0` | r8, rcx, r9 | 28 |
| 54 | `0x1500080` | `0x1500180` | `0x14fd400` | `0x14fd500` | r8, rcx, r9 | 28 |
| 55 | `0x1501710` | `0x15017e0` | `0x14fea90` | `0x14feb60` | r8, rcx, r9 | 28 |
| 56 | `0x156f055` | `0x156f4d0` | `0x156c3d5` | `0x156c850` | r14, rcx, r8 | 28 |
| 57 | `0x176bef0` | `0x176c4a1` | `0x1769220` | `0x17697d1` | r8, rcx, r9 | 28 |
| 58 | `0x176bef0` | `0x176c7f0` | `0x1769220` | `0x1769b20` | r8, rcx, r9 | 28 |
| 59 | `0x188f6a0` | `0x18908f0` | `0x188ba20` | `0x188cc70` | rbx, rcx, r8 | 28 |
| 60 | `0x18b9c90` | `0x18ba120` | `0x18b6010` | `0x18b64a0` | rbx, rcx, r8 | 28 |
| 61 | `0x1b17c60` | `0x1b17d20` | `0x1b10fd0` | `0x1b11090` | r10, rcx, r8 | 28 |
| 62 | `0x1be09f0` | `0x1be0a90` | `0x1bd9320` | `0x1bd93c0` | r8, rcx, r9 | 28 |
