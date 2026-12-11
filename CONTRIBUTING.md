# Contributing

The project: https://github.com/VFacure/Stellaris-Multithreading

What we need most is ports. The mod only runs on game code it knows, and most Stellaris patches change some of it.

Ports are made with an AI coding agent. We require that, and we want it
([AI_DISCLOSURE.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/AI_DISCLOSURE.md)). If you have an
agent, please port your own version and open a pull request, and only open an issue if you can't. We can only build
what we have, so a version we don't own, a Mac build say, has to come from someone who does. Mac and Linux are bigger
jobs than a new Windows version, since they're different programs.

Bug reports are welcome too
([what to send](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/RELEASE_README.md#reporting-a-problem)).
New features are on hold, so please open an issue before writing other code.

## Port it with your agent

Fork and clone the repo, open it in your agent (Claude Code, Codex or any agent that can run commands on your PC) and
give it this:

> Read `docs/PORTING_FOR_AGENTS.md` (https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md) and follow it to port this repository to my Stellaris executable at
> `<path to stellaris.exe>`. Do not start the game: ask me when the in-game test is due. Stop and ask me before you
> leave a feature off or change any source file.

You'll need Windows 10 or 11, Git, Python 3.11 or later and PowerShell 7. The agent ports, reviews, builds and
tests. Near the end it asks you to play a few game months with the built files on a copy of a save, and
hand back two files.

## Can't port it?

Open an [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
issue and attach `stellaris_mt_start.txt` from your Stellaris folder. It has your game version and your executable's
SHA-256. If someone's already porting your version, its issue will say so.

## Your pull request

Fill in the template. It asks which AI agent made the port, your game version and the executable's SHA-256, what was
left off and why, and the suite's summary line, with `stellaris_mt_start.txt` and `stellaris_mt.log` from your game
test attached. [The brief](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md#what-the-pull-request-contains)
lists the files that go in.

Never include any `.exe`, `.dll` or `.bin` file, bytes taken from the game, anything under
`research/private/`, or a save. The game belongs to Paradox. The repo only records what we learned about each build.

## How we accept a port

If we can get the build, as with every Steam version of the Windows game, we download your exact executable and check
its SHA-256. Then we redo the port, rerun the tools and test suites, play-test it and run our benchmark. If it holds,
we merge it, and the next release lists your version as *verified by us*.

If we can't get the build (another store, Mac or Linux), we take it in good faith. Your pull request must give the
executable's SHA-256 with its store and platform, and attach `stellaris_mt_start.txt` from a real launch that shows
every feature located and injected and the status ok. We review the diff ourselves and list the build as *verified
by contributor*, or *verified by us* if we ever get it.

If something doesn't hold, we'll say what in the pull request. You get credit in the changelog and in `CREDITS.md`.

## License

Our code is MIT-licensed (`LICENSE`), and by contributing you agree that your contribution is too.
