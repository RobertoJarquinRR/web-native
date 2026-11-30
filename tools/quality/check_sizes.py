#!/usr/bin/env python3
"""File-size ratchet for the engine product sources.

Scans C/C++/Rust product code under src/ (tests, generated output, third_party,
archive and benchmark trees are excluded), then enforces:

* soft cap (default 800 lines): a file above it must be listed in
  tools/quality/file-size-exceptions.txt;
* hard target (default 1500 lines): reported for grandfathered files;
* a ceiling may never grow: the script compares the working-tree exception
  file against the version stored in HEAD and rejects raised or new ceilings;
* a file that grew past its ceiling, or a file that no longer needs an
  exception, fails the gate.

The script only reads and reports; it never rewrites the baseline. Exit code 0
means the ratchet holds, 1 means at least one rule was broken.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXCEPTIONS_PATH = Path(__file__).with_name("file-size-exceptions.txt")
PRODUCT_ROOTS = ("src/runtime", "src/frontend/src")
SUFFIXES = {".c", ".h", ".cpp", ".cc", ".cxx", ".rs"}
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

SOFT_CAP = 800
HARD_TARGET = 1500


def _run_git(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", "-C", str(ROOT), *args],
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )


def _parse_exceptions(text: str, origin: str) -> dict[str, tuple[int, str]]:
    entries: dict[str, tuple[int, str]] = {}
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 2)
        if len(parts) < 2:
            raise SystemExit(f"{origin}:{number}: expected '<path> <ceiling> [reason]'")
        try:
            ceiling = int(parts[1])
        except ValueError as exc:
            raise SystemExit(f"{origin}:{number}: ceiling is not an integer") from exc
        if ceiling <= 0:
            raise SystemExit(f"{origin}:{number}: ceiling must be positive")
        entries[parts[0]] = (ceiling, parts[2] if len(parts) > 2 else "")
    return entries


def _base_ref() -> str | None:
    """Base to compare the ceiling history against.

    Prefer the merge base with origin/main or main (the branch target); fall
    back to HEAD^ so a PR merge ref or a single push still has a baseline.
    """
    if _run_git("rev-parse", "--verify", "HEAD").returncode != 0:
        return None
    for name in ("main", "origin/main"):
        if _run_git("rev-parse", "--verify", name).returncode == 0:
            merged = _run_git("merge-base", "HEAD", name)
            if merged.returncode == 0:
                return merged.stdout.strip()
    if _run_git("rev-parse", "--verify", "HEAD^").returncode == 0:
        return "HEAD^"
    return None


def _base_exceptions(override: str | None = None) -> tuple[str, dict[str, tuple[int, str]]] | None:
    candidates: list[str] = []
    if override is not None:
        candidates.append(override)
    else:
        base = _base_ref()
        if base is not None:
            candidates.append(base)
        if _run_git("rev-parse", "--verify", "HEAD^").returncode == 0:
            candidates.append("HEAD^")
    for candidate in candidates:
        shown = _run_git(
            "show", f"{candidate}:tools/quality/file-size-exceptions.txt"
        )
        if shown.returncode == 0:
            return candidate, _parse_exceptions(
                shown.stdout, f"{candidate}:file-size-exceptions.txt"
            )
    return None


def _product_sources() -> list[tuple[str, Path]]:
    sources: list[tuple[str, Path]] = []
    for root_name in PRODUCT_ROOTS:
        root = ROOT / root_name
        if not root.is_dir():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.suffix.lower() not in SUFFIXES:
                continue
            relative = path.relative_to(ROOT)
            if any(part.lower() in EXCLUDED_DIRS for part in relative.parts[:-1]):
                continue
            sources.append((relative.as_posix(), path))
    return sorted(sources)


def _count_lines(path: Path) -> int:
    try:
        return len(path.read_text(encoding="utf-8", errors="replace").splitlines())
    except OSError:
        return 0


def _report(rows: list[tuple[int, int, str, str]], errors: list[str],
            warnings: list[str], exceptions: int, above_hard: int) -> None:
    print("==> file-size ratchet")
    print(f"    soft cap {SOFT_CAP}, hard target {HARD_TARGET}, "
          f"{len(rows)} file(s) above the soft cap")
    if rows:
        print(f"    {'lines':>7}  {'ceiling':>7}  {'status':<6}  file")
        for lines, ceiling, status, name in rows:
            print(f"    {lines:>7}  {ceiling:>7}  {status:<6}  {name}")
    for message in warnings:
        print(f"warn: {message}")
    for message in errors:
        print(f"error: {message}")
    if errors:
        print(f"file-size: FAIL ({len(errors)} error(s), {exceptions} exception(s), "
              f"{above_hard} above the hard target)")
    else:
        print(f"file-size: PASS ({exceptions} exception(s), {above_hard} above the "
              f"hard target)")


def main(argv: list[str] | None = None) -> int:
    global SOFT_CAP, HARD_TARGET
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--soft", type=int, default=SOFT_CAP, help="soft line cap")
    parser.add_argument("--hard", type=int, default=HARD_TARGET,
                        help="hard target reported for grandfathered files")
    parser.add_argument("--base",
                        help="git revision for the ceiling history "
                             "(default: merge-base with main, then HEAD^)")
    parser.add_argument("--no-ratchet", action="store_true",
                        help="skip the ceiling-history comparison")
    parser.add_argument("--strict-ceilings", action="store_true",
                        help="fail when a ceiling is above the current line count")
    args = parser.parse_args(argv)
    SOFT_CAP = args.soft
    HARD_TARGET = args.hard
    if SOFT_CAP <= 0 or HARD_TARGET < SOFT_CAP:
        parser.error("--soft must be positive and --hard must be >= --soft")

    exceptions = _parse_exceptions(
        EXCEPTIONS_PATH.read_text(encoding="utf-8") if EXCEPTIONS_PATH.is_file() else "",
        "file-size-exceptions.txt",
    )
    errors: list[str] = []
    warnings: list[str] = []
    rows: list[tuple[int, int, str, str]] = []
    seen: set[str] = set()
    above_hard = 0

    for name, path in _product_sources():
        lines = _count_lines(path)
        if name in exceptions:
            seen.add(name)
            ceiling = exceptions[name][0]
            status = "ok"
            if lines > ceiling:
                errors.append(f"{name}: {lines} lines grew past the ceiling "
                              f"{ceiling}; split the file, do not raise the ceiling")
                status = "FAIL"
            elif lines < ceiling:
                message = (f"{name}: ceiling {ceiling} is above the current "
                           f"{lines} lines; lower it to keep the ratchet tight")
                if args.strict_ceilings:
                    errors.append(message)
                    status = "FAIL"
                else:
                    warnings.append(message)
            if lines <= SOFT_CAP:
                errors.append(f"{name}: {lines} lines needs no exception "
                              f"(soft cap {SOFT_CAP}); remove the entry")
                status = "FAIL"
            if ceiling > HARD_TARGET:
                above_hard += 1
        elif lines > SOFT_CAP:
            errors.append(f"{name}: {lines} lines exceeds the soft cap "
                          f"{SOFT_CAP}; split it or add a reviewed exception")
            status = "NEW"
            ceiling = 0
        else:
            continue
        if lines > SOFT_CAP:
            rows.append((lines, ceiling, status, name))

    for name in sorted(set(exceptions) - seen):
        errors.append(f"{name}: exception does not match a product source")

    if not args.no_ratchet:
        baseline = _base_exceptions(args.base)
        if baseline is None:
            warnings.append("no base exception baseline; skipping the "
                            "ceiling-history check (bootstrap)")
        else:
            base, head = baseline
            for name, (ceiling, _reason) in exceptions.items():
                if name in head:
                    if ceiling > head[name][0]:
                        errors.append(f"{name}: ceiling raised from {head[name][0]} "
                                      f"to {ceiling} (base {base}); ceilings may "
                                      f"only go down")
                else:
                    errors.append(f"{name}: new exception versus base {base}; "
                                  f"exceptions may only be removed or lowered")

    rows.sort(reverse=True)
    _report(rows, errors, warnings, len(exceptions), above_hard)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
