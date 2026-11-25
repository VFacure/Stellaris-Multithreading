# Economic-container batch contract

Offline findings for Stellaris 4.4.6, 2026-09-04. Feature 4 replaces the outer work-claim loop and retains the engine's calculation callback. Its optional positive chunk cap remains unqualified: a constructed callback demonstrates that changing batch boundaries can change results even with one worker. The complete economic calculation callback has not been executed by the tests; a subsequently recovered resource-scaling helper has separate isolated arithmetic coverage.

## Recovered wrapper

The 201-byte routine at RVA `0x18012d0` has SHA-256 `bf960df7de4110e451b76cf7142778ac7a1a4f11234583eec4cced6a98e5fea3`. The fixture verifies this before relocating its sole external call at `+0x94` to a controlled callback. The production entry and test harness now share `economic_batch_entry` in `src/economic_batch.cpp`; the selection policy itself is unchanged.

Offsets below are decimal. Names describe the observed role of fields, not recovered source declarations.

| Read or operation | When the native wrapper performs it |
| --- | --- |
| Callable `+8`: state pointer | Once per invocation |
| State `+32`: signed chunk; `+24`: signed total | Once per invocation |
| State `+0`: atomic fetch-add by chunk | At the initial claim and each subsequent claim; finishing the final batch returns without another claim |
| State `+40`: context pointer | At each admitted batch |
| Context `+8`: output ledger; ledger `+20`: unsigned output count | At each admitted batch; that count remains cached for the batch |
| Context `+0`: unit-array descriptor; descriptor `+8`: item pointer array | At each item |
| Unit `+0`: identity object; identity `+32`: ID | At each item; the low 24 bits select an output entry if below the cached count |
| Context `+8`: current ledger; ledger `+8`: output entries | Reloaded for each item that passes the bounds check |
| Calculation callback at `0x17de350` | Once for each admitted item, with its unit pointer, output entry at `index * 48`, and scale `100000` |

The replacement follows that read cadence with cap zero. A positive cap changes both atomic claims and when batch-scoped reads occur. The production entry delegates chunks outside `1..1048576` and totals outside `0..2130706431` to the original trampoline. These checks do not validate pointers, claim-counter ownership, concurrent mutation or arbitrary native worksets. Valid engine state remains a precondition.

## Standalone evidence

The validation suite passed after the refactor; hashes and current results are in [validation.json](validation.json). Economic-wrapper coverage now includes:

- 96 scenarios with 1/2/4 workers, comparing extracted native instructions, the loop helper and the actual production entry, with native and capped chunk policies. They check callback coverage, output bounds, scale and claim counters for controlled inputs.
- 16 guarded selection cases around chunk/total limits. Unsupported cases forward the identical callable once to a spy without modifying its state. Accepted exhausted cases claim once without reading an inaccessible context.
- 32 single-worker mutation scenarios through direct production entry, installed hook, original trampoline and restored native entry. Callbacks change the ledger pointer, output buffer, output count, array descriptor, item pointer array, state context, captured total/chunk, or an upcoming identity. Observed callback sequences, output counts and normalized model state match native when the cap is zero.
- Four terminating native fallback cases through the installed hook. Malformed cases that could loop or access invalid memory are tested with a spy instead of executing them.
- Two constructed examples where positive caps change behavior, described below.

The last examples use six valid items and a native chunk of eight. The first callback changes the ledger's output count from eight to zero. Native retains its cached count and performs all six callbacks. A cap of one refreshes the count after the first callback and performs only one; a cap of five performs five. All buffers remain allocated and valid throughout.

This is a demonstrated difference in the controlled model, not a finding that Stellaris changes that count inside this callback. Before enabling chunk tuning, recover enough of the actual callback and its phase ownership to prove that relevant fields stay stable, or otherwise preserve their visibility and ordering. A callback-count test with immutable inputs cannot supply that proof. Cap zero also still needs runtime and exception qualification.

## Actual calculation body: next boundaries

Static inspection of the complete normal body at `0x17de350` covers 2,661 bytes through the return at `0x17dedb4`, SHA-256 `735fd5bf2727eae400a550c66f26e1002a0f3eb46bade7d398fde8c9fbc46d3e`. All decoded direct jumps stay within that range. This establishes an inspection boundary, not complete dependency or exception semantics. The private disassembly is `research/private/economic_compute.asm`; `economic_compute_metadata.json` records call sites and hashes.

The body reads the container's pointer at `+0x40` and count at `+0x4c`, traversing 24-byte records. It creates temporary resource arrays using a count reached through global `0x339aeb0`, performs fixed-point scaling, and invokes calculation helper `0x18068c0`. A conditional path also invokes `0x3d75b0`; virtual calls and cleanup dependencies remain to be recovered.

At `0x17debb3` and `0x17debf3`, it adds 64-bit values with `lock xadd` into arrays reached through the output descriptor. One path selects a 24-byte table descriptor through output `+0x20`; the other uses output `+0x8` and count `+0x14` directly. Therefore a distinct 48-byte output entry alone does not establish exclusive ownership of the arrays it references. Replacing these atomic additions with local accumulation requires proof of aliasing, reader visibility, merge order and phase completion.

The body also contains a global-gated path that constructs resource-table text and calls additional helpers. Its frequency and purpose are not established by the disassembly. Neither that path nor the atomic operations are proven bottlenecks. Recover the nested calculations, relevant virtual targets, output ownership and worker completion before changing their behavior; then measure the representative game workload when execution is permitted.

Further inspection recovered the complete normal bodies of `0x18068c0` (718 bytes) and `0x3d75b0` (799 bytes), each split across three unwind entries. They contain dynamic weights, condition predicates and further per-resource effects. Their self-contained resource-scaling helper at `0x3db080` is now implemented as feature 64; see [Resource Scaling.md](Resource%20Scaling.md). This does not qualify the broader callback or batch-cap policy.
