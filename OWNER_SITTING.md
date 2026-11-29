# The test sitting

One sitting covers every in-game test that is left. You start the game three times, load the same save each time,
and do what the PowerShell window tells you. Plan for about an hour and a quarter, including a pause of about ten
minutes in the middle. Nothing has to be sent back afterwards.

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
because autosaves land there, then walks you through three sessions, in this order:

| Session | What it is | Speed |
| --- | --- | --- |
| C | The same save, with the diagnostic for the multithreading split | normal |
| *Pause* | **Wait for the Star's go, about 10 minutes.** The Star reads the diagnostic and switches on what it shows safe | |
| B | The same save, with the mod's final build | fastest |
| A | The game as it is, no mod | fastest |
| P | Only when asked for (`-Steps P`): the mod the way a player installs it, its three files beside `stellaris.exe` | fastest |

## In each session

1. **Start Stellaris** the way you always do and load the save named **`smt_sitting`**. It sits in the same list as
   your campaign. When it has loaded, leave it **paused** and press **Enter** in the PowerShell window.
2. **Unpause** at the speed the window names, then leave the game alone.
3. In sessions C and B the window **beeps** after a few days and asks you to **pause** (press Space). No Enter is
   needed: it sees the pause, loads the mod, then tells you to unpause again. Its first message for the session already
   says this pause is coming. If the game runs on for more than about three game months, the session stops: start it
   again when asked. Sessions A and P never ask you to pause.
4. **At the end of session C only**, the window asks you to **save once**: pause, press Esc, click Save Game, keep the
   name it offers, click Save. When the game shows the save is done, press **Enter**. This lets the diagnostic watch a
   save. The save takes longer than usual, and the game may stop responding and its sound may stutter while it saves:
   that is the diagnostic. Wait for it, and do not click in the game meanwhile.
5. When the window says so, **pause and close the game** (Esc menu, Quit, Exit to desktop). Do not save again.

The window counts the game days itself. It says when to keep the game running for a little longer.

## Session P, the player install

The script copies `winmm.dll`, `stellaris_mt.dll` and `stellaris_mt.ini` beside `stellaris.exe` first, so start the game
the way a player does (Steam, or Play in the launcher). Nothing is injected: the mod starts with the game. If the game
closes by itself while it starts, just press Enter when asked; the script notes the crash and keeps Windows' report of
it. Afterwards the three files are removed, and anything they replaced is put back. If the mod wrote crash evidence
(`stellaris_mt_crash.log`, `stellaris_mt_crash.dmp`, `stellaris_mt_heap.dmp`), it is kept in the step's folder.

## The pause

After session C the window says **"wait for the Star's go, about 10 minutes"**. Leave the window open and the game
closed. The window carries on by itself when the Star is done, and then asks you to start session B.

## Afterwards

The script restores your settings and the save's folder, then checks every file, and the game itself, by hash. Your
save from session C is removed with the rest. It ends with **"Done, thank you!"**, and the Star reads the results
folder it names.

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
