# The fast save writer (feature `save_fast_writer`)

The first agent, backlog task P2 (non-fleet ports, first in the survey's order). Build `4_6_0_6b23d65a`. Static analysis and
standalone tests only: Stellaris was not launched, injected into or profiled. Addresses are RVAs of that executable.

Adopted from **stellaris-perf** by Yidhar (MIT), their `save_fast_writer`, read at commit `a374d19`. The idea is
theirs; the implementation here is this project's (recovered on 4.6.0, its own feature bit, its own tests). Their
measurement: the save phase of an autosave went from 677 ms to 375 ms. The saving in this build is not measured.

## What the engine does

A save is serialized as text by one thread while the game waits. Every piece (indentation, key, `=`, value, end of
line) takes this path:

1. A writer routine copies the piece into a temporary token (a 256-byte array with a grow check).
2. The token writer hands its C string to the file's text write, which measures it with `strlen`.
3. The text write calls the file's data write through the virtual table.
4. The data write asks the file's size through the virtual table, then calls the blob append.
5. The blob append calls the grow check and the C runtime's `memcpy`, usually for one to a few bytes.

Indentation repeats that once per tab. A quoted string is first copied into a string object and scanned twice for
characters to escape.

## What the feature does

It writes the same bytes straight into the memory file's blob. One rule decides every fast path:

> The whole operation is taken only when each write the engine would make is an append inside the capacity of a plain
> memory file over a blob, by a text writer.

Then the engine's result is those bytes at the end of the blob, with the size and the position advanced, and that is
what the hook does. Everything else runs the engine's routine untouched:

- a binary writer;
- a file of another class, or one whose size query is not the memory file's;
- a file over a fixed buffer instead of a blob;
- a position that is not the end of the blob;
- a blob that has to grow;
- a string with a quote or a backslash in it;
- the fixed-point token, an empty token, and an id outside the token table;
- a token table the engine is about to rebuild.

The hooks keep no state, so writers on different threads do not meet in them.

One difference from stellaris-perf: theirs writes part of an operation through the fast path and part through the
engine. Ours is all or nothing per operation, which keeps the proof to one sentence.

## The routines on 4.6.0

| Role | RVA | How it was found |
|---|---|---|
| Memory file text write | `0x1cfd1a0` | Its whole body is `strlen`, then a tail call through slot 9 |
| Memory file data write (hooked) | `0x1cfd200` | Slot 9 of the three virtual tables that hold the text write in slot 6 |
| Memory file size query | `0x1cfd120` | Slot 16 of those tables: the blob's size when the file has a blob |
| Blob append, grow check | `0x1cfe960`, `0x182fa0` | Called by the data write; the grow check returns at once when the size fits |
| Token by id (hooked) | `0x182c10` | Called by the string writer with the end-of-line id `0x10` |
| Indentation (hooked) | `0x1d61010` | Builds token `0x11` and writes it `depth` times |
| Key (hooked) | `0x1d62300` | Builds a string token (`0xf`) from an engine string |
| String (hooked) | `0x1d60af0` | Writes the quote literal, escapes `\` and `"`, ends the line |
| Token writer, repeated token writer, raw writer | `0x1d611e0`, `0x1d615b0`, `0x1d61510` | Called by the four above; text mode ends in the file's text write |
| Token table getter, rebuild | `0x1d6a430`, `0x1d6a4a0` | Called by the token and indentation routines |

The memory-file routines sit at the same distances from each other as in the 4.5 build stellaris-perf lists, and so
do the writer routines, which is how the candidates were first picked. Each was then read instruction by instruction.
The executable carries no type names for these classes.

`tools/save_writer.py` checks every field the DLL reads against the instructions of these routines, and writes the
test fixture. The manifest section is `save_writer`.

## Proof

`tests/save_writer_test.cpp` runs the engine's own routines, relocated out of the executable:

- **Same saves, plain and hooked.** Random save text is written to five kinds of file, first by the engine's routines
  alone and then with the production hooks installed on them through MinHook. The file kinds are a roomy blob, a blob
  that has to grow, a file with another size query, a fixed buffer that overflows, and a file of another class. Every
  file must end with the same bytes, size, position and overflow flag, and the token table must be rebuilt as often.
- **The fast paths are taken.** With the engine's routines replaced by recorders, text that fits a plain memory file
  reaches none of them and reads as expected.
- **Each case left to the engine reaches it**, with the file untouched: every bullet of the list above.
- **Fingerprints.** A changed byte in any of the fourteen routines, or a missing routine, is refused before a hook is
  installed.

The test's printed line and the validation report carry the counts.

What is not proven: the gain in the game, and that a real save takes the fast paths as often as theirs did. The
owner's end-of-project profile measures both (the save phase).

## The fast number formats (feature `save_fast_format`)

Backlog task P2, fifth in the survey's order. Adopted from stellaris-perf's `save_fast_format`. Their measurement: the
save phase went from 617 ms to 572 ms. The saving in this build is not measured.

Every number of a save is formatted by the C runtime's printf machinery. On 4.6.0 the save reaches it through two
engine thunks:

| Role | RVA | What its call sites pass |
|---|---|---|
| `sprintf` thunk (hooked) | `0xe50500` | The token constructors: `%d`, `%u`, `%lld`, `%llu`, `%f`, `%s` |
| `snprintf` thunk (hooked) | `0x1cfb990` | The fixed-point writer: `%s%lld.%0.5d`, `%0*lld`, `-%lld`, `%lld`, `%d` |
| `vsnprintf` | `0x1cfb920` | Called only by the `snprintf` thunk |
| Option word getter | `0x173720` | Called by both |
| The runtime's printf entry | `0x21ed494` | Called by both, and by nine other routines the feature leaves alone |

Both thunks were found as callers of the runtime's entry; the formats are read off their call sites
(`tools/save_format.py` lists them in its report). The executable has a third thunk, `0x1d15a60`, whose call sites
pass only path formats; it is not hooked.

The hooks write seven formats themselves: `%d`, `%u`, `%lld`, `%llu`, `%s%lld.%0.5d`, `%0*lld` and `-%lld`. Anything
else goes to the runtime exactly as the thunk sends it: the same option word, count, format and argument list, and a
negative result turned into -1. So do a negative or very large width and a sign string longer than 32 bytes.

Two differences from stellaris-perf. Their list has `%lld.%s` and `-%lld.%s`, which no call site of 4.6.0 passes, and
lacks `%llu` and `-%lld`, which 4.6.0 does pass. And they reach the runtime's core directly; we call the same entry
the thunks call.

**The text must be identical, so the feature checks itself against the game.** When it starts, each fast format is
compared with the engine's own runtime, byte for byte and return value for return value, over a battery of values.
A format that differs anywhere is left to the runtime for the whole session. This is their method, and it is the
part of the proof that runs in the real game: the standalone test can only use this process's C runtime.

`tests/save_format_test.cpp` loads the engine's thunks twice, one copy plain and one behind the production hooks, and
makes every call on both. The buffers (whole, including the bytes past the terminator) and the return values must be
equal, for the fast formats over a grid of values, counts and widths and for formats the hooks leave alone. The fast
formats are shown to reach the runtime zero times. A runtime that formats `%u` differently is shown to keep `%u`.
