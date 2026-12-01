"""Names the mod of every event in Stellaris Multithreading's script watch log (`stellaris_mt_script.log`).

The extension times every event's trigger checks and runs in game and writes the costliest per game day by event id.
It reads no mod files, so its rows carry no mod; this adds each event's mod and Workshop id from the playset, with the
same index and ownership rules as `analyze` (the last definition the game reads owns the event).
"""

from __future__ import annotations

import re

from msp.attribution import attribute
from msp.mod_index import ModIndex
from msp.node_names import NodeRef

# A ranked row: "   1. pirate.48   12 runs/day   1.84 ms/day (trigger 0.02 ms, run 1.82 ms)".
ROW = re.compile(r"^(\s+\d+\.\s+)(\S+)(\s.*\))$")
HINT = "python -m msp script-watch"
NOT_KNOWN = "(mod not known)"


def owner_of(event_id: str, index: ModIndex) -> str:
    """The mod that owns an event id, with its Workshop id, or NOT_KNOWN."""
    attribution = attribute(NodeRef("event", "event", event_id, "trigger", False), index)
    mod = attribution.owner
    if mod is None:
        return NOT_KNOWN
    return f"{mod.name} [{mod.remote_id}]" if mod.remote_id else mod.name


def annotate(text: str, index: ModIndex) -> str:
    """The log with each ranked row's mod appended, and the extension's hint to run this dropped."""
    owners: dict[str, str] = {}
    out = []
    for line in text.splitlines():
        if HINT in line:
            continue
        row = ROW.match(line)
        if row and row.group(2) != "(unnamed)":
            event_id = row.group(2)
            if event_id not in owners:
                owners[event_id] = owner_of(event_id, index)
            line = f"{line}  {owners[event_id]}"
        out.append(line)
    return "\n".join(out) + ("\n" if out else "")
