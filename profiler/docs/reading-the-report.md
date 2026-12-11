# Reading the report

`analyze` writes `report.md` for people and `report.json`, with the same content, for programs. This page goes
through `report.md` in order; the `report.json` keys are at the end. Your figures are in your report, not here.

The report covers script time only, with the profiler's own overhead included, for one save over the days you
measured. Rendering, pathfinding and other engine work aren't in it, and another save or game stage can rank mods
differently.

## Where the numbers come from

The game's script profiler writes two logs:

- `script_profiling_summary.log`: one row per entry point (where the game starts running a piece of script), with its
  time and hits.
- `script_profiling.log`: the same entry points as roots of a tree, with the triggers and effects they ran beneath
  them. Each line's "Other %" is the share of its time not spent in its children, which gives its self time.

Every total in the report is a sum of self times.

## Entry points and categories

An entry point is named `<category>.<key>.<field>`: `decision.decision_banish.potential` is the `potential` check of
the decision `decision_banish`, and `event.<namespace>.<number>.immediate.effect` is an event's `immediate` block. A
bare name like `on_damage_taken` is an on_action, and `CGameRules::IsTerraformingCandidate` is engine code that runs
script. The category is the first part: decision, event, ethic, megastructure and so on.

## Own code and entry point

The report charges time to mods two ways. Both add up to the same total.

- By own code, each line's self time goes to the nearest line, itself or above it, that some mod defines: a scripted
  trigger, effect or value, or else the entry point's object. Built-ins like `or` or `is_planet_class` belong to
  nobody, so their time goes up the tree. This shows whose script burns the time, and mods are ranked this way.
- By entry point, each entry point's whole time goes to the mod that defines it. This shows whose content sets the
  work off.

For example, the base game's `decision_banish` has a `potential` check that calls the base game's scripted trigger
`habitable_planet`. With Gigastructural Engineering and Planetary Diversity installed, that trigger calls their
`giga_is_*` and `pd_is_*` triggers, and most of the time is spent there. By entry point it's all the base game's. By
own code, most of it goes to those two mods.

So a mod can rank low by entry point and high by own code: its triggers or effects run inside other content, often
base-game checks made for every planet or empire. The reverse happens too.

## Opening lines and totals check

The report opens with the total script time, the number of entry points, the total the logs add up to, the days and
time per day (with `--days`), and the unattributed share.

The totals check says "Passed" when own code and entry point give the same total, entry points add up to their
logged totals (allowing for rounding), and the two logs agree. If it didn't pass, don't trust the split between mods:
analyze again and report the problem with the tool.

Below it, profiler anomalies counts lines that logged less time than the scripts under them, most likely because the
game ran that work on several threads. The report counts that child time, so its total can be higher than the logs';
both are shown. Entry points above such lines are marked `[+]` and get no ms per hit.

## Mods

Mods by own code has one row per mod with any time, the base game included: Workshop id, own code ms and its share,
ms per day (with `--days`), and entry point ms.

Costliest entries per mod lists each mod's most expensive entry points and scripts (bare names like
`giga_is_desert`), with time and hits. Quote these when you report a problem to a mod author.

## Top entry points and top scripts

The costliest entry points, each with its owner, any other mods that define it ("overridden" or "also hooked by", see
Overrides), confidence, ms, hits and ms per hit. Then the costliest scripted triggers, effects and values by own code,
summed over everywhere they ran, with the folder that defines them and the mod whose definition wins.

`[cut]` after a name means the game cut it at 100 characters and it was matched by what's left. `[+]` is explained
under the totals check. Confidence says how the owner was found:

| Value | Meaning |
|---|---|
| `exact` | Matched a definition by its key. |
| `prefix` | Cut at 100 characters and matched by what's left. |
| `engine` | Engine code (`X::Y` names, and game rules no script defines), charged to the base game by entry point. Scripts under it still go to their owners by own code. |
| `none` | No match; the time is unattributed. |

## Categories, unattributed and index warnings

Categories shows time per category, so you can see whether the cost is in events, decisions, pop attraction, AI
weights or elsewhere.

Unattributed is time no mod could be charged for, with the entry points that matched nothing. It's never dropped.
Usual causes: a different mod list from the one used in the capture, mod files that weren't found, a cut name that
matched nothing, or content in a place the tool doesn't index. If it's large, the ranking is incomplete: fix the cause
and analyze again.

Index warnings name mods the tool couldn't find or read, or say "None.". Their time may be unattributed.

## Hits and ms per day

Many cheap hits means a line runs very often, like a check for every planet or pop. Few expensive hits means each run
is heavy, like a galaxy-wide search. The fixes differ, so pass this on to the mod author.

With `--days N`, times are also given per game day, so captures of different lengths compare. Compare between mods
and captures, not with an unprofiled game.

## Overrides

When several mods define the same thing, the game keeps the last definition it reads. It reads each folder's files
from all mods together, sorted by path, and a file at the same path as an earlier mod's replaces it. The tool reads in
the same order, so the owner is the definition the game really uses, which isn't always the last mod in the load
order. The others are listed as "overridden".

on_actions merge instead, and every definer's events run. By entry point an on_action goes to the base game if it
defines it, else to its first definer, and the others are "also hooked by".

Overrides are how compatibility patches work, so they aren't faults. They're worth a look when a costly entry point
belongs to a mod that overrides another, or when two big mods override each other.

## report.json

| Section | Keys |
|---|---|
| Opening lines | `capture`: log and folder paths, `total_ms`, `logged_total_ms`, `days`, `ms_per_day` |
| Totals check | `totals_check`, `profiler_anomalies` |
| Mods | `mods`: `own_code_ms`, `entry_point_ms`, `own_code_share`, `own_code_ms_per_day`, `costliest_entry_points`, `costliest_scripts` |
| Top entry points | `entry_points`, with `logged_ms`, `timed_apart` (`[+]`), `truncated` (`[cut]`) and `ms_per_day` |
| Top scripts | `scripts`, with the number of places each was seen |
| Categories | `categories` |
| Unattributed | `unattributed`: `own_code_ms`, `entry_point_ms`, `own_code_share`, `categories`, `entry_points` |
| Index warnings | `index_warnings` |
