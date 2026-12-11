# AI disclosure

This mod was built with AI. Not helped along by AI: built with it. Without AI it would not exist.

Making Stellaris use more of your processor, from the outside and without the game's source code, means taking a closed program apart routine by routine, changing it, and proving that every change leaves the game's results exactly as they were. Done by hand by one skilled person, that is years of work, and it would cover a single version of the game, to be redone at the next patch.

Working with AI coding agents, it took about 180 hours of AI work, spread over twelve days (25 November to 6 December 2026), to build both: the speed-up itself, and a framework that carries it to other versions of the game (the mod finds its own patch points, a port tool does most of the work on a new build, and every change comes with proofs and tests). AI did the development and the testing. Nothing shipped on trust: every change was measured, proven against the game, and run through the test suites before it reached a player.

Nobody should be expected to give two years of their life to make a game run smoothly. That is the point of this project. AI was not just important here, it was the condition without which there would be no project. This mod is a small, concrete showcase of what AI coding can do: a real improvement to something people enjoy, which would not have happened otherwise.

## What it would have taken by hand

The hardest part is one most players never see. Paradox does not publish the game's source code, and of course it shouldn't: the engine is their work. So everything this mod does had to be done on the compiled game. That means reading machine code with no names and no comments, working out what each routine does and which data it touches, and then changing it so precisely that the game still produces exactly the same results. That is reverse engineering, and it is slow, expert work.

An estimate, for one skilled person working full time:

| Work | Share | Estimated hours |
|---|---|---|
| Reverse-engineering the compiled engine: finding each of the 80-plus routines the mod changes, their data structures and their threading, with no source to read | about 40% | 1,200 to 2,400 |
| Changing the engine without changing the game: each patch with its proof of exactness, its tests, and a broken version the tests must catch | about 25% | 750 to 1,500 |
| Measuring: the benchmarks, the profiler, and long game runs, years of game time each, one after another | about 15% | 450 to 900 |
| Shipping: the all-or-nothing loader, the installer, reproducible builds, a second game version, the port tools and the documentation | about 20% | 600 to 1,200 |
| **Total** | | **3,000 to 6,000 hours: 1.5 to 3 years full time, and 5 or more years on evenings and weekends** |

With AI coding agents the same ground, and more, took about 180 hours of agent time: the active time recorded in the agents' sessions, several of them often working at once.

And the hand-made version would cover one version of the game. The next patch moves the code, and much of the work starts again.

## How the work was shared

Human contribution to the code has been limited, and on purpose. The main developer kept out of the code to give the AI room: room to play-test, to try out theories about the engine, and to come up with new features of its own.

That does not mean the project ran itself. The main developer brought many of the insights into how the engine works, and set the goals. He was there at every step, deciding which features stayed and which were cut, and how much of a speed-up was good enough. What he deliberately did not do was step in and write code himself, because that would only have made a worse solution. And a worse solution is not what this is about. This is for the players.

## For contributors

Ports are made with AI agents. We require it, and we want it: point your agent at [PORTING_FOR_AGENTS.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md) and let it do the work. See [CONTRIBUTING.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md).

## Not up for debate here

Whether AI should be used is not a discussion this repository hosts. Issues, pull requests and comments arguing against the use of AI will be closed without reply. If you would rather not use a project built with AI, that is entirely your choice, and no hard feelings.
