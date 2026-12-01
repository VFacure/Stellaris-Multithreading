"""Charge profiler time to mods two ways and write the result as JSON and Markdown.

By entry point: each root's total goes to the owner of the root's object.
By own code: each node's self time goes to the nearest node, itself or an ancestor, that resolves to a definition;
a root that resolves to nothing takes its subtree's unresolved time to "Unattributed".

The profiler sometimes times a nested node apart from its parent: the child reports more time and far more hits than
the parent, and the parent's self time comes out negative. That time is real script time the root's total missed,
so a negative self time counts as zero and every total is the sum of the self times beneath it. Where the profiler is
consistent this equals the logged total up to the rounding of the printed percentages; the report checks both.
"""

from __future__ import annotations

import json
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path

from msp.attribution import Attribution, attribute
from msp.mod_index import Mod, ModIndex
from msp.node_names import NodeRef, classify
from msp.profile_log import SummaryRow, TreeNode

UNATTRIBUTED = "Unattributed (engine or unknown)"
REPORT_FORMAT = 1
PER_MOD_ENTRIES = 3  # costliest entry points and scripts listed under each mod
# Other % is printed with two decimals, so each node's self time can be off by up to this share of its total.
OTHER_PCT_ROUNDING = 0.005 / 100
PRINTED_MS = 0.0005  # times are printed to the microsecond, so each can be off by half of one
TRUNCATED_MARK = " [cut]"
TIMED_APART_MARK = " [+]"  # entry points whose time includes nodes the profiler timed apart from them


@dataclass(frozen=True)
class _Node:
    """A tree node with what it names and who owns that."""

    tree: TreeNode
    ref: NodeRef
    attribution: Attribution


def build_report(
    tree: list[TreeNode],
    summary: list[SummaryRow],
    index: ModIndex,
    *,
    sources: dict[str, str],
    days: float | None = None,
    top: int = 20,
) -> dict:
    """Everything the report shows, as plain data (the JSON written to report.json)."""
    nodes = _attributed(tree, index)
    roots = [node for node in nodes if node.tree.parent is None]
    self_ms = [max(node.tree.self_ms, 0.0) for node in nodes]
    subtree_ms = _subtree_totals(nodes, self_ms)
    total_ms = sum(subtree_ms[i] for i, node in enumerate(nodes) if node.tree.parent is None)
    logged_ms = sum(node.tree.total_ms for node in roots)
    anomalies = _anomalies(nodes)

    entry_ms: dict[Mod | None, float] = defaultdict(float)
    for i, node in enumerate(nodes):
        if node.tree.parent is None:
            entry_ms[node.attribution.owner] += subtree_ms[i]

    own_ms: dict[Mod | None, float] = defaultdict(float)
    charged = [0.0] * len(nodes)  # self time charged to each resolved node, folded-in descendants included
    charged_to: list[int | None] = [None] * len(nodes)
    for i, node in enumerate(nodes):
        parent = node.tree.parent
        charged_to[i] = i if node.attribution.owner is not None else (charged_to[parent] if parent is not None else None)
        target = charged_to[i]
        if target is None:
            own_ms[None] += self_ms[i]
        else:
            charged[target] += self_ms[i]
            own_ms[nodes[target].attribution.owner] += self_ms[i]

    per_day = (lambda ms: ms / days) if days else (lambda ms: None)
    share = (lambda ms: ms / total_ms) if total_ms else (lambda ms: None)

    entry_points = sorted(
        (
            (node, subtree_ms[i], i in anomalies["roots"])
            for i, node in enumerate(nodes)
            if node.tree.parent is None
        ),
        key=lambda item: -item[1],
    )
    scripts = _scripts(nodes, charged)

    mods = []
    for mod in index.mods:
        mods.append(
            {
                "name": mod.name,
                "remote_id": mod.remote_id,
                "position": mod.position,
                "own_code_ms": own_ms.get(mod, 0.0),
                "entry_point_ms": entry_ms.get(mod, 0.0),
                "own_code_share": share(own_ms.get(mod, 0.0)),
                "own_code_ms_per_day": per_day(own_ms.get(mod, 0.0)),
                "costliest_entry_points": [
                    _entry_row(node, ms, apart, per_day) for node, ms, apart in entry_points if node.attribution.owner == mod
                ][:PER_MOD_ENTRIES],
                "costliest_scripts": [row for row in scripts if row["owner"] == mod.name][:PER_MOD_ENTRIES],
            }
        )
    mods.sort(key=lambda row: -row["own_code_ms"])

    own_total = sum(own_ms.values())
    entry_total = sum(entry_ms.values())
    summary_total = sum(row.total_ms for row in summary)
    # Roots with no anomaly beneath them must add up to their logged totals; this checks the parse and the self times.
    consistent = [i for i, node in enumerate(nodes) if node.tree.parent is None and i not in anomalies["roots"]]
    consistent_logged = sum(nodes[i].tree.total_ms for i in consistent)
    consistent_counted = sum(subtree_ms[i] for i in consistent)
    tolerance = sum(node.tree.total_ms for node in nodes) * OTHER_PCT_ROUNDING + PRINTED_MS * len(nodes)
    exact = PRINTED_MS * len(roots)
    # The game sometimes writes an entry point to one log and not the other; those rows are named, and they fail the
    # check only when their time is more than rounding.
    one_log_only = _one_log_only(summary, [node.tree for node in nodes if node.tree.parent is None])
    one_log_ms = sum(ms for _, _, ms in one_log_only)

    return {
        "format": REPORT_FORMAT,
        "capture": {
            **sources,
            "total_ms": total_ms,
            "logged_total_ms": logged_ms,
            "days": days,
            "ms_per_day": per_day(total_ms),
            "entry_points": len(roots),
            "tree_nodes": len(nodes),
        },
        "totals_check": {
            "entry_point_ms": entry_total,
            "own_code_ms": own_total,
            "consistent_logged_ms": consistent_logged,
            "consistent_counted_ms": consistent_counted,
            "tolerance_ms": tolerance,
            "summary_ms": summary_total,
            "summary_rows": len(summary),
            "one_log_only": [{"name": name, "log": log, "ms": ms} for name, log, ms in one_log_only],
            "passed": abs(entry_total - own_total) <= exact
            and abs(consistent_counted - consistent_logged) <= tolerance
            and one_log_ms <= tolerance
            and abs(summary_total - logged_ms) <= exact + one_log_ms,
        },
        "profiler_anomalies": {"nodes": anomalies["nodes"], "excess_ms": anomalies["excess_ms"]},
        "mods": mods,
        "unattributed": {
            "own_code_ms": own_ms.get(None, 0.0),
            "entry_point_ms": entry_ms.get(None, 0.0),
            "own_code_share": share(own_ms.get(None, 0.0)),
            "categories": _unresolved_categories(entry_points),
            "entry_points": [
                _entry_row(node, ms, apart, per_day) for node, ms, apart in entry_points if node.attribution.owner is None
            ][:top],
        },
        "entry_points": [_entry_row(node, ms, apart, per_day) for node, ms, apart in entry_points[:top]],
        "scripts": scripts[:top],
        "categories": _categories(entry_points, share),
        "index_warnings": list(index.warnings),
    }


def render_markdown(report: dict, top: int) -> str:
    capture = report["capture"]
    check = report["totals_check"]
    days = capture["days"]
    lines = ["# Script profile", ""]
    header = f"{_ms(capture['total_ms'])} ms of script time over {capture['entry_points']} entry points"
    if capture["total_ms"] - capture["logged_total_ms"] > check["tolerance_ms"]:
        header += f" (the logged entry-point totals add up to {_ms(capture['logged_total_ms'])} ms)"
    if days:
        header += f", {days:g} game days ({_ms(capture['ms_per_day'])} ms per game day)"
    unattributed = report["unattributed"]
    header += f". Unattributed: {_ms(unattributed['own_code_ms'])} ms ({_pct(unattributed['own_code_share'])})."
    lines += [header, ""]

    lines += ["## Totals check", ""]
    lines.append(
        f"{'Passed' if check['passed'] else 'FAILED'}: by entry point {_ms(check['entry_point_ms'])} ms, "
        f"by own code {_ms(check['own_code_ms'])} ms; consistent entry points {_ms(check['consistent_counted_ms'])} ms "
        f"counted, {_ms(check['consistent_logged_ms'])} ms logged (tolerance {_ms(check['tolerance_ms'])} ms); "
        f"summary log {_ms(check['summary_ms'])} ms in {check['summary_rows']} rows, tree "
        f"{_ms(capture['logged_total_ms'])} ms in {capture['entry_points']} entry points."
    )
    for row in check["one_log_only"]:
        lines.append(f"Only in the {row['log']} log: `{row['name']}` ({_ms(row['ms'])} ms).")
    anomalies = report["profiler_anomalies"]
    if anomalies["nodes"]:
        lines.append(
            f"Profiler anomalies: {anomalies['nodes']} nodes log less time than their children; "
            f"{_ms(anomalies['excess_ms'])} ms of their children's time is counted. Entry points above them are "
            f"marked{TIMED_APART_MARK}."
        )
    lines.append("")

    lines += ["## Mods by own code", ""]
    per_day = " | Own code ms/day" if days else ""
    lines += [f"| # | Mod | Workshop id | Own code ms | Share{per_day} | Entry point ms |", _rule(6 + bool(days))]
    for rank, mod in enumerate(report["mods"][:top], start=1):
        day_cell = f" | {_ms(mod['own_code_ms_per_day'])}" if days else ""
        lines.append(
            f"| {rank} | {_cell(mod['name'])} | {mod['remote_id'] or ''} | {_ms(mod['own_code_ms'])} | "
            f"{_pct(mod['own_code_share'])}{day_cell} | {_ms(mod['entry_point_ms'])} |"
        )
    lines.append("")

    lines += ["## Costliest entries per mod", ""]
    for mod in report["mods"][:top]:
        entries = [(row["name"], row["truncated"], row["ms"], row["hits"]) for row in mod["costliest_entry_points"]]
        entries += [(row["name"], row["truncated"], row["own_ms"], row["hits"]) for row in mod["costliest_scripts"]]
        if not entries:
            continue
        lines.append(f"- **{_cell(mod['name'])}**")
        for name, truncated, ms, hits in sorted(entries, key=lambda entry: -entry[2]):
            lines.append(f"  - `{_name(name, truncated)}`: {_ms(ms)} ms, {hits} hits")
    lines.append("")

    lines += ["## Top entry points", ""]
    lines += ["| Entry point | Owner | Others | Confidence | ms | Hits | ms/hit |", _rule(7)]
    for row in report["entry_points"]:
        lines.append(
            f"| `{_name(row['name'], row['truncated'])}`{TIMED_APART_MARK if row['timed_apart'] else ''} | "
            f"{_cell(row['owner'] or UNATTRIBUTED)} | "
            f"{_others(row)} | {row['confidence']} | {_ms(row['ms'])} | {row['hits']} | {_ms(row['ms_per_hit'])} |"
        )
    lines.append("")

    lines += ["## Top scripts", ""]
    lines += ["| Script | Kind | Owner | Confidence | Own ms | Hits |", _rule(6)]
    for row in report["scripts"]:
        lines.append(
            f"| `{_name(row['name'], row['truncated'])}` | {row['kind']} | {_cell(row['owner'])} | "
            f"{row['confidence']} | {_ms(row['own_ms'])} | {row['hits']} |"
        )
    lines.append("")

    lines += ["## Categories", ""]
    lines += ["| Category | Entry points | ms | Share |", _rule(4)]
    for row in report["categories"][:top]:
        lines.append(f"| {row['category']} | {row['entry_points']} | {_ms(row['ms'])} | {_pct(row['share'])} |")
    lines.append("")

    lines += ["## Unattributed", ""]
    unresolved = ", ".join(f"{row['category']} {_ms(row['ms'])} ms" for row in unattributed["categories"][:top])
    lines.append(
        f"By own code {_ms(unattributed['own_code_ms'])} ms, by entry point {_ms(unattributed['entry_point_ms'])} ms."
        + (f" Entry points with no definition, by category: {unresolved}." if unresolved else "")
    )
    lines.append("")

    lines += ["## Index warnings", ""]
    lines += [f"- {_cell(warning)}" for warning in report["index_warnings"]] or ["None."]
    lines.append("")
    return "\n".join(lines)


def write_report(report: dict, folder, top: int) -> Path:
    """Write report.json and report.md into `folder`; returns the Markdown path."""
    out = Path(folder)
    out.mkdir(parents=True, exist_ok=True)
    # LF on every system, so the files compare and diff the same wherever they were written.
    json_text = json.dumps(report, indent=1, ensure_ascii=False) + "\n"
    (out / "report.json").write_text(json_text, encoding="utf-8", newline="\n")
    markdown = out / "report.md"
    markdown.write_text(render_markdown(report, top), encoding="utf-8", newline="\n")
    return markdown


def _attributed(tree: list[TreeNode], index: ModIndex) -> list[_Node]:
    # Most names repeat many times across the tree, so classify and look each one up once.
    cache: dict[tuple[str, bool, bool], tuple[NodeRef, Attribution]] = {}
    nodes = []
    for node in tree:
        key = (node.name, node.parent is None, node.truncated)
        if key not in cache:
            ref = classify(node.name, root=node.parent is None, truncated=node.truncated)
            cache[key] = (ref, attribute(ref, index))
        nodes.append(_Node(node, *cache[key]))
    return nodes


def _subtree_totals(nodes: list[_Node], self_ms: list[float]) -> list[float]:
    """Each node's self time plus everything beneath it; children always follow their parent in the list."""
    totals = list(self_ms)
    for i in range(len(nodes) - 1, -1, -1):
        parent = nodes[i].tree.parent
        if parent is not None:
            totals[parent] += totals[i]
    return totals


def _entry_row(node: _Node, ms: float, timed_apart: bool, per_day) -> dict:
    """One entry point. When nodes beneath it were timed apart from it, its time is mostly theirs, so its own hit
    count says nothing about the cost per hit."""
    tree, ref, attribution = node.tree, node.ref, node.attribution
    return {
        "name": tree.name,
        "category": _category(ref),
        "key": ref.key,
        "owner": attribution.owner.name if attribution.owner else None,
        "others": [mod.name for mod in attribution.others],
        "others_relation": "also hooked by" if attribution.merged else "overridden",
        "confidence": attribution.confidence,
        "truncated": tree.truncated,
        "timed_apart": timed_apart,
        "ms": ms,
        "logged_ms": tree.total_ms,
        "hits": tree.hits,
        "ms_per_hit": ms / tree.hits if tree.hits and not timed_apart else None,
        "ms_per_day": per_day(ms),
    }


def _scripts(nodes: list[_Node], charged: list[float]) -> list[dict]:
    """Every resolved node below a root, merged by name: what its own code cost wherever it ran."""
    rows: dict[str, dict] = {}
    for i, node in enumerate(nodes):
        if node.tree.parent is None or node.attribution.owner is None:
            continue
        row = rows.get(node.tree.name)
        if row is None:
            row = rows[node.tree.name] = {
                "name": node.tree.name,
                "kind": node.attribution.folder,
                "owner": node.attribution.owner.name,
                "others": [mod.name for mod in node.attribution.others],
                "confidence": node.attribution.confidence,
                "truncated": node.tree.truncated,
                "own_ms": 0.0,
                "hits": 0,
                "places": 0,
            }
        row["own_ms"] += charged[i]
        row["hits"] += node.tree.hits
        row["places"] += 1
    return sorted(rows.values(), key=lambda row: -row["own_ms"])


def _category(ref: NodeRef) -> str:
    return ref.category or ref.kind


def _categories(entry_points, share) -> list[dict]:
    totals: dict[str, list] = defaultdict(lambda: [0, 0.0])
    for node, ms, _ in entry_points:
        entry = totals[_category(node.ref)]
        entry[0] += 1
        entry[1] += ms
    rows = [{"category": cat, "entry_points": n, "ms": ms, "share": share(ms)} for cat, (n, ms) in totals.items()]
    return sorted(rows, key=lambda row: -row["ms"])


def _unresolved_categories(entry_points) -> list[dict]:
    totals: dict[str, float] = defaultdict(float)
    for node, ms, _ in entry_points:
        if node.attribution.owner is None:
            totals[_category(node.ref)] += ms
    return [{"category": cat, "ms": ms} for cat, ms in sorted(totals.items(), key=lambda item: -item[1])]


def _anomalies(nodes: list[_Node]) -> dict:
    """Nodes whose logged self time is negative (their children report more time than they do), how much time that
    adds, and the roots above them."""
    roots: set[int] = set()
    excess = 0.0
    count = 0
    for i, node in enumerate(nodes):
        if node.tree.self_ms < -PRINTED_MS:
            count += 1
            excess -= node.tree.self_ms
            while nodes[i].tree.parent is not None:
                i = nodes[i].tree.parent
            roots.add(i)
    return {"nodes": count, "excess_ms": excess, "roots": roots}


def _others(row: dict) -> str:
    if not row["others"]:
        return ""
    return f"{row['others_relation']}: " + ", ".join(_cell(name) for name in row["others"])


def _name(name: str, truncated: bool) -> str:
    return _cell(name or "(unnamed)") + (TRUNCATED_MARK if truncated else "")


def _cell(text: str) -> str:
    return text.replace("|", "\\|")


def _rule(columns: int) -> str:
    return "|" + "---|" * columns


def _ms(value: float | None) -> str:
    return "" if value is None else f"{value:,.1f}" if abs(value) >= 10 else f"{value:.3f}"


def _pct(value: float | None) -> str:
    return "" if value is None else f"{value * 100:.1f}%"


def _one_log_only(summary, roots) -> list[tuple[str, str, float]]:
    """(name, log, ms) for each entry point the summary and the tree do not both list as often."""
    in_summary = Counter(row.name for row in summary)
    in_tree = Counter(root.name for root in roots)
    rows = []
    for log, extra, entries in (("summary", in_summary - in_tree, summary), ("tree", in_tree - in_summary, roots)):
        for name, count in sorted(extra.items()):
            times = sorted((entry.total_ms for entry in entries if entry.name == name), reverse=True)
            rows.append((name, log, sum(times[:count])))
    return rows
