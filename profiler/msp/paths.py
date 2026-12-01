"""The one place that finds the Stellaris folders.

Every other module takes folders as arguments; only this module reads environment variables, so an override is
set in one place and tests never depend on the machine they run on.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

STELLARIS_APP_ID = "281990"

DOCUMENTS_ENV = "MSP_DOCUMENTS_DIR"
GAME_ENV = "MSP_GAME_DIR"


def documents_dir() -> Path:
    """The Stellaris user folder (mod descriptors, dlc_load.json, logs, saves)."""
    override = os.environ.get(DOCUMENTS_ENV)
    if override:
        return _existing(Path(override), f"{DOCUMENTS_ENV} points at a folder that does not exist: {override}")
    folder = _known_documents_folder() / "Paradox Interactive" / "Stellaris"
    return _existing(folder, f"Stellaris user folder not found at {folder}; set {DOCUMENTS_ENV} to it.")


def game_dir() -> Path:
    """The Stellaris install folder, found through Steam's library list."""
    override = os.environ.get(GAME_ENV)
    if override:
        return _existing(Path(override), f"{GAME_ENV} points at a folder that does not exist: {override}")
    library = _stellaris_library()
    folder = library / "steamapps" / "common" / "Stellaris"
    return _existing(folder, f"Stellaris install not found at {folder}; set {GAME_ENV} to it.")


def workshop_dir() -> Path | None:
    """The Workshop content folder for Stellaris in the same Steam library, or None if it has none.

    The game folder is <library>/steamapps/common/Stellaris, so the library is three levels up; deriving it from
    game_dir() keeps the two consistent when MSP_GAME_DIR is set.
    """
    library = game_dir().parents[2]
    folder = library / "steamapps" / "workshop" / "content" / STELLARIS_APP_ID
    return folder if folder.is_dir() else None


def _existing(folder: Path, message: str) -> Path:
    if not folder.is_dir():
        raise FileNotFoundError(message)
    return folder


def _known_documents_folder() -> Path:
    """The user's real Documents folder; it can be redirected (OneDrive, another drive), so ask Windows for it."""
    if sys.platform == "win32":
        located = _windows_documents()
        if located is not None:
            return located
    return Path.home() / "Documents"


def _windows_documents() -> Path | None:
    import ctypes
    from ctypes import wintypes

    class GUID(ctypes.Structure):
        _fields_ = [
            ("Data1", wintypes.DWORD),
            ("Data2", wintypes.WORD),
            ("Data3", wintypes.WORD),
            ("Data4", ctypes.c_ubyte * 8),
        ]

    # FOLDERID_Documents = {FDD39AD0-238F-46AF-ADB4-6C85480369C7}
    folder_id = GUID(
        0xFDD39AD0, 0x238F, 0x46AF, (ctypes.c_ubyte * 8)(0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7)
    )
    buffer = ctypes.c_wchar_p()
    try:
        result = ctypes.windll.shell32.SHGetKnownFolderPath(ctypes.byref(folder_id), 0, None, ctypes.byref(buffer))
    except (AttributeError, OSError):
        return None
    try:
        if result != 0 or not buffer.value:
            return None
        return Path(buffer.value)
    finally:
        ctypes.windll.ole32.CoTaskMemFree(buffer)


def _stellaris_library() -> Path:
    steam = _steam_path()
    vdf = steam / "steamapps" / "libraryfolders.vdf"
    try:
        text = vdf.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        raise FileNotFoundError(f"Cannot read Steam's library list {vdf} ({error}); set {GAME_ENV}.") from error
    libraries = parse_vdf(text).get("libraryfolders", {})
    for entry in libraries.values():
        if isinstance(entry, dict) and STELLARIS_APP_ID in entry.get("apps", {}):
            return Path(entry["path"])
    raise FileNotFoundError(f"No Steam library in {vdf} lists Stellaris (app {STELLARIS_APP_ID}); set {GAME_ENV}.")


def _steam_path() -> Path:
    try:
        import winreg
    except ImportError as error:
        raise FileNotFoundError(f"Steam's registry key is only on Windows; set {GAME_ENV}.") from error
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
            value, _ = winreg.QueryValueEx(key, "SteamPath")
    except OSError as error:
        raise FileNotFoundError(f"Steam is not registered for this user; set {GAME_ENV}.") from error
    return Path(value)


def parse_vdf(text: str) -> dict:
    """Parse Valve's KeyValues text: quoted keys followed by a quoted value or a braced block."""
    tokens = _vdf_tokens(text)
    root: dict = {}
    stack = [root]
    pending_key: str | None = None
    for token in tokens:
        if token == "{":
            child: dict = {}
            stack[-1][pending_key or ""] = child
            stack.append(child)
            pending_key = None
        elif token == "}":
            if len(stack) > 1:
                stack.pop()
            pending_key = None
        elif pending_key is None:
            pending_key = token
        else:
            stack[-1][pending_key] = token
            pending_key = None
    return root


def _vdf_tokens(text: str):
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == '"':
            j = i + 1
            chars = []
            while j < n and text[j] != '"':
                # Valve escapes backslashes in paths as \\; keep the escaped character.
                if text[j] == "\\" and j + 1 < n:
                    j += 1
                chars.append(text[j])
                j += 1
            yield "".join(chars)
            i = j + 1
        elif c in "{}":
            yield c
            i += 1
        elif c == "/" and text.startswith("//", i):
            end = text.find("\n", i)
            i = n if end < 0 else end
        else:
            i += 1
