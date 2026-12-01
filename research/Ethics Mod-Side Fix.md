# Ethics repair: the mod-side fix

Stellaris 4.6.0 (`stellaris.exe` sha256 `6b23d65a…`), Ethics and Civics Classic (Workshop 1100284147, its files of
2026-12-01). Static analysis of the executable and the mod files only; the game was not run. **[E]** marks evidence (code or
files read), **[I]** inference.

## Result

**The endless retries come from the mod's data, so this is the mod case.** The engine's over-cap repair relies on each ethic's
three variant links. Ethics and Civics Classic's ethics have two, so the repair's downgrade re-adds the ethic it removed and never
lowers the points. The fix adds the missing link to each of the mod's 24 ethics and changes nothing else. By the owner's decision it is applied
directly to the owner's Workshop copy of the mod (2026-12-01; patched files `0bcab129…` and `a758fc87…`), and the mod's author
is being sent the details; there is no separate patch mod.

The weighing per pass (the script cost) is ordinary: the mod's attraction blocks are as heavy as the base game's. What remains
for the engine is only the general bound on the loop (section 5 of `Modded Engine Plan.md`), which still protects against any
other mod with the same fault.

## 1. What the repair runs on each pass

- **[E] When it runs.** `CCountry::DailyUpdate` phase 12 (`0x7bec3e..0x7bec8b`) sums the cost (`+0x158`) of each ethic the
  country holds and calls the repair `0x48b8f0` only if the sum is **over** `ETHOS_MAX_POINTS` (`jle 0x7bec90` at `0x7bec78`).
- **[E] One pass** (`0x48b962..0x48be6e`, at most 1,000 from `mov eax, 0x3e8` at `0x48b939`): it walks every ethic type,
  skips `ethic_gestalt_consciousness` (string compare at `0x48b9c2`), and, when over the cap, takes the ethics the country holds
  as candidates. Each gets a weight from `0x490230` (calls at `0x48ba66`, `0x48bbd5`, `0x48bc2d`) plus a random term
  (`0x1c2df80` at `0x48bd48`, `ethic.cpp` line 0x14e). The lowest weight wins (`0x48bd64..0x48bd76`). After the walk, the pass
  applies the change (`0x48bdb3..0x48be4f`) and recounts with `0x48b8b0` (the same cost sum); it stops when the points equal the
  cap.
- **[E] The weight `0x490230`** walks the country's planets (`+0x2b40`, count `+0x2b4c`) and each planet's pop groups
  (`+0x20`, count `+0x2c`), and calls `0x490a30` for each pop group. `0x490a30` evaluates the ethic's `pop_attraction`
  (fields `+0x4b0`, count `+0x4cc`; it builds the profiler node `ethic.<name>.pop_attraction`). `0x491260` evaluates
  `country_attraction` (`+0x4e8`, count `+0x504`; node `ethic.<name>.country_attraction`). **Script runs only when the
  block has modifiers**: with none, `0x490a30` returns the base value (`0x490a65..0x490a7e`).
- **[E] The blocks.** Ethics and Civics Classic's `pop_attraction` and `country_attraction` blocks match the base game's,
  ethic for ethic: 3 to 7 `pop_attraction` modifiers and 10 to 19 `country_attraction` modifiers, with the same iterating
  triggers (for example `ethic_xenophobe`: 4 iterators in `pop_attraction`, 7 in `country_attraction` in both files). The
  mod's four new ethics (`ethic_green`, `ethic_industrial`, `ethic_socialism`, `ethic_capitalism`, in
  `common/ethics/ethic_rebuild_ethics.txt`) have 6 to 10 modifiers and no iterators. So one pass costs about 1.5 times a
  base-game pass (12 weighed axes instead of 8), times the empire's pop groups. **The cost is the pass count, not the script.**
- **[E] The 2260 script profile** (`Modded Stellaris Performance Profiler\captures\2260_twenty_minutes\logs\
  script_profiling_summary.log`) records `ethic.*.country_attraction` 76 times and `ethic.*.pop_attraction` 11 times. That capture
  does not show the loop at its measured size; the sampler's 64% stands.

## 2. Why the repair never settles

- **[E] The country's ethos object** (vtable `0x2518a68`, stored at `country+0x1a20` by `0x7a60d0`): its remove (`+0x50`,
  `0x48b450`) erases the ethic from the list with no check, and its add (`+0x40`, `0x48bea0`) skips an ethic already held,
  replaces one of the same category (`+0x528`), or inserts. **Neither checks civics, the authority, the government or the cap.**
- **[E] The apply step, when over the cap** (`0x48bdb8..0x48be08`): it removes the picked ethic, then:
  - if the ethic's variant string at `+0x570` is empty, it adds the ethic `0x491810` returns (the name at `+0x5a0`);
  - otherwise, if the string at `+0x5a0` is empty, it adds the ethic `0x4918e0` returns (the name at `+0x5d0`);
  - otherwise it adds nothing.
  
  Each of `0x491740` (`+0x570`), `0x491810` (`+0x5a0`) and `0x4918e0` (`+0x5d0`) returns the ethic its string names, the
  **ethic itself** when the string is empty (`0x491752`, `0x491822`, `0x4918f2`), or the engine's null ethic `[0x333ecc0]` when
  the name is not found (`0x4917e4`).
- **[I] The three strings are `absolute_variant` (`+0x570`), `fanatic_variant` (`+0x5a0`) and `regular_variant` (`+0x5d0`).**
  This is the only assignment under which the base game's three-tier ethics repair correctly by one point each: a regular ethic
  (it has `fanatic_variant` and `absolute_variant`, see `00_ethics.txt:61-62`) is removed; a fanatic (`regular_variant`,
  `absolute_variant`) is downgraded to regular; an absolute (`fanatic_variant`, `regular_variant`) is downgraded to fanatic.
  The caller counts agree: the `+0x570` lookup has 3 callers, `+0x5a0` 15, `+0x5d0` 61, which fits absolute being the newest,
  rarest tier. The parser keys could not be tied to the offsets directly (the reader matches interned tokens that no code
  references by address).
- **[E] Ethics and Civics Classic's ethics have no `absolute_variant`**: its fanatic ethics carry only `regular_variant` and its
  regular ethics only `fanatic_variant` (for example `EaC_ethics.txt:444` and `:471`; no `absolute_variant` anywhere in either
  file).
- **[I] So, in this mod, the repair's two moves are:**
  - **a fanatic is "downgraded" into itself.** `+0x570` is empty, so it adds `fanatic_variant(fanatic)`, which is empty, which
    returns the fanatic itself. The points do not change.
  - **a regular is "removed" into its fanatic.** `+0x570` is empty, so it adds `fanatic_variant(regular)`. The points go up by one.

  The repair can never lower an empire's points, so every pass changes nothing (or makes it worse), and the loop runs its 1,000
  passes every day.
- **[E] The save fits.** Country 16777225 in `modded_2260.sav` holds `ethic_fanatic_egalitarian`, `ethic_xenophile`,
  `ethic_militarist`, `ethic_industrial` and `ethic_capitalism` = 2+1+1+1+1 = **6** against a cap of 5, with exactly one fanatic.
  **[I]** A repair that kept picking the fanatic (the downgrade the selection prefers) and re-adding it explains an empire stuck at
  6 with its regulars untouched.
- **[E] Not the cause:** civic and government locks. The country's civics need capitalism (`civic_private_prospectors`
  `EaC_civics.txt:7234`, `civic_consumerism` `:4641`) and industrial (`civic_consumerism`), its government needs militarist
  (`gov_military_commissariat`, `EaC_governments.txt:424`), and its authority only forbids authoritarian (`auth_democratic`,
  `EaC_authorities.txt:296`). Xenophile and the fanatic egalitarian are free. The engine's repair does not consult any of these
  anyway.

## 3. Decision: the mod case

The retries are caused by the mod's ethic data (the missing link), so the fix is on the mod side. The script weighing is not
unusual and needs no change.

## 4. The patch

Applied in place to the Workshop copy (`steamapps/workshop/content/281990/1100284147`); originals `69dfd887…` and `3d45647f…`:

- `common/ethics/EaC_ethics.txt` and `common/ethics/ethic_rebuild_ethics.txt`: the mod's files with one added line per
  ethic, `absolute_variant = ethic_absolute_<axis>`, right after its existing variant line: **24 lines (12 regular, 12 fanatic
  ethics), nothing else changed** (`build-report.json` holds the source and output hashes).
  - The eight classic axes link to the absolute ethics the base game defines (`00_ethics.txt`, which the mod does not replace).
  - The mod's four new axes have no absolute ethic: their line names nothing, which resolves to the null ethic. Only the
    string's presence matters to the repair's branch.
- With the link present, the repair works as in the base game: a fanatic is downgraded to regular, and a regular is removed.
  Each pass then lowers the points by one.
- Same file paths, so with the patch loaded **after** Ethics and Civics Classic (`dependencies` in its descriptor) it replaces
  the mod's two ethics files. `tools/build_patch.py` regenerates them after a mod update. It refuses if the mod's ethics change
  shape (for example, if the mod adds the links itself).
- **Installed** in `Documents\Paradox Interactive\Stellaris\mod\ecc_performance_patch` with `ecc_performance_patch.mod`, enabled
  in no playset.
- **[I] Side effect:** linking the classic axes to the base game's absolute ethics restores the base game's absolute tier for
  them (the same behaviour as without the mod).

## 5. What a test sitting should show

On `modded_2260.sav`, with the 61-mod playset plus this patch loaded after Ethics and Civics Classic:

- **On the first day:** country 16777225 goes from 6 to 5 points. The likely move is `ethic_fanatic_egalitarian` to
  `ethic_egalitarian`.
- **From then on:** the over-cap call at `0x7bec8b` no longer runs. The repair's share of the day (64%, 3,040 million cycles)
  falls to about zero. The modded day falls by roughly the 0.90 s section 4 of `Modded Engine Plan.md` gives it.
- **If the share does not fall,** the field assignment in section 2 is wrong. The repair observer of section 5 (calls and passes
  per day) would show it.
