# Design

Modded Stellaris Performance Profiler (`msp`) answers one question: **which mods, and which of their scripts, cost
the most game time.**

It does not hook or patch the game. Stellaris ships a script profiler: the console command `script_profiler` turns it
on, and the same command again writes two files to the user's `logs` folder:

- `script_profiling.log`: a tree of script nodes with timings;
- `script_profiling_summary.log`: one flat row per node.

`msp` drives a capture, reads those files, works out which mod defines each node, and writes a ranked report.

## Layout

| Path | Owns |
|---|---|
| `msp/profile_log.py` | Parsing both log files into plain records. Knows nothing about mods. |
| `msp/node_names.py` | Turning a node's text into a `NodeRef`: its kind (object, event, on_action, script name, game rule, engine) and key. |
| `msp/mod_index.py` | Reading the enabled mod list and indexing what each mod defines, by kind and key, and by relative file path. |
| `msp/attribution.py` | Joining parsed nodes to the index: which mod owns each node. |
| `msp/report.py` | Ranking by mod and by node; writing Markdown and JSON. |
| `msp/capture.py` | A guided capture: back up the user's files, set the mod list and save, launch, wait for the game days, collect the logs, restore. |
| `msp/game_clock.py` | Reading the in-game date from the running game (read-only memory access, Windows). |
| `msp/paths.py` | The one place that finds the game folder, the documents folder and the Workshop folder. |
| `msp/cli.py`, `msp/__main__.py` | `python -m msp <command>`. |
| `tests/` | `unittest` tests, run with `python -m unittest`. Fixtures are small and invented. |

Standard library only, Python 3.11 or later. Windows is the target; the parser, index and report also run elsewhere.

## Interfaces

```python
# profile_log.py
@dataclass(frozen=True)
class TreeNode:
    name: str            # the node text, stripped of its indentation; may be cut at 100 characters by the game
    depth: int           # 0 for a root; from the indentation
    root_pct: float | None
    parent_pct: float | None
    other_pct: float | None
    total_ms: float
    hits: int
    parent: int | None   # index of the parent in the returned list (the closest shallower node before it)
    self_ms: float       # total_ms * other_pct / 100 as logged (negative when children log more than the node)
    truncated: bool      # the name filled its 100-character column, so the game may have cut it

@dataclass(frozen=True)
class SummaryRow:
    name: str
    total_ms: float
    hits: int
    truncated: bool

def parse_tree(path) -> list[TreeNode]: ...
def parse_summary(path) -> list[SummaryRow]: ...

# node_names.py
CATEGORY_FOLDERS: dict[str, tuple[str, ...]]  # profiler category -> common/ folders, where not <cat>, <cat>s, <cat>_types

@dataclass(frozen=True)
class NodeRef:
    kind: str            # "object" (<category>.<key>...), "event", "on_action" (bare root), "script_name" (bare
                         # child: scripted trigger, effect, value or built-in), "game_rule", "engine" or "unknown"
    category: str | None # the profiler's category for "object" and "event" names
    key: str | None      # object key, event id, on_action, script name, or game rule in snake_case
    field: str | None    # what follows the key: potential, ai_weight, immediate.effect...
    truncated: bool      # the game cut the name and the key itself may be incomplete

def classify(name: str, *, root: bool, truncated: bool = False) -> NodeRef: ...
def lookup_folders(ref: NodeRef) -> tuple[str, ...]: ...   # index kinds to search, most likely first

# mod_index.py
@dataclass(frozen=True)
class Mod:
    name: str
    path: str            # the folder that holds the mod's files
    remote_id: str | None
    position: int        # load order; the base game is -1

@dataclass(frozen=True)
class Definition:
    mod: Mod
    file: str            # relative path inside the mod, forward slashes
    line: int

class ModIndex:
    mods: list[Mod]
    warnings: list[str]
    def definitions(self, kind: str, key: str) -> list[Definition]: ...   # every definer the game reads, in read order
    def by_prefix(self, kind: str, prefix: str) -> list[Definition]: ... # the same, for keys starting with prefix
    def file_owners(self, relpath: str) -> list[Mod]: ...                 # every mod that ships that file, load order

def build_index(documents_dir, game_dir, dlc_load=None) -> ModIndex: ...

# attribution.py
@dataclass(frozen=True)
class Attribution:
    owner: Mod | None    # the mod charged (see Rules), None if not found
    others: tuple[Mod, ...]   # the other definers
    confidence: str      # "exact", "prefix" (cut name, matched by what is left), "engine" (charged to the base
                         # game as engine code) or "none"
    folder: str | None   # the index kind it was found in
    merged: bool         # the others also hook it (on_actions) rather than being overridden

def attribute(ref: NodeRef, index: ModIndex) -> Attribution: ...

# report.py
def build_report(tree, summary, index, *, sources: dict, days=None, top=20) -> dict: ...  # the report.json content
def render_markdown(report: dict, top: int) -> str: ...
def write_report(report: dict, folder, top: int) -> Path: ...   # report.json and report.md (LF, no BOM)

# game_clock.py
KNOWN_BUILDS: dict[str, DateLocation]      # executable SHA-256 -> where that build keeps the date in memory
def date_days(year, month, day) -> int: ...          # Stellaris calendar: 30-day months, 360-day years
def elapsed_days(start_hours, now_hours) -> int: ... # whole days between two memory readings
def find_game() -> int | None: ...                   # id of a running stellaris.exe

class GameClock:
    source: str          # "memory" (known build, read-only process handle) or "autosave" (autosave file names)
    exe_sha256: str | None
    @classmethod
    def open(cls, pid, exe_path, save_folder, start_days=None) -> GameClock: ...
    def days_since_start(self) -> int | None: ...    # None while the date cannot be read yet
    def close(self) -> None: ...

# capture.py
def add_arguments(parser) -> None: ...
def run(args) -> int: ...                  # 0 logs collected; 1 stopped, or the game exited before the dump
def capture(plan: Plan, env: Environment) -> int: ...   # env holds the game, clock, operator and time; tests fake it
```

`capture` writes its folder (`--out`, default `captures/<YYYY-MM-DD_HHMM>`): `backup/` (the user's files as they
were), `dlc_load.json` (the mod list used), `logs/` (the two profiler logs) and `capture.json` (save, mod list,
days requested and measured, clock source, start and end times, game executable hash, hashes of the backed-up
files, restore result, new files in the save folder). The index has one kind per folder directly under `common/` (`decisions`, `scripted_triggers`, `pop_jobs`...),
holding the top-level keys of every `.txt` file at any depth below it, plus the `key = ...` field of top-level
blocks (template folders name their blocks by type), and the kinds `event` (ids in `events/`) and `namespace`.

`report.json` holds: `capture` (log paths, total ms, logged total ms, days, ms per day), `totals_check`,
`profiler_anomalies`, `mods` (each with own-code and entry-point ms, share, and its costliest entry points and
scripts), `unattributed` (ms both ways, by category, top entry points), `entry_points` and `scripts` (top N, with
owner, other definers, confidence, truncated and timed-apart markers, ms, hits, ms per hit), `categories` and
`index_warnings`. `report.md` shows the same in the sections Totals check, Mods by own code, Costliest entries per
mod, Top entry points, Top scripts, Categories, Unattributed and Index warnings.

The memory clock reads the date only for an executable whose
hash is listed; any other build uses autosaves, which lag the game by up to one autosave interval. Without an
interactive terminal the operator signals "profiler started" by creating the file `started` in the capture folder;
the end is signalled by the game itself, when both logs are rewritten and stop growing.

## Commands

```text
python -m msp analyze [--logs DIR] [--dlc-load FILE] [--documents DIR] [--game DIR] [--days N] [--out DIR] [--top N]
python -m msp capture --save PATH --days N [--dlc-load FILE] [--out DIR] [--no-analyze]
```

- `analyze` reads the two logs (default: the user's `logs` folder), builds the mod index (default: the user's current
  `dlc_load.json`), and writes `report.md` and `report.json` to `--out` (default `out/<timestamp>`). `--days` is the
  game days the capture covered; with it the report adds milliseconds per game day.
- `capture` is guided: it backs up the user's files, points the mod list and the main menu's Continue at the given
  save, starts the game, tells the person (or assistant) when to type `script_profiler`, watches the game for `--days`
  game days, tells them to type it again, copies the logs into the capture folder, restores the user's files, and runs
  `analyze` (unless `--no-analyze`) through `cli.main(argv)`. It never sends keystrokes or clicks itself.
- `cli.py` owns argument parsing for `analyze`; `capture.py` exposes `add_arguments(parser)` and `run(args) -> int`,
  and `cli.py` wires them in.

## What the game writes (Stellaris 4.6, checked on a 61-mod game)

- The command works in a normal game (no debug mode). The console warns that debug commands disable achievements for
  that game. The console key depends on the keyboard layout (on a Brazilian ABNT keyboard it is the apostrophe key).
- `script_profiling_summary.log`: a line `[hh:mm:ss][pdx_profiling.cpp:NNN]: Node, Total Time, Hits`, a blank line,
  then one row per **entry point**: `%-100.100s %13.3fms %6u`, sorted by total time, highest first.
- `script_profiling.log`: a header line (`Root %  Parent %  Other %  Total T  Average  Hits`; the Average column is
  in the header only), then a forest. Each line is `%-100.100s %10.2f%% %10.2f%% %10.2f%% %13.3fms %6u`. The name is
  indented two spaces per depth. Roots are the same entry points as the summary. "Other %" is the share of the node's
  time not spent in its children, so self time = total × Other % / 100. A ruler of dashes ends the file.
- The name column is exactly 100 bytes, so it is read by position; a number too wide for its column pushes the
  later fields right (`-1038041.96%`), so the numbers are read as the whitespace-separated fields after it.
- Some nodes have an empty name, so their depth cannot be read from indentation; their Parent % says which ancestor
  they sit under. Some levels are left out: a node can be printed two levels below its nearest printed ancestor.
- The profiler times some nested nodes apart from their parent: the child logs far more time and hits than the
  parent and root (an ethic's `pop_attraction` root with a few hits over scripted triggers with a hundred thousand),
  and the parent's Other % is negative.
- Nested game rules print as `CGameRules::<snake_case_rule>.Evaluate`; the root form is CamelCase.
- Entry point names are `<category>.<key>.<field...>`:
  `decision.decision_banish.potential`, `event.acot_orbital_defense_events.1.immediate.effect`,
  `megastructure.habitat_central_complex.ai_weight`, `job.<job>.<field>`, `component_template.<key>...`;
  bare names are on_actions (`on_damage_taken`); `CGameRules::IsTerraformingCandidate` style names are engine rules
  that run script. Event keys contain a dot themselves (`<namespace>.<number>`).
- Tree children are trigger and effect names: built-ins (`or`, `none`, `always`, `is_planet_class`) and **scripted
  triggers, effects and values** defined by mods (`giga_is_desert`, `pd_is_desert`). The time a scripted trigger
  spends belongs to the mod that defines it, even when a base-game entry point called it. Children can also be
  `<category>.<key>...` names (an on_action's events, opinion modifiers, script values) and nested game rules.

## Two ways to charge time to mods

1. **By entry point**: each root's total time goes to the mod that defines the root's object (the decision, the
   event, the megastructure). Answers "whose content runs".
2. **By own code**: each tree node's self time goes to the nearest node, itself or an ancestor, that a mod defines
   (a scripted trigger, effect or value, or the root's object). Answers "whose script burns the time". The two
   totals are equal; only the split differs.

A negative logged self time (a node timed apart beneath it) counts as zero, and every total is the sum of the self
times beneath it. Where nothing was timed apart this equals the logged total up to the rounding of the printed
percentages; where something was, the child's time is real script time the root's total missed, so the report's
total is larger than the logged one and says by how much. The totals check confirms both views agree, that roots
with nothing timed apart add up to their logged totals, and that the summary log matches the tree.

## Rules

- **Read-only on the game.** No injection and no writes to the game folder. The clock reader opens the game process
  for reading only.
- **The user's files come back.** A capture backs up `dlc_load.json`, `continue_game.json` and `settings.txt`, checks
  the copies by hash, and restores and re-checks them at the end, even after an error or Ctrl+C. New saves the game
  wrote during the capture are listed, not deleted.
- **Missing is not zero.** A node that cannot be attributed is reported as unattributed with its time, never dropped.
- **Last read wins**, as in the game, for duplicate keys: the game reads a folder's files from every mod merged and
  sorted by path, and a mod's file replaces an earlier mod's file at the same path (whose definitions then do not
  exist). So the winner is the last definition in that order, not the last-loaded mod. The report names the
  overridden mods too.
- **on_actions merge**: every definer's events run. By entry point an on_action goes to the base game if it defines
  it, else to its first definer; the others are listed as also hooking it. By own code the events under it go to
  their own owners as usual.
- **Engine code goes to the base game.** `X::Y` roots, and game rules no script file defines, are charged to the
  base game by entry point (confidence `engine`); by own code the scripts under them still go to their owners.
- **No invented numbers in docs.** Docs point at the report; they don't copy figures.
