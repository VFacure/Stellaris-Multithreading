# I10: the `winmm.dll` loader crashed the game at startup

The first agent. Static work and stand-in processes only; Stellaris was not launched.

## The crash

With the earlier files beside `stellaris.exe` 4.6.0 (`6b23d65a…`), every start died with C0000005 in `ntdll.dll` at
`+0x31267`. The loader's log stopped after its settings line, so the fault came while the extension was loading or
starting, and before `SMT_Initialize` returned.

## The cause

**The loader started the extension before the game's C runtime existed, and two features call the game as they start.**

1. **The fault address.** `ntdll.dll` 10.0.26100.9818 (timestamp `67156ed3`, the one in both WER reports) has
   `+0x31267` inside `RtlAllocateHeap`, at `+0x27`: `cmp dword ptr [rdi+10h],0DDEEDDEEh`, where `rdi` is the heap
   handle. A null handle takes the branch at `+0x21` to `+0xadc`. That path reports the bad argument and jumps back to
   `+0x27`, which then reads address `0x10`. So the crash is **`HeapAlloc` on a null heap**.
2. **The null heap.** The game's `_malloc_base` (`0x220e1cc`, hash-checked in the manifest) is
   `HeapAlloc(__acrt_heap, 0, size)`, with `__acrt_heap` at `0x3336fd0` in `.data`, past the file's raw data. That
   global is zero until the runtime's start-up stores the process heap into it.
3. **When the old loader started.** It started at the executable's entry point, `0x21da0e4`, before the start-up stub
   reaches `__scrt_common_main_seh` (`0x21d9f70`). So `__acrt_heap` was still zero.
4. **Who allocates.** The configure step of two release-default features calls the game:
   - `alloc_cache` (`configure_alloc_cache`) allocates a probe block with the engine's `operator new`, sizes it and
     frees it;
   - `save_fast_format` (`configure_save_format`) runs the engine's own `sprintf` runtime to compare formats.

   Every other configure step only stores addresses. `smt_inject` starts at the main menu, after the runtime, which is
   why the same DLL ran normally when injected.

**Reproduced.** The new `loader_test`, run against the old loader (`build-merged\winmm.dll`, `99bebd44…`), fails: the
stand-in dies with `0xC0000005`. Its log stops after the same three lines as the owner's. Under `lldb`, the fault is
`ntdll!RtlAllocateHeap+39`, reading location `0x00000010`. That is the same instruction, and the same null heap.

## The fix

- **The loader starts at WinMain** (`src/loader/winmm_proxy.cpp`, `src/loader/game_start.hpp`).
  - From the entry point it finds Microsoft's stub (`sub rsp,28h; call; add rsp,28h; jmp`), and then, inside the
    common main, the one `lea rcx,[__ImageBase]` directly followed by a call. That call is WinMain, `0x221efa0` in
    4.6.0, called at common main `+0x101`.
  - `DllMain` writes a 14-byte jump over WinMain's first bytes. On WinMain's first call, the loader puts those bytes
    back, starts the extension, and calls WinMain with the same four arguments.
  - At that point the runtime is fully up: the heap exists, and the static constructors have run. The game's own start
    is still ahead. Any define read before it is tuned by `tune_loaded_defines()`, as with an injected start.
  - Any other start-up shape starts nothing, and the log says why.
- **The DLL refuses an early start itself.** `SMT_Initialize` returns the new status 9, `runtime_not_started`, while
  the build's runtime heap global (`HeapSwapLayout::crt_heap_rva`, `0x3336fd0` on 4.6.0) is still null. It does this
  before any game call or hook, so no future start path can crash this way. It leaves the game unmodified instead.

## Tests

- `loader_test`, which replaces the test that asserted the old design ("starts before the host's C runtime"), runs on a
  new stand-in, `tests/loader_msvc_host.cpp`.
  - The stand-in has no C runtime and has the game's start-up shape. Its heap handle is null until its "runtime start",
    and its stand-in extension allocates through it as it starts.
  - **On the new loader:** the extension starts after the runtime; an allocation through the host works; the entry
    point and WinMain hold their own bytes; WinMain gets its own arguments; the log reads `status 0 (ok)`.
  - **On the old loader:** the stand-in crashes in `RtlAllocateHeap`.
  - A MinGW-started host (a shape the loader doesn't know) starts nothing, and the log says so.
- `game_start_test` runs on the real 4.6.0 start-up bytes, from `tools/loader_start.py --fixture`:
  - the finder answers `0x221efa0`;
  - each of 8 broken rules makes it answer 0 (start nothing).
- `tests/test_loader_start.py` checks statically that the guard sits after `supported_host` and before
  `MH_Initialize` and every `configure_*` call, and that the adapter's heap global is the one
  `tools/loader_start.py` proved from the executable. It catches 4 mutations.
- `tools/loader_start.py` checks from the executable alone:
  - the start-up shape;
  - that `crt_heap` is what `_malloc_base` passes to `HeapAlloc` (the `KERNEL32` import at `0x23e8690`);
  - that `crt_heap` is zero in the file.
- **Mutations caught (13):**
  - the old loader itself (an entry-point start);
  - a wrong forwarded argument;
  - WinMain's bytes not restored (stack overflow);
  - the start skipped;
  - any host name accepted;
  - four finder rules: any `lea` target, an ambiguous match, an unchecked call target, an unchecked stub `jmp`;
  - the four guard mutations.

## What still needs the game

The reviewer's start-to-main-menu check with the three files beside `stellaris.exe`. The log must read `status 0 (ok)`
with the release defaults active, and then a save must load and run. The stand-in has the game's start-up shape and
its heap behaviour, but not its static constructors, its threads or its loading.
