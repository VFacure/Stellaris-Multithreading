# Byte-comparison candidate evaluation

Offline evaluation, 2026-09-04. Feature 1 remains experimental and disabled by default. The revised comparator improves several synthetic cases, but the installed hook still regresses on some medium inputs and early mismatches. These results do not establish a late-game speedup or justify enabling a global replacement.

## Implementation and correctness

The target is the fingerprinted 199-byte comparator at RVA `0x21a9c90` in Stellaris 4.4.6. It returns exactly `-1`, `0`, or `1` for unsigned lexicographic order. The replacement keeps that contract and reads only within the supplied input ranges.

The revision extends the unrolled scalar path through 32 bytes, uses ordered SSE2 blocks for 33–64 bytes, and retains the four-block loop for larger inputs. A final overlapping block replaces short scalar tails after the large loop; overlap is confined to the original buffers and already-compared bytes. The first-byte mismatch check also applies to short inputs. Feature 2 calls this comparator for strings of at least 16 bytes, so its performance must be qualified separately too.

The byte/string differential suite passed 102,944 cases, including every mismatch position for lengths 0–192 with independently guarded buffer placements, partial overlap in both directions, unchanged input checks, and private-fixture hook/trampoline/restoration checks. The other validation groups also passed. This qualifies controlled inputs against extracted instructions; it does not qualify integration with the running game. See [validation.json](validation.json).

## Measurement method

`tools/benchmark_kernels.ps1` builds and runs a separate project-owned executable at below-normal priority. It never starts Stellaris. The executable verifies the extracted comparator's SHA-256 before executing it and installs MinHook on a second private copy.

The matrix contains 341 synthetic scenarios: 17 lengths from 0 to 4,096 bytes, four alignment pairs, five input patterns, and one mixed-length scenario. Zero-length mismatch labels necessarily contain no mismatch. Each scenario uses a ring of 64 inputs, seven paired trials, and 8,192 calls per sample. Trial order rotates between implementations. Native, direct replacement, hooked replacement and optional previous-source reference all pass through the same non-inlined indirect call site. Every input is checked for result equivalence before timing.

Timings include the harness and indirect-call costs. The analyzer reports per-scenario medians, quartiles and paired native/candidate ratios; it does not subtract guessed overhead or infer an overall weighted gain. The mixed-length ring is synthetic and is not a measured Stellaris input distribution. Background activity, instruction placement, branch history and cache residency affect these short measurements. Quartiles are descriptive, not confidence intervals.

## Selected results

The final recorded matrix ran on the local Intel Core i7-7700, with four physical cores and eight logical processors. These selected aligned cases show both improvements and regressions. Times are median nanoseconds per harness call, rounded; the last column is the median of paired native/hooked ratios, which need not equal the ratio of the displayed medians. A ratio below 1 means the hooked candidate is slower.

| Input | Native ns | Direct candidate ns | Hooked candidate ns | Paired hooked speed ratio |
| --- | ---: | ---: | ---: | ---: |
| 7 bytes, equal | 4.88 | 3.17 | 3.72 | 1.33× |
| 17 bytes, equal | 3.44 | 3.02 | 3.99 | 0.86× |
| 32 bytes, equal | 3.42 | 3.31 | 4.15 | 0.82× |
| 33 bytes, equal | 3.42 | 4.64 | 5.13 | 0.67× |
| 63 bytes, equal | 7.63 | 4.39 | 5.37 | 1.42× |
| 64 bytes, equal | 4.81 | 5.13 | 5.37 | 0.90× |
| 256 bytes, equal | 17.54 | 11.23 | 11.15 | 1.57× |
| 4,096 bytes, equal | 213.26 | 191.94 | 188.17 | 1.15× |

In the same executable, the previous direct implementation took median 4.88 ns for equal 32-byte inputs and 6.35 ns for equal 63-byte inputs; the revised direct path took 3.31 ns and 4.39 ns respectively. Improving the previous implementation therefore does not imply beating the native hooked entry in every case. Early mismatch regressions also remain in the full matrix. Apparent cases where the hooked path beats the direct path should not be interpreted as negative hook overhead; these are noisy, sequential measurements at different code addresses.

Keep the candidate opt-in. A later decision to retain, restrict or remove the global hook requires actual call distributions and a representative game benchmark including installation overhead. Routing losing cases back through a trampoline adds dispatch costs and needs its own evaluation. No additional runtime routing policy was introduced here.

## Evidence and reproduction

From the project root, after extracting fixtures and installing the local toolchain:

```powershell
.\tools\benchmark_kernels.ps1
```

This writes private CSV samples, JSON summaries and an evidence report under `research/private/byte_comparison_current.*`. An optional `-ReferenceSource` accepts a prior copy of this project's `kernels.cpp` for an additional direct comparison. It is not needed for the normal benchmark.

The reported run used `research/private/byte_comparison_matrix_final.*`, completed at `2026-09-04T21:50:58.1511054Z`. Its evidence report records selected input hashes and the executable/CSV hashes, and checks that those inputs did not change during the run. It is not complete compiler or dependency provenance.

| Artifact | SHA-256 |
| --- | --- |
| Comparator source | `10c8e957c92b62055f833b9aac02b63e5f37ec3b886dcdd1a692fe5e37242c88` |
| Benchmark executable | `17c159e2841d22aa451a3e7ed02d7a91896fde4237e6064fd94d3069b7eb1278` |
| Raw CSV | `5441b6f3b5a30e737da7cf084f6ed60e89aa5a84837648e9029d7492bbebe6fc` |

Raw fixtures contain locally extracted game instructions and must remain private. The benchmark source and analyzer are project code. Earlier private matrix and microbenchmark artifacts are historical experiments, not interchangeable baselines for this run.
