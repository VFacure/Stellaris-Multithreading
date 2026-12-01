"""Parse the two files the game's script profiler writes into plain records. Knows nothing about mods.

Both files print each row as a 100-character name column (`%-100.100s`) followed by numeric fields. The name is
therefore read as the first 100 bytes of the line and the numbers as whitespace-separated fields after it: a name may
hold spaces, and a number too wide for its column pushes the fields right (the game prints percentages such as
-1038041.96%), so neither splitting the name nor fixed numeric columns would be safe.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

NAME_WIDTH = 100
INDENT = 2  # spaces per tree depth


@dataclass(frozen=True)
class TreeNode:
    name: str  # the node text, stripped of its indentation; may be cut at 100 characters by the game
    depth: int  # 0 for a root
    root_pct: float | None  # None when the game printed something that is not a number (nan, inf)
    parent_pct: float | None
    other_pct: float | None
    total_ms: float
    hits: int
    parent: int | None  # index of the parent in the returned list
    self_ms: float  # time not spent in children: total_ms * other_pct / 100
    truncated: bool  # the name filled its column, so the game may have cut it


@dataclass(frozen=True)
class SummaryRow:
    name: str
    total_ms: float
    hits: int
    truncated: bool


def parse_tree(path) -> list[TreeNode]:
    """Read script_profiling.log: a forest of nodes, parents listed before their children."""
    rows = _data_rows(path, fields=5)
    nodes: list[TreeNode] = []
    # The current ancestors as (depth, index). The game sometimes leaves out a level (a node is printed two levels
    # below its nearest printed ancestor), so a node's parent is the closest shallower node, not the one at depth - 1.
    stack: list[tuple[int, int]] = []
    for i, (column, fields) in enumerate(rows):
        root_pct, parent_pct, other_pct = (_percent(value) for value in fields[:3])
        total_ms = _milliseconds(fields[3])
        name = column.strip()
        if name:
            depth = (len(column) - len(column.lstrip(" "))) // INDENT
        else:
            # A node with an empty name has no indentation to read, so place it under the ancestor whose time
            # matches its Parent %.
            depth = _depth_of_unnamed(nodes, stack, total_ms, parent_pct, _next_named_depth(rows, i))
        while stack and stack[-1][0] >= depth:
            stack.pop()
        parent = stack[-1][1] if stack else None
        if other_pct is not None:
            self_ms = total_ms * other_pct / 100
        else:
            # Without Other %, self time is what the children do not account for; it is fixed up once they are read.
            self_ms = total_ms
        nodes.append(
            TreeNode(
                name=name,
                depth=depth,
                root_pct=root_pct,
                parent_pct=parent_pct,
                other_pct=other_pct,
                total_ms=total_ms,
                hits=_hits(fields[4]),
                parent=parent,
                self_ms=self_ms,
                truncated=len(column.rstrip(" ")) >= NAME_WIDTH,
            )
        )
        stack.append((depth, len(nodes) - 1))
    return _subtract_children_where_other_is_missing(nodes)


def parse_summary(path) -> list[SummaryRow]:
    """Read script_profiling_summary.log: one row per entry point."""
    return [
        SummaryRow(column.strip(), _milliseconds(fields[0]), _hits(fields[1]), len(column.rstrip(" ")) >= NAME_WIDTH)
        for column, fields in _data_rows(path, fields=2)
    ]


def _data_rows(path, fields: int) -> list[tuple[str, list[str]]]:
    """(name column, numeric fields) of every data row.

    Header lines (with or without the game's timestamp prefix) come before the first data row, a ruler or a line the
    game was still writing comes after the last one, and blank lines can be anywhere; all of those are skipped. A line
    that is none of these is an error, so a format change is reported rather than read as wrong numbers.
    """
    rows: list[tuple[str, list[str]]] = []
    rejected: list[tuple[int, str]] = []
    # The column is 100 bytes, not characters, so split the raw bytes before decoding.
    for number, line in enumerate(Path(path).read_bytes().splitlines(), start=1):
        if not line.strip():
            continue
        tail = line[NAME_WIDTH:].decode("ascii", errors="replace").split()
        if len(line) > NAME_WIDTH and len(tail) == fields and _numeric(tail):
            if rejected and rows:
                bad_number, bad_line = rejected[0]
                raise ValueError(f"{path}: line {bad_number} is not a profiler row: {bad_line[:120]!r}")
            rejected.clear()
            rows.append((line[:NAME_WIDTH].decode("utf-8", errors="replace"), tail))
        else:
            rejected.append((number, line))
    return rows


def _numeric(tail: list[str]) -> bool:
    """The last field is the hit count and the one before it ends in "ms"; the rest are percentages."""
    return tail[-1].isdigit() and tail[-2].endswith("ms") and all(value.endswith("%") for value in tail[:-2])


def _percent(value: str) -> float | None:
    try:
        number = float(value[:-1])
    except ValueError:
        return None
    return number if number == number and abs(number) != float("inf") else None


def _milliseconds(value: str) -> float:
    return float(value[:-2])


def _hits(value: str) -> int:
    return int(value)


def _next_named_depth(rows, i: int) -> int | None:
    for j in range(i + 1, len(rows)):
        column = rows[j][0]
        if column.strip():
            return (len(column) - len(column.lstrip(" "))) // INDENT
    return None


def _depth_of_unnamed(nodes, stack, total_ms, parent_pct, next_depth) -> int:
    """The depth of a node whose name is empty: one below the ancestor its Parent % points at.

    It can sit under any current ancestor, but no higher than one level above the next named row (which must be its
    child or a node beside it). Among those, the ancestor whose total times Parent % gives this node's total wins;
    without a usable Parent % it goes under the deepest candidate, the most common place in real logs.
    """
    if not stack:
        return 0
    lowest = 0 if next_depth is None else next_depth - 2
    candidates = [entry for entry in stack if entry[0] >= lowest] or stack[-1:]
    if not parent_pct:
        return candidates[-1][0] + 1
    best = min(
        reversed(candidates),
        key=lambda entry: abs(nodes[entry[1]].total_ms * parent_pct / 100 - total_ms),
    )
    return best[0] + 1


def _subtract_children_where_other_is_missing(nodes: list[TreeNode]) -> list[TreeNode]:
    missing = {i for i, node in enumerate(nodes) if node.other_pct is None}
    if not missing:
        return nodes
    children_ms = dict.fromkeys(missing, 0.0)
    for node in nodes:
        if node.parent in children_ms:
            children_ms[node.parent] += node.total_ms
    for i in missing:
        node = nodes[i]
        nodes[i] = TreeNode(**{**vars(node), "self_ms": node.total_ms - children_ms[i]})
    return nodes
