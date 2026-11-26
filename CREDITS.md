# Credits

Stellaris is © Paradox Interactive. This project is an unofficial, community engine extension.

## Original project

- **GPT-6 Astra (OpenAI)**, with the owner: the build-adapter framework, the exact-build safety checks, the
  differential testing method, and features 1–64 (v0.01).

## Prior art we learn from and adopt

The ideas below are re-implemented in this project's own framework, not copied. Each one is credited in the
changelog entry that lands it. Where code is ported closely, the original MIT notice is reproduced here.

- **stellaris-perf** by Yidhar, MIT licence: <https://github.com/Yidhar/stellaris-perf>. Adopted so far:
  - one fleet per work chunk (bit 4096, their `fleet_parallel_grain1`);
  - the combat participants shared instead of copied (bit 8192, their `combat_no_copy`);
  - the frame cap while the simulation runs (bit 16384, their `tick_render_fps` and `render_cap_between_ticks`).

  The instruction patterns that locate these sites (`tools/code_patches.py`, `tools/render_cap.py`) and the replacement
  bytes of the two code patches follow their source closely, so their notice is reproduced below.
- **stellaris-engine-fixes** by Anodarai, MIT licence: <https://github.com/Anodarai/stellaris-engine-fixes>

### stellaris-perf licence

```
MIT License

Copyright (c) 2026 Yidhar

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Third-party code shipped

- **MinHook 1.3.4** by Tsuda Kageyu, BSD 2-Clause licence: `third_party/minhook-1.3.4/LICENSE.txt`
