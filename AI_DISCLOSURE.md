# AI disclosure

I built this mod with AI. Not "with some help from AI": with it. Without AI, this mod wouldn't exist.

Making Stellaris use more of your CPU from the outside, without the game's source code, means taking a closed program
apart routine by routine, changing it, and proving that every change leaves the game's results exactly as they were.
Done by hand by one skilled person, that's years of work. And it would only cover one version of the game, to be
redone at the next patch.

With AI coding agents it took about 180 hours of AI work over twelve days, from 25 November to 6 December 2026. That
built two things: the speed-up itself, and the framework that carries it to new versions of the game (the mod finds its
own patch points, a port tool does most of the work on a new build, and every change comes with proofs and tests). The
AI did the development and the testing. Nothing shipped on trust. Every change was measured, checked against the game
and run through the test suites before it reached a player.

Nobody should have to give two years of their life to make a game run smoothly. That's the point of this project. AI
wasn't just important here, it was the condition for the project existing at all. I think it's a small, concrete
example of what AI coding can do: a real improvement to something people enjoy, which wouldn't have happened otherwise.

## What it would have taken by hand

The hardest part is one most players never see. Paradox doesn't publish the game's source code, and of course it
shouldn't. The engine is their work. So everything this mod does had to be done on the compiled game: reading machine
code with no names and no comments, working out what each routine does and which data it touches, then changing it so
precisely that the game still produces exactly the same results. That's reverse engineering, and it's slow, expert
work.

My estimate, for one skilled person working full time:

| Work | Share | Estimated hours |
|---|---|---|
| Reverse-engineering the compiled engine: finding each of the 80-plus routines the mod changes, their data structures and their threading, with no source to read | about 40% | 1,200 to 2,400 |
| Changing the engine without changing the game: each patch with its proof that it's exact, its tests, and a broken version the tests must catch | about 25% | 750 to 1,500 |
| Measuring: the benchmarks, the profiler, and long game runs of years of game time each, one after another | about 15% | 450 to 900 |
| Shipping: the all-or-nothing loader, the installer, reproducible builds, a second game version, the port tools and the docs | about 20% | 600 to 1,200 |
| Total | | 3,000 to 6,000 hours: 1.5 to 3 years full time, or 5 years or more of evenings and weekends |

With AI agents, the same ground and more took about 180 hours. That's the active time recorded in the agents'
sessions, often with several of them working at once.

And a hand-made version would cover one version of the game. The next patch moves the code, and a lot of the work
starts again.

## How the work was split

I kept out of the code on purpose. Writing as little of it as possible myself gave the AI room to play-test, to try out
theories about the engine, and to come up with features of its own.

That doesn't mean the project ran itself. I brought a lot of the insight into how the engine works, and I set the
goals. I was there at every step, deciding which features stayed and which were cut, and how much of a speed-up was
good enough. What I didn't do was barge in and write code myself, because that would only have made it worse. A worse
mod isn't what this is about. It's for the players.

## Contributors

Ports are made with AI agents. We require that, and we want it. Point your agent at
[PORTING_FOR_AGENTS.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md) and
let it do the work. [CONTRIBUTING.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md)
has the rest.

## Not up for debate

This repo doesn't host the debate about whether AI should be used. Issues, pull requests and comments arguing against
it are closed without reply. If you'd rather not use a project built with AI, that's your call, and no hard feelings.
