"""Single source manifest for the engine build and test suites.

CMake and tools/wn_cli read tools/sources.json so the renderer/core/tool lists
are declared once. Group entries are repository-relative POSIX paths; sets are
ordered group names. The module fails closed: an unknown set/group, a missing
file or an out-of-tree path is a hard error, never an empty build.
"""
from __future__ import annotations

import json
from pathlib import Path
from typing import Iterable

from .core import CliError, get_paths

MANIFEST_VERSION = 1
RUNTIME_PREFIX = "src/runtime/"


def _manifest_path() -> Path:
    return get_paths().root / "tools" / "sources.json"


def _unique_object(pairs: Iterable[tuple[str, object]]) -> dict:
    seen: dict = {}
    for key, value in pairs:
        if key in seen:
            raise CliError(f"tools/sources.json: duplicated key '{key}'")
        seen[key] = value
    return seen


def load_manifest() -> dict:
    path = _manifest_path()
    if not path.is_file():
        raise CliError(f"source manifest not found: {path}")
    try:
        data = json.loads(path.read_text(encoding="utf-8"),
                          object_pairs_hook=_unique_object)
    except json.JSONDecodeError as exc:
        raise CliError(f"tools/sources.json: invalid JSON: {exc}") from exc
    if not isinstance(data, dict) or data.get("version") != MANIFEST_VERSION:
        raise CliError("tools/sources.json: expected version "
                       f"{MANIFEST_VERSION}")
    groups = data.get("groups")
    sets = data.get("sets")
    if not isinstance(groups, dict) or not isinstance(sets, dict):
        raise CliError("tools/sources.json: 'groups' and 'sets' must be objects")
    root = get_paths().root
    for name, entries in groups.items():
        if not isinstance(entries, list) or not entries:
            raise CliError(f"tools/sources.json: group '{name}' is empty")
        for entry in entries:
            if not isinstance(entry, str) or not entry.startswith(RUNTIME_PREFIX):
                raise CliError(f"tools/sources.json: group '{name}' has a "
                               f"non-runtime path: {entry!r}")
            if Path(entry).is_absolute() or ".." in Path(entry).parts:
                raise CliError(f"tools/sources.json: group '{name}' escapes "
                               f"the repository: {entry!r}")
            if not (root / entry).is_file():
                raise CliError(f"tools/sources.json: group '{name}' lists a "
                               f"missing file: {entry}")
    for name, members in sets.items():
        if not isinstance(members, list) or not members:
            raise CliError(f"tools/sources.json: set '{name}' is empty")
        for member in members:
            if member not in groups:
                raise CliError(f"tools/sources.json: set '{name}' references "
                               f"unknown group '{member}'")
    return data


def _runtime_relative(path: str) -> str:
    return path[len(RUNTIME_PREFIX):]


def manifest_group(data: dict, name: str) -> tuple[str, ...]:
    entries = data["groups"].get(name)
    if entries is None:
        raise CliError(f"tools/sources.json: unknown group '{name}'")
    return tuple(_runtime_relative(entry) for entry in entries)


def manifest_set(data: dict, name: str) -> tuple[str, ...]:
    members = data["sets"].get(name)
    if members is None:
        raise CliError(f"tools/sources.json: unknown set '{name}'")
    result: list[str] = []
    for member in members:
        result.extend(manifest_group(data, member))
    return tuple(result)
