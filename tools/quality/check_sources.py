#!/usr/bin/env python3
"""Source manifest checker for the engine build.

tools/sources.json is the single list of engine translation units consumed by
CMake and tools/wn_cli. This gate verifies that the manifest is deterministic
and complete:

* version and shape are valid, keys are unique, groups are sorted;
* every entry is a repository-relative path to an existing file;
* every set references a declared group and every group is either part of a
  set or listed in standalone_groups;
* every product .c/.cpp under src/runtime (tests, examples, generated output
  and build trees excluded) is listed exactly once.

The script only reads and reports; it never rewrites the manifest.
Exit code 0 means the manifest is consistent, 1 means at least one rule broke.
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MANIFEST_PATH = ROOT / "tools" / "sources.json"
VERSION = 1
COVERED_ROOT = "src/runtime"
SUFFIXES = {".c", ".cpp", ".cc", ".cxx"}
EXCLUDED_DIRS = {
    "tests",
    "test",
    "examples",
    "fixtures",
    "target",
    "generated",
    "build",
    "out",
    "obj",
    "node_modules",
    ".git",
    "third_party",
    "archive",
    "benchmarks",
}


def _unique_object(pairs):
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise ValueError(f"duplicated key '{key}'")
        seen[key] = value
    return seen


def _product_files() -> set[str]:
    root = ROOT / COVERED_ROOT
    files: set[str] = set()
    if not root.is_dir():
        return files
    for path in root.rglob("*"):
        if not path.is_file() or path.suffix.lower() not in SUFFIXES:
            continue
        relative = path.relative_to(ROOT)
        if any(part.lower() in EXCLUDED_DIRS for part in relative.parts[:-1]):
            continue
        files.add(relative.as_posix())
    return files


def main() -> int:
    errors: list[str] = []
    if not MANIFEST_PATH.is_file():
        print(f"error: {MANIFEST_PATH} is missing")
        print("source-manifest: FAIL (1 error)")
        return 1
    try:
        data = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"),
                          object_pairs_hook=_unique_object)
    except (ValueError, json.JSONDecodeError) as exc:
        print(f"error: tools/sources.json: {exc}")
        print("source-manifest: FAIL (1 error)")
        return 1
    if not isinstance(data, dict):
        errors.append("tools/sources.json: top level must be an object")
        data = {}
    if data.get("version") != VERSION:
        errors.append(f"tools/sources.json: version must be {VERSION}")

    groups = data.get("groups")
    sets = data.get("sets")
    standalone = data.get("standalone_groups", [])
    if not isinstance(groups, dict) or not groups:
        errors.append("tools/sources.json: 'groups' must be a non-empty object")
        groups = {}
    if not isinstance(sets, dict) or not sets:
        errors.append("tools/sources.json: 'sets' must be a non-empty object")
        sets = {}
    if not isinstance(standalone, list):
        errors.append("tools/sources.json: 'standalone_groups' must be a list")
        standalone = []

    listed: dict[str, str] = {}
    for name, entries in groups.items():
        if not isinstance(entries, list) or not entries:
            errors.append(f"group '{name}': must be a non-empty list")
            continue
        if len(set(entries)) != len(entries):
            errors.append(f"group '{name}': duplicated entry")
        if entries != sorted(entries):
            errors.append(f"group '{name}': entries must be sorted")
        for entry in entries:
            if not isinstance(entry, str):
                errors.append(f"group '{name}': entry is not a string")
                continue
            candidate = Path(entry)
            if candidate.is_absolute() or ".." in candidate.parts:
                errors.append(f"group '{name}': path escapes the repository: {entry}")
                continue
            if "\\" in entry:
                errors.append(f"group '{name}': use POSIX separators: {entry}")
                continue
            if not (ROOT / entry).is_file():
                errors.append(f"group '{name}': missing file: {entry}")
            if entry in listed:
                errors.append(f"{entry}: listed in both '{listed[entry]}' and "
                              f"'{name}'")
            else:
                listed[entry] = name

    referenced: set[str] = set()
    for name, members in sets.items():
        if not isinstance(members, list) or not members:
            errors.append(f"set '{name}': must be a non-empty list")
            continue
        if len(set(members)) != len(members):
            errors.append(f"set '{name}': duplicated group")
        for member in members:
            if member not in groups:
                errors.append(f"set '{name}': unknown group '{member}'")
            referenced.add(member)
    for name in standalone:
        if name not in groups:
            errors.append(f"standalone_groups: unknown group '{name}'")
        if name in referenced:
            errors.append(f"standalone_groups: '{name}' is already in a set")
    for name in sorted(set(groups) - referenced - set(standalone)):
        errors.append(f"group '{name}': not referenced by a set or "
                      f"standalone_groups (typo?)")

    product = _product_files()
    missing = sorted(product - set(listed))
    for entry in missing:
        errors.append(f"{entry}: product source is not in any manifest group")
    stale = sorted(set(listed) - product)
    for entry in stale:
        errors.append(f"{entry}: listed in the manifest but not a product "
                      f"source (moved or deleted?)")

    print("==> source manifest")
    print(f"    {len(listed)} source file(s), {len(groups)} group(s), "
          f"{len(sets)} set(s)")
    for name in sorted(groups):
        print(f"    group {name:<20} {len(groups[name])} file(s)")
    for message in errors:
        print(f"error: {message}")
    if errors:
        print(f"source-manifest: FAIL ({len(errors)} error(s))")
        return 1
    print(f"source-manifest: PASS ({len(referenced)} group(s) in sets, "
          f"{len(standalone)} standalone)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
