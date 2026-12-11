# Stutter Fixes

The build half of the stutter plan (a development note, not in the repository; "What to build first", item 2), on
4.6.1 and 4.6.0. Static work: the game
was not run.

## A correction to the plan's evidence

The plan names `0x1dae750` (4.6.0) as the engine's entity loader and `0x1d7c5c0` as the find-or-load getter in front of
it. Both belong to the engine's **asset previewer**, a debug tool:
- the routine handles `previewer_next_asset`, `previewer_prev_asset`, `previewer_spawn_particle_editor` and
  `playback_animationID`;
- its "Successfully loaded entity / PdxMesh / particle" lines are the previewer's own messages.

The game never reaches it, so preloading through it is impossible and would not touch what the player sees. The real
on-demand loads are:

| Load | 4.6.0 | 4.6.1 | Reached from |
|---|---|---|---|
| Texture file (`texturehandler.cpp`) | `0x1e8fe30` | `0x1e97530` | `0x1e8fba0`, the texture-by-name load, from sprite and icon widgets as they are built (`0x1dd6a80`, an animated icon) and from sprite types on first use |
| Mesh file (`pdxmeshtype.cpp`) | `0x1c1f310` | not mapped yet | a virtual call on first use of a mesh type |

**The texture file load** takes five arguments and, in one call:
1. opens the file through the engine's virtual file system, which is PhysFS (`virtualfilesystem_physfs.cpp`);
2. asks its length through the PhysFS io (`io->length`, at +0x30);
3. reads it whole into a per-thread buffer;
4. decodes it (`gfx_texture_loader.cpp`, DDS, TGA and the rest);
5. creates the device texture through a function pointer, under an optional device lock.

The per-thread buffer and the device lock show the loader is made to run on more than one thread.

## What is built: `asset_read_ahead` (second word, bit 34, on by default)

1. **Every texture load is timed.** A detour on the texture file load times each call. On the main thread, once a game
   state exists, `stellaris_mt.log` gets one line a minute:

   ```
   asset loads on the main thread, last 60 s: N texture files in X ms; slowest Y ms (path)
   ```

   This answers the plan's open question directly: whether clicking a fleet loads files, and for how long.
2. **The on-demand textures are listed.** Each texture loaded after a game state existed is appended, once, to
   `stellaris_mt_textures.log` beside the DLL. These are the loads the player waits for: ships, planets, portraits and
   effects.
3. **They are read ahead at the next start.** At the first texture load of the next start, a thread of its own reads the
   list in order:
   - it runs at background priority (`THREAD_MODE_BACKGROUND_BEGIN`, low CPU and I/O priority);
   - it uses the engine's own open, length, read and close, so it reads the same file the engine will;
   - each file goes into one buffer that is thrown away.

   What the read-ahead leaves behind is the system's file cache. When the engine loads the texture later, its read
   comes from memory, not the disk.
4. **The list stays current.** At the end of a read-ahead, paths that no longer open (a mod removed) are dropped and the
   list is written again. The multiplayer latch stops a read-ahead between files.

### Why it is exact

The engine's own decode, device texture and draw are untouched, and nothing in the game state is written:
- the read-ahead calls the engine's file routines with a path and its own holder;
- the detour calls the engine's routine with the caller's five arguments and returns its result.

The loader's output depends only on the file and the request. Its instructions (4.6.0 `0x1e8fe30`) read the file, the
options argument, two graphics settings (a handler field and a global flag) and the device, and no game state. So the
same texture comes out whenever it loads.

### What it costs

- **Process memory.** One read buffer, the size of the largest listed file, freed at the end: at most 44 MB, the
  engine's own texture size limit. On this playset the largest texture is 24 MB. The list itself holds at most 50,000
  paths, a few MB.
- **System file cache.** At most 2 GB is read ahead per start, the list's first paths first. The playset holds about
  29 GB of textures (10.9 GB in mods, 18 GB in the game), but the list holds only what was loaded on demand. Windows
  gives cached pages back first when memory is needed.
- **Start-up.** The read-ahead runs beside the engine's own loading at background priority, so the engine's own reads
  go first.

### What it does not do yet

- **F2's decode off the main thread.** The decode and the device creation stay where the engine runs them. Serving a
  decoded image would mean running the engine's decode on a worker and handing its image object to the main thread's
  load. That waits for the capture to show how the load time splits between read, decode and device creation (the log
  line above gives the total).
- **F1 as written** (requesting each design's entity). The engine's real entity and mesh path differs from the plan's,
  and its getters still have to be mapped. The read-ahead covers the files those loads read, for everything seen in
  earlier sessions.

## Tests

`tests/asset_read_ahead_test.cpp`, on each build's private fixture:
- the four routines hold their reviewed bytes, and a changed byte in any of them is refused;
- the engine string the path is read from, in both its short and long forms;
- the list: line endings, distinct entries, relative texture paths only, the 50,000 cap;
- the read-ahead through a fake file system with the engine's shapes (handle, PhysFS file, io with its length at +0x30,
  and the holder the close takes): each file opened once and in order, read whole, closed with an empty engine string;
  missing, empty and too-large files; a stop; and the byte limit.

## The capture for a test session (4.6.1, the 61-mod save)

The aim is to tell loading apart from the fleet view's own build, and to measure the read-ahead.

**Setup**
1. Install the test build. Start the game once, load the save, click around for a minute, and quit. This first run
   writes `stellaris_mt_textures.log`.
2. Before each measured run, start from a cold file cache: reboot, or empty the standby list (Sysinternals RAMMap,
   "Empty Standby List"). Otherwise both runs read from memory and look the same.
3. Make two measured runs, in this order:
   - run A with `asset_read_ahead = off` in `stellaris_mt.ini`;
   - run B with it on.

**Each run**
1. Load the save. Wait for the `asset read-ahead:` line in `stellaris_mt.log` (run B only), then pause the game.
2. Start the sampler on the main thread at 1 ms: `smt_sample.exe <pid> 60 1 <file>`.
3. Follow this schedule, 3 s between actions:
   1. click five different fleets in the outliner;
   2. click the same five again;
   3. pan the camera to five systems with fleets;
   4. switch from system view to galaxy view five times;
   5. switch from planet view to galaxy view five times;
   6. open one planet five times from the system view, then five times from the outliner.
4. Stop the sampler. Keep `stellaris_mt.log` and the sample file.

**Reading it**
- With `tools/hotspot_compare.py`, take the frames over 50 ms and their stacks.
- In `stellaris_mt.log`, read the `asset loads on the main thread` lines for the same minutes, and the `asset read-ahead`
  line.

**What decides the next build**
- **The first clicks hitch and the repeats do not, and the log shows texture loads in those minutes:** loading is the
  cost. Run B's texture milliseconds against run A's measure the read-ahead. If B still spends long in the loads, the
  decode and device creation dominate, and F2's decode on a worker comes next.
- **The repeats hitch as much as the first clicks:** loading is not the cost, and the log shows few loads. The fleet
  view's build (F3) comes first, as the plan says.
