# Stutter plan: fleet selection and view switches

2026-12-02, build 4.6.0 (`6b23d65a`), with 4.6.1 to be mapped by the build item. Research from the executable and the
project's earlier notes; the game was not run, and no existing capture holds a click. **[E]** marks evidence (decoded
instructions, strings, call chains), **[I]** inference.

## The owner's report

- **1. Selecting or showing a fleet.** A big hitch whenever a fleet comes into view, and the same hitch when any fleet
  is clicked in the outliner or in a tooltip, even while the camera shows a system with no fleets.
- **2. View switches.** System view to galaxy view hitches; planet view to galaxy view is worse.
- **3. A planet opened from inside the system view** lags much more than opening the planet view directly.
- **4. Battles in view** lag a little. Job edits and the planet view itself are fine.

**The rule.** What the player looks at may cost resources but must never look worse. Every fix below keeps the same
pixels and makes the same work cheaper, cached, incremental, preloaded or spread over frames.

## What is already known [E]

- **The interface runs on the main thread**, inside and between ticks (`research/Main Thread GUI.md`). `render_cap`
  limits frames while the game runs.
- **The project already caches the steady per-frame costs:**
  - tooltip text (`tooltip_cache`);
  - the cursor's path and ETA (`cursor_path_cache`, `cursor_eta_throttle`);
  - selected fleets' route lines (`route_line_throttle`);
  - fleet power, upgrade and reinforcement panels (`fleet_power_cache`, `fleet_upgrade_cache`,
    `fleet_reinforce_throttle`).

  **None of them covers a first time:** the first frame after a selection or a view switch computes everything once.
  A hitch is exactly that frame.
- **Textures load synchronously on the calling thread.**
  - The texture loader (`gfx_texture_loader.cpp`, `0x1e97b30`) opens the file, decodes it (DDS, TGA) and creates the
    GPU texture through the device in the same call. Its errors ("Failed to load image '…'") are logged there.
  - It is called from the texture handler (`texturehandler.cpp`, `0x1e8fe30`, `0x1e91010`), the game's graphics setup
    (`0xfc7340`) and dynamic assets (`0xb7c630`).
  - No loader thread or request queue sits in front of it. The only asynchronous loads in the executable are the DLC
    content metadata and music (`RequestPreloadedData`, `AudioMusicFetchMetadataAsync`).
- **Meshes, entities and particles load on demand, also synchronously.**
  - The entity loader `0x1dae750` logs "Successfully loaded entity", "Successfully loaded PdxMesh" and "Successfully
    loaded particle", or "Could not find Entity/PdxMesh/Particle".
  - It is reached through a find-or-load getter (`0x1d7c5c0`) that two virtual methods use (no direct callers): the
    first request for an entity loads it.
  - The game's logs (`Documents\…\logs`) do not record these lines outside debug mode.
- **The fleet view** is the class `CFleetView`, with one `CFleetViewEntry` per ship (RTTI). Fleets here are large, about
  30 ships on average and up to 128 in one fleet (`research/Modded Engine Plan.md`).

## Hitch 1: a fleet selected or shown

**Likely cause** [I]. Selecting a fleet and seeing a fleet share one thing: the first use of that fleet's ship designs
on screen.
- **First sight on the map:** the first time a design or ship size is drawn, its entity, meshes, particles and textures
  load synchronously.
- **First selection:** the fleet view builds one entry per ship, with the design's icon, and the selection draws the
  fleet's model and range overlays.

Two features of this playset make that first use heavy:
- **Real Space's "Ships in Scaling"** gives the scaled ships their own entities and 747 components (Mod Costs study).
- **ACoT and its Override** add 2,742 component templates and about 236 ship sizes, each with its own entity and
  textures.

The fact that the owner saw the same hitch with no fleet in view points at the selection side (the fleet view and the
selected fleet's entity and overlays), not at the map draw. Both sides end in the same synchronous loader.

**A second, smaller contributor** [I]: the first frame after a selection computes, once:
- the fleet view's per-ship entries (widgets, icons, tooltips);
- the route line;
- the cursor ETA;
- the fleet power and the upgrade panel.

Each of these is cached after its first frame, but not ahead of it.

**Exact fixes, in order:**

- **F1. Preload the entities of every ship design in use, at load and when a design is created.**
  - Walk the designs of every country (the save's `ship_design` section has 7,043 designs on the 61-mod save, but they
    share far fewer entities and sizes). Request each design's ship-size entity and its component entities through the
    engine's own find-or-load getter, once, while the loading screen is up.
  - Nothing on screen changes; the first sight finds them loaded.
  - Cost: loading time and memory for entities the player may never see. For one playset it is bounded by the ship
    sizes and component models in use.
- **F2. Move the file read and the DDS decode off the main thread.**
  - The loader is a two-stage call: read and decode the image, then create the texture.
  - Running the first stage on a worker for the textures a preloaded entity names, and keeping the device creation on
    the main thread, removes the disk and decode time from the hitch.
  - Done as a prefetch from F1's walk; no request ever waits on a worker.
- **F3. Build the fleet view's entries incrementally**, a slice of ships per frame, oldest first, with the same final
  layout. Only if the capture shows the entries, not the loads, dominate the selection frame.

**The capture that settles it** (a test session, 4.6.1, the 61-mod save):
1. Start the sampler on the main thread at 1 ms (`smt_sample.exe <pid> 60 1 <file>`), paused.
2. On a fixed schedule:
   - click five different fleets in the outliner, 3 s apart;
   - then the same five again, 3 s apart;
   - then pan the camera to five systems with fleets.
3. Stop.
4. With `tools/hotspot_compare.py`, take the frames over 50 ms and their stacks.

**Expected:**
- the first clicks spend their time under the texture loader `0x1e97b30` and the entity loader `0x1dae750`, and the
  repeats do not;
- if the repeats hitch just as much, the cost is the fleet view's build, so F3 comes first, not F1.

## Hitch 2: system or planet view to galaxy view

**Likely cause** [I]: the switch tears down the system's entities and draws the galaxy map's own objects again.
- **The galaxy map's system entries** are prepared and updated on the workers (`galaxy_offscreen_skip` already skips
  off-screen ones), so they are not the hitch.
- **The galaxy map's own textures** (Real Galaxy HD, Beautiful Universe, Whiter Stars: hundreds of MB) and the system's
  entities being released and requested again are the candidates.
- **Planet view to galaxy is worse** because it unwinds two levels: the planet view's entities, and the system's.

**Exact fixes:**
- **F4. Keep the galaxy map's objects and textures resident while a system or planet is shown** (no release on the
  way in, so nothing to load on the way out).
- **F5. Keep the last few systems' entities alive for a few seconds after leaving**, so switching back and forth costs
  nothing. Same pixels; more memory.

**The capture:** the same sampler; the script switches system → galaxy five times and planet → galaxy five times, 3 s
apart. Expected: the slow frames are under the texture and entity loaders and the map's entity release.

## Hitch 3: a planet opened from inside the system view

**Likely cause** [I]. From the system view, the planet view opens over a scene that is still live: the system's planets,
moons, stars and Real Space's scaled ambient objects (4,039 ambient objects on the 61-mod save against 85 in vanilla).
- The click may also pan or zoom the system camera first, then open the planet view.
- Opening the planet view directly (from the outliner) skips the system scene.
- The extra cost is the system scene's update and draw beside the planet view, plus the planet's own textures (Real
  Sol Textures, Planetary Diversity) loading synchronously.

**Exact fix:** F1's preload extended to the planet classes in use (their textures and entities), and F2's off-thread
decode. Whether the live system scene adds its own cost is for the capture to say.

**The capture:** the same sampler. Open the same planet five times from the system view, and five times from the
outliner, 3 s apart, and compare the frames.

## Hitch 4: battles in view

**Likely cause** [I]: weapon effects, particles and projectiles drawn for every ship. The first battle of a design
loads its weapon particles and textures through the same loaders. `research/Combat Threads.md` covers the simulation
side, and this one is small by the owner's own account.

**Fix:** F1's preload covers the components' particle entities too.

## What to build first, and how to prove it exact

1. **The capture above**, one scripted run of about 3 minutes. Without it, F1 and F3 cannot be ranked.
2. **F1 (preload designs in use) and F2 (off-thread decode).** Exactness is simple: the same entities and textures,
   loaded earlier, and the draw is untouched.
   - The proof is that the loader's output is a pure function of the file and the requested name (it reads no game
     state). The build item checks this from the loader's reads.
3. **F4 and F5 (keep the map and recent systems resident)**, if the view-switch capture shows the release-and-reload.
4. **F3 (incremental fleet view)**, only if the capture shows the entry build dominating.

## Evaluation on 1.4: seven further guesses, ranked (2026-12-02)

**The rule for this round:**
- **The bar.** A fix is built only if the hitch it removes is significant and the engine's code is wasteful, and only if
  the fix is exact and low risk.
- **A feature doing its job stays.** A normal one-off cost, or a feature that costs about a quarter of a second a month,
  stays as the game made it.

**The evidence:**
- **Static reading of 4.6.1.**
- **The 300 s capture at the fastest speed** (`split_p`, 61 mods, 2260, 1.3, with no clicks). On the main thread, 84% of
  the cycles are the game tick, about 1% the per-frame interface update (`0xa33b20`), and the rest the frame and
  render loop under the idler (`0x3ceca0`).
- **No recording of clicks exists yet.** The capture session's input could not switch views. The owner's recorder
  (`tools/stutter_record.ps1`) is the instrument for the hitches themselves.

| Rank | Guess | Verdict | Why | Wasteful? | Build now? |
|---:|---|---|---|---|---|
| 1 | 3. Assets loaded on first use (meshes; sounds) | **Holds for meshes, in part** | Mesh files (`pdxmeshtype.cpp`) load synchronously on first use, like textures did. Sounds go through the audio engine's own streaming. Textures, the bulk of the bytes, are already read ahead (`asset_read_ahead`). | No. A one-off per mesh per session, served from disk. | **No.** Extending the read-ahead to mesh files would be exact and low risk, but only worth it if the recording shows mesh reads inside the hitch. |
| 2 | 1. Fleet panel built from scratch on select | **Holds as a one-off** | `CFleetView` builds one `CFleetViewEntry` per ship (up to 128), with icons and tooltips. The steady figures are already cached (`fleet_power_cache`, `fleet_upgrade_cache`, `fleet_reinforce_throttle`, `tooltip_cache`). | No. The first frame builds what the panel shows. | **No.** An incremental build (F3) changes when entries appear, and caching built widgets is high risk. |
| 3 | 7. Outliner and tooltips refreshing in a burst after a switch | **Not significant at rest** | The whole per-frame interface update is about 1% of the main thread at the fastest speed. A burst after a switch is the same work done once. | No. | No. |
| 4 | 2. Route and ETA computed on select | **Dropped** | The selected fleet's path is the one its movement already holds. The path line draws it; the ETA is throttled (`cursor_eta_throttle`); `path_keep_days` keeps paths. A selection does not plan a new path. | No. | No. |
| 5 | 4. Borders and overlays rebuilt on every view switch | **Dropped** | Borders are computed by background calculators (`CCountryBorderShapeCalculator::Start`, `PrepareSources`, `CBordersGraphics::StartBlobQuadsCalculation` and `StartCentroidsCalculation` run as jobs), when borders change, not on a view switch. | No. | No. |
| 6 | 5. The system view spawning every entity at full detail | **Holds as a one-off; no exact fix** | Opening a system creates its entities (Real Space's scaled objects, Giga megastructures). Spreading that over frames would show the scene incomplete for a few frames, which breaks the rule "never draw less". | No. It is the scene being built. | No. |
| 7 | 6. The planet view rebuilding its GUI on each open | **Holds as a one-off; no exact fix** | `CPlanetView::Reload` rebuilds the view's widgets from the planet each time. Keeping a built tree and rebinding it would need every widget's binding proven, across UI mods. | No. | No. |

**Recommendation.** Build nothing in this round.
- **The game isn't broken, and none of the seven is shown to be wasteful.** The two that hold are one-off loads (rank 1)
  and one-off builds (ranks 2, 6 and 7) that the game does by design.
- **The candidate.** The only exact, low-risk fix is rank 1's mesh read-ahead. It waits for evidence that mesh reads
  are in the hitch.

**What the owner's recording should confirm** (recorder hotkey on each hitch, `asset_read_ahead` on):
- **Fleet selection.** Do the hitch's main-thread samples sit under the texture or mesh file loads (`0x1e97530` and the
  mesh type's load), or under `CFleetView`'s entry construction?
  - Under the loads: rank 1, the mesh read-ahead.
  - Under the entries: F3 stays a candidate, high risk.
  - The `asset loads on the main thread` lines in `stellaris_mt.log` give the texture part directly.
- **System to galaxy, and planet to galaxy.** If the samples sit under the border calculators on the main thread, guess
  4 is reopened. The static reading says they don't.
- **A planet opened from the system view.** How much of the hitch is the system scene (guess 5) against the planet
  view's build (guess 6)? Both are by design. This only says where the time goes.
- **Size.** For each hitch, its length in milliseconds and how often it comes. Anything under about 50 ms, or rare,
  stays as the game made it.
