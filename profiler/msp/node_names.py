"""Turn a profiler node's text into a NodeRef: what kind of thing it names, and the key to look it up by.

The profiler prints three shapes of name:

- `<category>.<key>.<field...>`: an object the game evaluates (`decision.decision_banish.potential`). Events are
  `event.<namespace>.<number>.<field...>`, so their key spans two parts. These appear as roots (entry points) and
  sometimes nested inside other nodes.
- `Class::Rule`: an engine rule that runs script. `CGameRules::<Rule>` evaluates a rule from common/game_rules, printed
  in CamelCase at the root and as `CGameRules::<snake_case>.<field>` when nested.
- A bare identifier: an on_action at the root; inside the tree, a trigger, effect or script value, either a built-in
  (`or`, `is_planet_class`) or a scripted one defined in common/.

The index stores definitions by the name of the common/ folder they come from, so this module also says which
folders to search for each NodeRef.
"""

from __future__ import annotations

import re
from dataclasses import dataclass

from msp.mod_index import EVENT_KIND

# Profiler categories whose definitions live in a common/ folder that is not `<category>`, `<category>s` or
# `<category>_types`. Each was checked against the folder holding the keys the profiler prints. Several categories
# name things kept in a subfolder (governments/civics, technology/tier) or defined by another object (a component
# template's triggered modifiers), so the folder is the one that holds the key, not one named like the category.
CATEGORY_FOLDERS: dict[str, tuple[str, ...]] = {
    "job": ("pop_jobs",),
    "pop_group": ("pop_categories",),
    "pop_category": ("pop_categories",),
    "policy_group": ("policies",),
    "economic_category": ("economic_categories",),
    "resource_table": ("economic_categories",),
    "arc_site": ("archaeological_site_types",),
    "army_type": ("armies",),
    "galcom_resolution": ("resolutions",),
    "galactic_focus": ("galactic_focuses",),
    "civic": ("governments",),
    "origin": ("governments",),
    "councilor": ("governments",),
    "technology_category": ("technology",),
    "tech_tier": ("technology",),
    "ai_zones": ("zones",),
    "triggered_ship_modifiers": ("component_templates",),
    "triggered_ship_design_modifiers": ("component_templates",),
    "starbase_component": ("starbase_buildings",),
    "starbase_building_or_module": ("starbase_buildings", "starbase_modules"),
}

ON_ACTIONS = "on_actions"
GAME_RULES = "game_rules"
# A bare name inside the tree is looked up as each of these, in this order; built-ins match none of them.
SCRIPT_FOLDERS = ("scripted_triggers", "scripted_effects", "script_values")
GAME_RULES_CLASS = "CGameRules"

_EVENT = re.compile(r"event\.([^.]+\.\d+)(?:\.(.*))?$", re.DOTALL)
_CAMEL_WORD = re.compile(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])")


@dataclass(frozen=True)
class NodeRef:
    kind: str  # "object", "event", "on_action", "script_name", "game_rule", "engine" or "unknown"
    category: str | None  # the profiler's category for "object" and "event" names (decision, job, event...)
    key: str | None  # object key, event id, on_action name, script name or game rule name
    field: str | None  # what follows the key (potential, ai_weight, immediate.effect...), if anything
    truncated: bool  # the game cut the name and the key itself may be incomplete


def classify(name: str, *, root: bool, truncated: bool = False) -> NodeRef:
    """What `name` refers to. `root` says whether the node is an entry point; `truncated` whether its column was full."""
    if not name.strip():
        return NodeRef("unknown", None, None, None, False)
    if "::" in name:
        return _engine(name, truncated)
    if "." not in name:
        return NodeRef("on_action" if root else "script_name", None, name, None, truncated)
    if name.startswith("event."):
        match = _EVENT.match(name)
        if match:
            field = match.group(2)
            return NodeRef("event", "event", match.group(1), field, truncated and field is None)
        return NodeRef("unknown", "event", None, None, truncated)
    category, key, *rest = name.split(".", 2)
    field = rest[0] if rest else None
    return NodeRef("object", category, key, field, truncated and field is None)


def lookup_folders(ref: NodeRef) -> tuple[str, ...]:
    """The index kinds to search for `ref`, most likely first; empty when nothing defines it in script."""
    if ref.kind == "object":
        if ref.category in CATEGORY_FOLDERS:
            return CATEGORY_FOLDERS[ref.category]
        return (ref.category, f"{ref.category}s", f"{ref.category}_types")
    return {
        "event": (EVENT_KIND,),
        "on_action": (ON_ACTIONS,),
        "script_name": SCRIPT_FOLDERS,
        "game_rule": (GAME_RULES,),
    }.get(ref.kind, ())


def _engine(name: str, truncated: bool) -> NodeRef:
    """`CGameRules::Rule` names a game rule (snake_case in common/game_rules); any other `X::Y` is engine code."""
    owner, _, rule = name.partition("::")
    if owner != GAME_RULES_CLASS or not rule:
        return NodeRef("engine", None, name, None, truncated)
    rule, _, field = rule.partition(".")
    return NodeRef("game_rule", None, _CAMEL_WORD.sub("_", rule).lower(), field or None, truncated and not field)
