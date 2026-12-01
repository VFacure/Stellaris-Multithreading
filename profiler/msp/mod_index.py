"""Which mod defines what: the enabled mod list and an index of each mod's definitions and files.

The index answers two questions for attribution: who defines a given key of a given kind (an event id, an
on_action, a scripted trigger...), and who ships a given relative file. Definitions come in the order the game reads
them (files sorted by path across all mods, see ModIndex._read_order); file owners come in mod load order, base game
first. For most kinds the last definition read is the one the game uses; on_actions are the exception, as the game
merges every definer's events (attribution applies that rule, the index only records definers).
"""

from __future__ import annotations

import json
import os
import re
import zipfile
from dataclasses import dataclass
from pathlib import Path

EVENT_KIND = "event"
NAMESPACE_KIND = "namespace"
BASE_GAME_NAME = "Stellaris (base game)"
INDEX_FORMAT = 2  # bumped when kind names or the saved layout change

# One token per match, alternatives with disjoint first characters so the engine never backtracks:
# a quoted string (it may span lines, as inline_script parameters holding script do; an unterminated one runs to the
# end of the file), a comment to end of line, a brace or '=', or a bare word.
_TOKEN = re.compile(r'"(?:[^"\\]|\\.)*"?|#[^\n]*|[{}=]|[^\s{}=#"]+', re.DOTALL)

# The definition scanner only needs structure, so it matches assignments whole and lets the regex engine skip every
# other word: a quoted string, a comment, `name = {`, `name = value` (groups: name, "{", value), or a brace. A name
# starts only at the start of a word, and possessive quantifiers stop the engine retrying shorter names.
_WORD = r'[^\s{}=#"]'
_STRING = r'"(?:[^"\\]|\\.)*+"?'
_STRUCTURE = re.compile(
    rf"{_STRING}|#[^\n]*|(?<!{_WORD})({_WORD}++)\s*+=\s*+(?:(\{{)|({_STRING}|{_WORD}++))|[{{}}]", re.DOTALL
)

# Top-level assignments that are not definitions: script variables, the event namespace, and inline scripts.
_NOT_DEFINITIONS = frozenset({"namespace", "inline_script"})
_PUNCTUATION = frozenset({"{", "}", "="})


@dataclass(frozen=True)
class Mod:
    name: str
    path: str  # the folder that holds the mod's files, or the zip archive for archive mods
    remote_id: str | None
    position: int  # load order; the base game is -1


@dataclass(frozen=True)
class Definition:
    mod: Mod
    file: str  # relative path inside the mod, forward slashes
    line: int


@dataclass
class ScanResult:
    """What one script file defines; line numbers are 1-based."""

    keys: list[tuple[str, int]]
    template_keys: list[tuple[str, int]]
    event_ids: list[tuple[str, int]]
    namespaces: list[tuple[str, int]]
    problems: list[str]


def scan_script(text: str) -> ScanResult:
    """Find the top-level definitions of one Paradox script file in a single pass.

    A definition is `name = {` at brace depth 0, or `key = name` at depth 1: template folders (component and
    section templates) name every block by its type and identify it by that field. Event ids are `id = x` at depth 1 inside a top-level block whose
    name ends in "event". Unbalanced braces are reported as problems; everything found before and after them is kept.
    """
    keys: list[tuple[str, int]] = []
    template_keys: list[tuple[str, int]] = []
    event_ids: list[tuple[str, int]] = []
    namespaces: list[tuple[str, int]] = []
    problems: list[str] = []

    counted_pos = 0
    counted_line = 1

    def line_of(pos: int) -> int:
        nonlocal counted_pos, counted_line
        counted_line += text.count("\n", counted_pos, pos)
        counted_pos = pos
        return counted_line

    depth = 0
    in_event = False
    for match in _STRUCTURE.finditer(text):
        name, opens, value = match.groups()
        if name is not None:
            if opens:
                if depth == 0 and not name.startswith("@") and name not in _NOT_DEFINITIONS:
                    keys.append((name, line_of(match.start())))
                    in_event = name.lower().endswith("event")
                depth += 1
            elif depth == 0 and name == "namespace":
                namespaces.append((value.strip('"'), line_of(match.start())))
            elif depth == 1 and in_event and name == "id":
                event_ids.append((value.strip('"'), line_of(match.start())))
            elif depth == 1 and name == "key":
                template_keys.append((value.strip('"'), line_of(match.start())))
            continue
        first = match.group()[0]
        if first == "{":
            depth += 1
        elif first == "}":
            if depth == 0:
                problems.append(f"line {line_of(match.start())}: closing brace with no open block")
            else:
                depth -= 1
                if depth == 0:
                    in_event = False
    if depth:
        problems.append(f"end of file inside {depth} unclosed block(s)")
    return ScanResult(keys, template_keys, event_ids, namespaces, problems)


def decode_script(data: bytes) -> str:
    """Paradox files are UTF-8, usually with a BOM; old ones are Latin-1, which decodes any byte."""
    try:
        return data.decode("utf-8-sig")
    except UnicodeDecodeError:
        return data.decode("latin-1")


def kind_for(relpath: str) -> str | None:
    """The kind of definitions a mod-relative path holds, or None if it is not an indexed script file.

    Every folder directly under common/ is a kind named after the folder (decisions, scripted_triggers, pop_jobs...),
    covering the .txt files at any depth below it, because the game reads each such folder as one database; the kind
    is the folder name so a new game or mod folder needs no table entry. Files in events/ hold event ids instead.
    """
    parts = relpath.lower().split("/")
    if not parts[-1].endswith(".txt"):
        return None
    if parts[0] == "events" and len(parts) > 1:
        return EVENT_KIND
    if parts[0] == "common" and len(parts) > 2:
        return parts[1]
    return None


class ModIndex:
    """Definitions by kind and key, and files by relative path, across the base game and the enabled mods."""

    def __init__(self) -> None:
        self.mods: list[Mod] = []
        self.warnings: list[str] = []
        # kind -> key -> [(index into self.mods, file, line)], in load order. Event ids are stored lower-cased.
        self._definitions: dict[str, dict[str, list[tuple[int, str, int]]]] = {}
        # lower-cased relative path -> [index into self.mods], in load order.
        self._files: dict[str, list[int]] = {}

    def definitions(self, kind: str, key: str) -> list[Definition]:
        """Every definer of `key` the game reads, in the order it reads them; for most kinds the last one wins."""
        return self._read_order(self._definitions.get(kind, {}).get(_lookup_key(kind, key), []))

    def by_prefix(self, kind: str, prefix: str) -> list[Definition]:
        """Every definer of any key starting with `prefix`, for names the game cut at 100 characters."""
        wanted = _lookup_key(kind, prefix)
        found = []
        for key, entries in self._definitions.get(kind, {}).items():
            if key.startswith(wanted):
                found.extend(entries)
        return self._read_order(found)

    def _read_order(self, entries) -> list[Definition]:
        """The game reads a folder's files from every mod merged and sorted by path, not mod by mod, and a mod's file
        replaces any earlier mod's file at the same path. So a definition in a replaced file does not exist, and
        `zzz_overwrites.txt` in an early mod is read after `aa_triggers.txt` in a later one."""
        live = [entry for entry in entries if self._files[_normal_relpath(entry[1])][-1] == entry[0]]
        live.sort(key=lambda entry: (_normal_relpath(entry[1]), self.mods[entry[0]].position, entry[2]))
        return [Definition(self.mods[i], file, line) for i, file, line in live]

    def file_owners(self, relpath: str) -> list[Mod]:
        """Every mod that ships `relpath`, in load order; the last one is the copy the game loads."""
        return [self.mods[i] for i in self._files.get(_normal_relpath(relpath), [])]

    def kinds(self) -> dict[str, int]:
        """Number of definitions per kind."""
        return {kind: sum(len(v) for v in keys.values()) for kind, keys in self._definitions.items()}

    def save(self, path) -> None:
        data = {
            "format": INDEX_FORMAT,
            "mods": [vars(mod) for mod in self.mods],
            "warnings": self.warnings,
            "definitions": self._definitions,
            "files": self._files,
        }
        Path(path).write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")

    @classmethod
    def load(cls, path) -> ModIndex:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
        if data.get("format") != INDEX_FORMAT:
            raise ValueError(f"{path} is not a mod index this version can read")
        index = cls()
        index.mods = [Mod(**mod) for mod in data["mods"]]
        index.warnings = data["warnings"]
        index._definitions = {
            kind: {key: [tuple(entry) for entry in entries] for key, entries in keys.items()}
            for kind, keys in data["definitions"].items()
        }
        index._files = data["files"]
        return index

    def _add_mod(self, mod: Mod, files) -> None:
        """Index one mod; `files` yields (relative path, loader of its bytes) and the mod must be the next in load order."""
        slot = len(self.mods)
        self.mods.append(mod)
        for relpath, load in sorted(files, key=lambda item: item[0].lower()):
            owners = self._files.setdefault(_normal_relpath(relpath), [])
            if not owners or owners[-1] != slot:
                owners.append(slot)
            kind = kind_for(relpath)
            if kind is None:
                continue
            try:
                text = decode_script(load())
            except (OSError, zipfile.BadZipFile) as error:
                self.warnings.append(f"{mod.name}: cannot read {relpath}: {error}")
                continue
            result = scan_script(text)
            for problem in result.problems:
                self.warnings.append(f"{mod.name}: {relpath}: {problem}")
            if kind == EVENT_KIND:
                self._record(EVENT_KIND, result.event_ids, slot, relpath)
                self._record(NAMESPACE_KIND, result.namespaces, slot, relpath)
            else:
                self._record(kind, result.keys, slot, relpath)
                self._record(kind, result.template_keys, slot, relpath)

    def _record(self, kind: str, found: list[tuple[str, int]], slot: int, relpath: str) -> None:
        table = self._definitions.setdefault(kind, {})
        for key, line in found:
            table.setdefault(_lookup_key(kind, key), []).append((slot, relpath, line))


def _lookup_key(kind: str, key: str) -> str:
    # The game matches event ids case-insensitively; every other key is exact.
    return key.lower() if kind == EVENT_KIND else key


def _normal_relpath(relpath: str) -> str:
    return relpath.replace("\\", "/").removeprefix("./").lower()


def build_index(documents_dir, game_dir, dlc_load=None) -> ModIndex:
    """Index the base game, then every enabled mod in load order.

    The mod list is `dlc_load` (a dlc_load.json-style file) or the user's own `<documents>/dlc_load.json`.
    A mod that cannot be found or read becomes a warning; the index is still built from everything else.
    """
    documents = Path(documents_dir)
    index = ModIndex()

    game = Path(game_dir)
    base = Mod(BASE_GAME_NAME, str(game), None, -1)
    if game.is_dir():
        index._add_mod(base, _folder_files(game))
    else:
        index.warnings.append(f"base game folder not found: {game}")

    list_file = Path(dlc_load) if dlc_load is not None else documents / "dlc_load.json"
    for position, entry in enumerate(_enabled_mods(list_file, index.warnings)):
        mod, files = _resolve_mod(documents, entry, position, index.warnings)
        if mod is not None:
            index._add_mod(mod, files)
    return index


def _enabled_mods(list_file: Path, warnings: list[str]) -> list[str]:
    try:
        data = json.loads(list_file.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as error:
        warnings.append(f"cannot read the mod list {list_file}: {error}")
        return []
    entries = data.get("enabled_mods", []) if isinstance(data, dict) else []
    return [entry for entry in entries if isinstance(entry, str)]


def _resolve_mod(documents: Path, entry: str, position: int, warnings: list[str]):
    """Read one descriptor and find the mod's files: `path=` folder, else `archive=` zip, else <documents>/mod/<stem>."""
    descriptor = documents / entry.replace("\\", "/")
    try:
        fields = read_descriptor(descriptor.read_bytes())
    except OSError as error:
        warnings.append(f"{entry}: cannot read the descriptor: {error}")
        return None, None
    name = fields.get("name") or descriptor.stem
    remote_id = fields.get("remote_file_id")

    if "path" in fields:
        folder = _resolve(documents, fields["path"])
        if folder.is_dir():
            return Mod(name, str(folder), remote_id, position), _folder_files(folder)
        warnings.append(f"{name} ({entry}): mod folder not found: {folder}")
        return None, None
    if "archive" in fields:
        archive = _resolve(documents, fields["archive"])
        try:
            files = _archive_files(archive)
        except (OSError, zipfile.BadZipFile) as error:
            warnings.append(f"{name} ({entry}): cannot open archive {archive}: {error}")
            return None, None
        return Mod(name, str(archive), remote_id, position), files
    folder = documents / "mod" / descriptor.stem
    if folder.is_dir():
        return Mod(name, str(folder), remote_id, position), _folder_files(folder)
    warnings.append(f"{name} ({entry}): descriptor has no path or archive, and {folder} does not exist")
    return None, None


def _resolve(documents: Path, value: str) -> Path:
    # Descriptors mix slash styles; a relative path is relative to the user folder, as the launcher writes them.
    path = Path(value.replace("\\", "/"))
    return path if path.is_absolute() else documents / path


def read_descriptor(data: bytes) -> dict[str, str]:
    """The top-level `key = value` pairs of a .mod descriptor (blocks such as tags are skipped)."""
    fields: dict[str, str] = {}
    depth = 0
    before_prev = prev = None
    for match in _TOKEN.finditer(decode_script(data)):
        token = match.group()
        if token[0] == "#":
            continue
        if token == "{":
            depth += 1
        elif token == "}":
            depth = max(depth - 1, 0)
        elif depth == 0 and prev == "=" and before_prev is not None and before_prev not in _PUNCTUATION:
            fields.setdefault(before_prev, token.strip('"'))
        before_prev, prev = prev, token
    return fields


def _folder_files(root: Path):
    """(relative path, bytes loader) for every file under `root`."""
    files = []
    for dirpath, _, filenames in os.walk(root):
        for filename in filenames:
            full = os.path.join(dirpath, filename)
            relpath = os.path.relpath(full, root).replace(os.sep, "/")
            files.append((relpath, Path(full).read_bytes))
    return files


def _archive_files(archive: Path):
    """(relative path, bytes loader) for every file inside a zip mod.

    The script files the index parses are read now so the archive can be closed; other entries are only listed.
    """
    files = []
    with zipfile.ZipFile(archive) as bundle:
        for info in bundle.infolist():
            if info.is_dir():
                continue
            relpath = info.filename.replace("\\", "/")
            data = bundle.read(info) if kind_for(relpath) else b""
            files.append((relpath, lambda data=data: data))
    return files
