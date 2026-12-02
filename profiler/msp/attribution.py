"""Join a NodeRef to the mod index: which mod owns the thing a profiler node names.

Ownership follows the game's own loading rules:

- For most kinds the last-loaded definer replaces the others, so it owns the node and the others are overridden.
- on_actions merge: every definer's events run. The base game owns the on_action if it defines it, else the first
  definer; every other definer is listed as also hooking it.
- Engine code (`X::Y` names, and game rules no script file defines) belongs to the base game.
"""

from __future__ import annotations

from dataclasses import dataclass

from msp.mod_index import Definition, Mod, ModIndex
from msp.node_names import NodeRef, lookup_folders

EXACT = "exact"  # the key matched a definition
PREFIX = "prefix"  # the game cut the name; the owner is the last-loaded definer of a key starting with what is left
ENGINE = "engine"  # engine code, charged to the base game
NONE = "none"  # no definition matched


@dataclass(frozen=True)
class Attribution:
    owner: Mod | None  # the mod charged with the node, None if not found
    others: tuple[Mod, ...]  # the other definers, in load order
    confidence: str  # "exact", "prefix", "engine" or "none"
    folder: str | None = None  # the index kind the definition was found in (scripted_triggers, decisions...)
    merged: bool = False  # the others also hook it (on_actions) rather than being overridden


def attribute(ref: NodeRef, index: ModIndex) -> Attribution:
    if ref.key is not None:
        for folder in lookup_folders(ref):
            if ref.truncated:
                definitions, confidence = index.by_prefix(folder, ref.key), PREFIX
            else:
                definitions, confidence = index.definitions(folder, ref.key), EXACT
            if definitions:
                return _owned(definitions, confidence, folder, merged=ref.kind == "on_action")
    if ref.kind in ("engine", "game_rule"):
        base = _base_game(index)
        if base is not None:
            return Attribution(base, (), ENGINE)
    return Attribution(None, (), NONE)


def _owned(definitions: list[Definition], confidence: str, folder: str, merged: bool) -> Attribution:
    mods = _distinct(d.mod for d in definitions)
    if merged:
        base = [mod for mod in mods if mod.position < 0]
        owner = base[0] if base else mods[0]
    else:
        # The last definition read wins. Not mods[-1]: a mod that defines the key both before and after another mod is
        # listed once, at its first definition, so the distinct list can end with a mod the game does not keep.
        owner = definitions[-1].mod
    return Attribution(owner, tuple(mod for mod in mods if mod != owner), confidence, folder, merged)


def _distinct(mods) -> list[Mod]:
    seen: dict[Mod, None] = {}
    for mod in mods:
        seen.setdefault(mod, None)
    return list(seen)


def _base_game(index: ModIndex) -> Mod | None:
    return next((mod for mod in index.mods if mod.position < 0), None)
