# Native resource-scaling candidate

Offline investigation, 2026-09-04. Feature `64` replaces the self-contained fixed-point resource-array helper at RVA `0x3db080`. It is the project's sixth opt-in optimization candidate. Its arithmetic and memory-access shortcuts pass isolated comparisons with the original instructions; game integration and net late-game benefit remain unverified.

## Recovered call chain

The economic-container callback at `0x17de350` invokes two routines whose complete normal bodies each span three unwind entries. Looking only at the first entry would miss most of their work.

| Routine | Complete normal-body size | Observed work |
| --- | ---: | --- |
| `0x18068c0` | 718 bytes | Iterate record conditions, evaluate a dynamic weight via `0x3538c0`, scale values and accumulate into a temporary resource vector. |
| `0x3d75b0` | 799 bytes | Conditional per-resource adjustments through `0x3d8190`, `0x3d83f0` and `0x3d8840`, followed by resource scaling. |
| `0x3db080` | 297 bytes | Apply per-element multipliers, with no calls or external data references. |

The first routine reads a signed record count at object `+0x14`, condition records of stride `0xd8` through `+0x8`, weight records of stride `0x228` through `+0x38`, and value records of stride `0x20` through `+0x20`. Nonzero condition state triggers two virtual predicates before weight evaluation. These are dependencies to preserve, not redundant calls established by profiling.

The second routine can change resource-indexed values after further helper calls and creates a temporary multiplier vector before invoking `0x3db080`. Its nested effects and virtual targets remain unfinished. Shared atomic accumulation stays in the outer economic callback; the new candidate changes only the self-contained scaling helper.

Seven byte-scanned reference candidates to the helper were found. The call at `0x3d78a5` was decoded within the inspected conditional calculation. The other candidates are investigation leads, not verified whole-function mappings or a dynamic call count. Private disassembly, fingerprints and references are in `research/private/economic_record_calc.*`, `economic_conditional_calc.*`, `resource_scale.*` and `resource_scale_callers.json`.

## Exact scaling contract

Both arguments point to descriptor pointers. A descriptor's `+0` field holds its element pointer; the destination descriptor's signed 32-bit field at `+12` determines the count. The factor descriptor's count is not consulted. The count is captured once, while element pointers are reloaded for each item.

For each signed 64-bit destination value:

- A zero value skips reading the factor and leaves the destination untouched.
- A factor of `100000` leaves the destination untouched.
- A factor at or below zero writes zero.
- Other factors apply the native fixed-point multiplication and truncation rules.

The last operation is not always equivalent to multiplying in 128 bits and dividing by `100000`. Native uses a bounded product when both operands lie in `[-3037000499, 3037000499]`. Otherwise it splits the larger operand into quotient and remainder, uses wrapping 64-bit intermediate products, truncates the signed fractional product toward zero and combines the results with wrapping addition. The replacement retains those steps. Since this path has a positive factor, the larger operand is positive; its quotient/remainder calculation can use unsigned division without changing the result.

The implementation retains scalar update order, pointer reloads and skipped accesses. Overlapping arrays can make an earlier output become a later factor. A bulk snapshot or unconditional SIMD store would not necessarily preserve that behavior. This helper introduces no workers, cache, floating-point arithmetic, allocation or global mutable state.

## Validation and activation

`resource_scale_test.exe` verifies the original bytes against SHA-256 `587cad6faf5fddfdb004ed4397c3000ac7205cd7dbb8665ea478ba0ff73aba39` and executes them only in private fixture memory. The extractor checks complete instruction coverage, internal jump targets, absence of calls and absence of RIP-relative dependencies.

Current coverage includes 122,500 scalar cases, 10,738 vector/overlap cases and 24 guarded skip cases. It exercises full-width and bounded random values, overflow thresholds, negative/zero counts, unaligned elements, exact buffer ends, partial overlap in both directions and an output that overwrites its own captured count. Read-only destinations and inaccessible factors check the skipped writes/reads. Tests also check private-fixture hooks, trampolines, restoration, and a case where widening the whole product differs from native.

Feature `64` is independently selectable; the configuration remains 16 bytes and the full feature mask is now `127`. The DLL verifies host identity and the complete helper fingerprint before grouped hook activation. Default features remain zero. No Stellaris process has received this hook. Fixture equivalence does not qualify interaction with other mods, game exceptions or long simulations.

## Synthetic timing

The optional benchmark tests 36 scenarios: six lengths from 0 to 256 elements and six input patterns. Each of seven rotating trials calls native, direct replacement and a MinHook-installed private copy through one indirect call site. Every sample uses 1,024 separate destinations, each scaled once; destinations are reset outside the timer so repeated multiplication cannot turn the workload into all zeros. Harness and hook costs are included.

Selected results from the local i7-7700 follow. Ratios are median paired native/hooked times; below 1 means a regression. They are descriptive measurements with background activity, not confidence intervals or a measured Stellaris distribution.

| Elements and input pattern | Hooked speed ratio |
| --- | ---: |
| 1, mixed values/factors | 0.92× |
| 8, ordinary positive factors | 0.97× |
| 32, ordinary positive factors | 1.07× |
| 64, zero destination values | 1.99× |
| 64, unity factors | 1.30× |
| 256, ordinary positive factors | 0.93× |
| 256, wide signed values/factors | 1.05× |

The strongest result is a special-case array with no arithmetic to perform. Tiny calls and some arithmetic cases regress. The feature remains opt-in pending representative call distributions, hook-cost measurements and overall simulation benchmarks. These numbers are not additive with other candidates' results.

After a normal build and fixture extraction, run the optional benchmark without starting Stellaris:

```powershell
.\build\resource_scale_test.exe research\private\resource_scale_kernel.bin research\private\resource_scale_current.csv
```

The recorded CSV was written at `2026-09-04T22:16:15.004119Z`. Post-run evidence is `research/private/resource_scale_benchmark.json`; raw samples are in the adjacent CSV. The exact benchmark executable and test source were archived before later test expansion as `resource_scale_benchmark_run.exe` and `resource_scale_benchmark_test_source.cpp`. The production helper source has not changed since that run. These hashes identify artifacts, not complete compiler/dependency provenance.

| Artifact | SHA-256 |
| --- | --- |
| Helper source | `bebe96e4ad7a7590752aca3a327842669cf983915eaefbe5db12f2c56ba729ab` |
| Recorded benchmark executable | `6926fdb46b4754019813f6ac831d3f49d2d97b9ceebb4edd51a8fbd51fdd14c3` |
| Recorded CSV | `0a1d1fc8348b72da9d26a3c5e288bb58f36ca2d7aad3c44f054c717f92685653` |
