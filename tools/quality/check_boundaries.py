#!/usr/bin/env python3
"""Cheap dependency-boundary checker for the engine product sources.

It reports include edges that violate the current architecture:

* core -> media (including wn_media.h);
* core -> document;
* document -> core internals (the other side of the cycle);
* media -> core internals;
* media_registry.c -> media_mf.h (the provider registry is hardwired to MF);
* include/ -> src/ (the public ABI must not depend on private headers).

Known debt is listed in tools/quality/boundary-exceptions.txt. A new edge
fails the gate; an exception that no longer matches is reported as stale. The
script never rewrites code or the exception file.

Exit code 0 means no new edge, 1 means at least one new edge was found.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXCEPTIONS_PATH = Path(__file__).with_name("boundary-exceptions.txt")
SCAN_ROOTS = ("src/runtime", "include")
SUFFIXES = {".c", ".h", ".cpp", ".cc", ".cxx"}
EXCLUDED_DIRS = {
    "tests",
    "test",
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
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')


def _zone(relative: str) -> str:
    if relative.startswith("include/"):
        return "include"
    if relative in ("src/runtime/wn_core.h", "src/runtime/wn_core_internal.h"):
        return "core"
    if relative.startswith("src/runtime/core/"):
        return "core"
    if relative.startswith("src/runtime/document/"):
        return "document"
    if relative.startswith("src/runtime/media/"):
        return "media"
    return "other"


def _rules(relative: str, include: str) -> list[str]:
    zone = _zone(relative)
    base = include.rsplit("/", 1)[-1]
    found: list[str] = []
    if zone == "include" and include.startswith("src/"):
        found.append("include_to_src")
    if zone == "core":
        if include.startswith("media/") or base == "wn_media.h":
            found.append("core_to_media")
        if include.startswith("document/"):
            found.append("core_to_document")
        if base == "wn_ime.h":
            found.append("core_to_platform")
    if zone == "document" and (include.startswith("core/") or base == "wn_core.h"):
        found.append("document_to_core")
    if zone == "media" and include.startswith("core/"):
        found.append("media_to_core_internal")
    if relative == "src/runtime/media/media_registry.c" and base == "media_mf.h":
        found.append("registry_to_mf")
    return found


def _sources() -> list[str]:
    found: list[str] = []
    for root_name in SCAN_ROOTS:
        root = ROOT / root_name
        if not root.is_dir():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.suffix.lower() not in SUFFIXES:
                continue
            relative = path.relative_to(ROOT)
            if any(part.lower() in EXCLUDED_DIRS for part in relative.parts[:-1]):
                continue
            found.append(relative.as_posix())
    return sorted(found)


def _load_exceptions() -> list[tuple[str, str, str]]:
    if not EXCEPTIONS_PATH.is_file():
        return []
    rows: list[tuple[str, str, str]] = []
    for number, raw in enumerate(EXCEPTIONS_PATH.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) < 3:
            raise SystemExit(f"boundary-exceptions.txt:{number}: expected "
                             f"'<rule> <path> <include>'")
        rows.append((parts[0], parts[1], parts[2]))
    return rows


def main() -> int:
    exceptions = set(_load_exceptions())
    seen: set[tuple[str, str, str]] = set()
    new_edges: list[tuple[str, str, str]] = []
    known_edges: list[tuple[str, str, str]] = []
    file_count = 0

    for relative in _sources():
        file_count += 1
        text = (ROOT / relative).read_text(encoding="utf-8", errors="replace")
        for line in text.splitlines():
            match = INCLUDE_RE.match(line)
            if match is None:
                continue
            include = match.group(1)
            for rule in _rules(relative, include):
                edge = (rule, relative, include)
                if edge in exceptions:
                    seen.add(edge)
                    known_edges.append(edge)
                else:
                    new_edges.append(edge)

    stale = sorted(exceptions - seen)
    print("==> boundary check")
    print(f"    {file_count} product file(s), {len(exceptions)} known exception(s)")
    for rule, path, include in sorted(known_edges):
        print(f"    known  {rule:<22} {path} -> {include}")
    for rule, path, include in sorted(set(new_edges)):
        print(f"    NEW    {rule:<22} {path} -> {include}")
    for rule, path, include in stale:
        print(f"    stale  {rule:<22} {path} -> {include} (remove the entry)")
    if new_edges:
        print(f"boundary: FAIL ({len(new_edges)} new edge(s))")
        return 1
    if stale:
        print(f"boundary: PASS ({len(stale)} stale exception(s) to remove)")
        return 0
    print(f"boundary: PASS ({len(known_edges)} known edge(s) reported)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
