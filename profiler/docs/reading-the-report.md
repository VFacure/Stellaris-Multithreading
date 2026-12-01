# Reading the report

`analyze` writes two files with the same content: `report.md` for people and `report.json` for programs. This page
explains each section of `report.md` in order, and the matching keys in `report.json`. It holds no measured
figures; those are in your report.

## Where the numbers come from

Stellaris's script profiler writes two logs:

- `script_profiling_summary.log`: one row per **entry point**, the place where the game starts running a piece of
  script, with its total time and hits.
- `script_profiling.log`: the same entry points as roots of a tree. Under each root are the triggers and effects it
  ran, and under those, what they ran in turn. Each line has a total time, hits, and an "Other %", the share of the
  line's time not spent in its children. That share gives each line's **self time**.

The tool reads both, finds which mod defines each name, and charges the time to mods. Every total in the report is
a sum of self times.

## Entry points and categories

An entry point name has the form `<category>.<key>.<field>`, for example:

- `decision.decision_banish.potential`: the `potential` check of the decision `decision_banish`;
- `event.<namespace>.<number>.immediate.effect`: the `immediate` block of an event;
- `megastructure.<key>.ai_weight`, `job.<job>.<field>`, `ethic.<ethic>.pop_attraction`.

A bare name such as `on_damage_taken` is an on_action. Names like `CGameRules::IsTerraformingCandidate` are engine
code that runs script.

The **category** is the first part of the name: decision, event, ethic, megastructure, job and so on.

## By own code and by entry point

The report charges time to mods two ways. Both add up to the same total; only the split differs.

**By own code** gives each line's self time to the nearest line, itself or an ancestor, that some mod defines: a
scripted trigger, scripted effect or script value, or else the entry point's object. Built-in triggers such as `or`,
`always` or `is_planet_class` belong to nobody, so their time goes up to the nearest defined line above them. It
answers "whose script burns the time". The report ranks mods this way.

**By entry point** gives each entry point's whole time to the mod that defines its object: the decision, the event,
the ethic. It answers "whose content runs".

### An example

The base game defines the decision `decision_banish`. Its `potential` check calls the base game's scripted trigger
`habitable_planet`. In a game with Gigastructural Engineering and Planetary Diversity, those mods add planet classes,
and `habitable_planet` ends up calling their scripted triggers: Gigastructural Engineering's `giga_is_*` triggers and
Planetary Diversity's `pd_is_*` triggers. In that game, most of the time under this entry point is spent inside those
triggers.

- **By entry point**, all of `decision.decision_banish.potential` is the base game's time, because the base game
  defines the decision.
- **By own code**, the self time inside `giga_is_*` goes to Gigastructural Engineering, the self time inside `pd_is_*`
  goes to Planetary Diversity, and only what is left in the decision and in `habitable_planet` itself stays with the
  base game.

So a mod can rank low by entry point and high by own code. That usually means its scripted triggers or effects run
inside other content, often base-game checks that run for every planet or every empire. The reverse also happens: a
mod's content can rank high by entry point while most of the time is spent in the base game's triggers it calls.
Own code is the better guide to whose script costs time; entry point is the better guide to which content sets it
off.

## The opening lines

Before the first section, the report states the total script time it counted, how many entry points there were, the
total the logs themselves add up to (when the two differ, see Profiler anomalies below), the game days and the time
per game day (when `--days` was given), and the unattributed time with its share.

In `report.json` this is `capture`: the log and folder paths used, `total_ms`, `logged_total_ms`, `days` and
`ms_per_day`.

## Totals check

One line that says "Passed" or not, with the figures it compared:

- by entry point and by own code give the same total;
- entry points the profiler timed normally add up to their logged totals, within a small tolerance for the
  rounding of the printed percentages;
- the summary log and the tree log hold the same entry points and the same total.

If the check did not pass, do not trust the split between mods; analyze again and report the problem with the tool.

### Profiler anomalies

The line under the check counts the nodes that logged **less** time than the scripts under them, and how much of
their children's time is counted. Most likely the game ran that work on several threads, so the children's times add
up across threads while the parent's does not. The children's time is real script time that the parent's total
missed, so the report counts it: a self time below zero counts as zero, and each total is the sum of the self times
beneath it. That is why the report's total can be larger than the total in the logs; the report states both.

Entry points above such nodes are marked `[+]`. Their ms per hit is left blank, because their time and their hits
no longer describe the same thing.

In `report.json`: `totals_check` and `profiler_anomalies`.

## Mods by own code

One row per mod that has any time, the base game included, ranked by own-code time:

| Column | Meaning |
|---|---|
| # | Rank by own code. |
| Mod | The mod's name. The base game is listed as a mod. |
| Workshop id | The Steam Workshop id, if the mod has one. |
| Own code ms | Time spent in this mod's own scripts and content. |
| Share | That time as a share of the report's total. |
| Own code ms/day | Own code ms per game day, when `--days` was given. |
| Entry point ms | Time of the entry points this mod defines, wherever their scripts come from. |

Compare the two time columns: see the example above for why they differ.

In `report.json`: `mods`, with `own_code_ms`, `entry_point_ms`, `own_code_share` and `own_code_ms_per_day`.

## Costliest entries per mod

For each mod, its costliest entry points and scripts, with time and hits. Entry points are the full
`<category>.<key>.<field>` names; scripts are bare names such as `giga_is_desert`. These are the names to quote when
you report a problem to a mod author.

In `report.json`: each mod's `costliest_entry_points` and `costliest_scripts`.

## Top entry points

The costliest entry points overall:

| Column | Meaning |
|---|---|
| Entry point | The name, with `[cut]` or `[+]` markers (below). |
| Owner | The mod charged by entry point. |
| Others | Other mods that define the same thing: "overridden" or "also hooked by" (see Overrides). |
| Confidence | How the owner was found (see Confidence). |
| ms | Time counted for the entry point. |
| Hits | How many times it ran. |
| ms/hit | ms divided by hits; blank for `[+]` rows. |

In `report.json`: `entry_points`, which also holds `logged_ms` (the time the log printed), `timed_apart` (the `[+]`
marker), `truncated` (the `[cut]` marker) and `ms_per_day`.

## Top scripts

The costliest scripted triggers, effects and values overall, by own-code time:

| Column | Meaning |
|---|---|
| Script | The script's name. |
| Kind | The folder that defines it, such as `scripted_triggers` or `script_values`. |
| Owner | The mod that defines it (the winning definition). |
| Confidence | How the owner was found. |
| Own ms | Self time charged to this script across every place it ran. |
| Hits | How many times it ran, summed over those places. |

A script runs under many entry points, so its time is summed over all of them. `report.json` (`scripts`) also
counts the places it was seen.

## Categories

Time per entry point category, with the number of entry points and the share of the total. It shows whether the
cost is in events, in decisions, in ethics' pop attraction, in AI weights or elsewhere.

In `report.json`: `categories`.

## Unattributed

Time the tool could not charge to any mod, by own code and by entry point, followed by the entry points with no
definition, grouped by category. This time is never dropped and never counted as zero. Common causes:

- The mod list given to `analyze` is not the one that was active when the logs were written.
- A mod's files were not found; the index warnings name it.
- The game cut the name at 100 characters and no definition matched what was left.
- The content is defined somewhere the tool does not index.

If the unattributed share is large, the ranking of the rest is incomplete. Fix the cause and analyze again.

In `report.json`: `unattributed`, with `own_code_ms`, `entry_point_ms`, `own_code_share`, `categories` and
`entry_points`.

## Index warnings

Problems met while indexing the mods, such as a mod folder that does not exist or a file that cannot be read, or
"None.". Each warning is a mod whose time may be unattributed.

In `report.json`: `index_warnings`.

## Markers

| Marker | Meaning |
|---|---|
| `[cut]` | The game writes at most 100 characters of each name, and this one filled the column, so it may be cut. The tool matched it by the part that is left. |
| `[+]` | The profiler logged less time for this entry point than for the scripts under it. The report counts the scripts' time, and leaves ms/hit blank. |

## Hits and ms per hit

- **Hits**: how many times the line ran during the span.
- **ms per hit**: time divided by hits.

Together they tell why a line is costly. Many hits with a small cost each means it runs very often: a check made for
every planet, pop or ship, or a frequent pulse. Few hits with a large cost each means each run is expensive: a big
loop or a search over the whole galaxy. The fixes differ, so this is worth passing on to a mod author.

## Milliseconds per game day

When `analyze` is given `--days N`, the report also divides time by the game days measured. That makes two captures
of different lengths comparable. The profiler's own overhead is included, so these figures are higher than the
script cost in a normal game. Compare them between mods and between captures, not against an unprofiled game.

## Confidence

| Value | Meaning |
|---|---|
| `exact` | The name matched a definition by its key. |
| `prefix` | The name was cut at 100 characters and matched by what was left. |
| `engine` | Engine code (`CGameRules::...` and other `X::Y` names, and game rules no script file defines), charged to the base game by entry point. The scripts under it still go to their own owners by own code. |
| `none` | No match; the time is unattributed. |

## Overrides

When several mods define the same thing, the game keeps one definition. It reads each folder's files from all mods
together, sorted by file path, and the last definition read wins. A mod's file at the same path as an earlier mod's
file replaces that file entirely. The tool follows the same read order, so the owner is the definition the game
actually uses, which is not always the last mod in the load order. The other definers are listed as "overridden".

on_actions are different: they merge, and every definer's events run. By entry point an on_action goes to the base
game if it defines it, else to its first definer; the others are listed as "also hooked by". By own code, the events
under it go to their own owners.

An override is not a fault: compatibility patches work this way. It is worth a look when a costly entry point
belongs to a mod that overrides another, or when two large mods override each other's content and a compatibility
patch might exist.

## What the report does not cover

- Only script time. Rendering, pathfinding and other engine work are not in the logs.
- The profiler's overhead inflates every figure.
- One save and one span. Another save or game stage can rank mods differently.
