# The test sitting

One sitting covers every in-game test that is left. You start the game three times, load the same save each time,
and do what the PowerShell window tells you. Plan for about an hour. Nothing has to be sent back afterwards.

## Before you start

- **Close Stellaris** and every other heavy program.
- **Pick a save:** a late-game, single-player, non-Ironman save made on Stellaris 4.6.0. Bigger and later is better.
  The script works on a copy; your save is never loaded or changed.
- Open **PowerShell** in this folder (`Desktop\Projects\Stellaris Multithreading`).

## Run it

```powershell
powershell -ExecutionPolicy Bypass -File tools\owner_sitting.ps1 -Save "<the full path of your .sav file>"
```

The script checks that `stellaris.exe` is the build it was made for. It backs up your settings and the save's folder,
because autosaves land there, then walks you through three sessions.

| Session | What it is | Speed |
| --- | --- | --- |
| A | The game as it is, no mod | fastest |
| B | The same save, with the mod's full release build | fastest |
| C | The same save, with the diagnostic for the multithreading split | normal |

## In each session

1. **Start Stellaris** the way you always do and load the save named **`smt_sitting`**. It sits in the same list as
   your campaign. When it has loaded, leave it **paused** and press **Enter** in the PowerShell window.
2. **Unpause** at the speed the window names, then leave the game alone.
3. In sessions B and C the window asks you to **pause** after a few days (press Space), then **Enter**. It loads the mod,
   then tells you to unpause again.
4. When the window says so, **pause and close the game** (Esc menu, Quit, Exit to desktop). **Do not save.**

The window counts the game days itself. It says when to keep the game running for a little longer.

## Afterwards

The script restores your settings and the save's folder, then checks every file, and the game itself, by hash. It
ends with **"Done, thank you!"**, and the Star reads the results folder it names.

If it says the restore could not be verified, leave the `backup` folder it names alone: it holds your files.

## If something goes wrong

- **The game crashes or a session fails:** the script notes it and moves on to the next session. Start the game again
  when it asks.
- **One game day takes over a minute in session C:** the script stops that session itself. That result is a finding,
  not a failure.
- **The game shows a read or save error in session C:** session C also watches general memory (the heap fence). Let
  the script finish, then run session C again without it:
  `powershell -ExecutionPolicy Bypass -File tools\owner_sitting.ps1 -Save "<the same .sav file>" -Steps C -WithoutHeap`
- **You need to stop:** close the game, then press Ctrl+C in the window. The script still restores your files before
  it exits. Run the same command again later to start over.
