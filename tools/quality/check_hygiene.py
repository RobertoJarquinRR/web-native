#!/usr/bin/env python3
"""Diff hygiene gate: no user paths, secrets, machine names or host names.

Scans only the added lines of a git diff, so the checked-in history does not
need a baseline rewrite. Run it on a range (CI), on the index, or on the
working tree:

    python tools/quality/check_hygiene.py --range HEAD^..HEAD
    python tools/quality/check_hygiene.py --staged
    python tools/quality/check_hygiene.py --worktree

The default resolves the merge base with origin/main or main, then falls back
to HEAD^..HEAD, then to the working tree. A line containing the marker
"hygiene-allow" is skipped on purpose. The script never edits files.

Exit code 0 means clean, 1 means at least one finding, 2 means git failed.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")

# Host markers are assembled from parts so this gate does not trip on its own
# source when it scans a diff that adds it.
_HOST_MARKERS = (
    "proyects" + r"[\\/]+" + "gallery",
    "gallery" + "-wt",
    "webnative" + "gallery",
    "media" + "library",
)

PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("user-path", re.compile(r"(?i)\b[a-z]:[\\/]users[\\/][^\\/\s\"']+")),
    ("home-path", re.compile(r"/(?:Users|home)/[^/\s\"']+/")),
    ("token", re.compile(
        r"\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|"
        r"sk-[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16}|"
        r"xox[baprs]-[A-Za-z0-9-]{10,})\b")),
    ("private-key", re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("secret-assignment", re.compile(
        r"(?i)\b(?:password|passwd|secret|api[_-]?key|access[_-]?token|"
        r"client[_-]?secret)\b\s*[:=]\s*[\"'][^\"']{8,}[\"']")),
    ("machine-name", re.compile(r"\b(?:DESKTOP|LAPTOP|WIN)-[A-Z0-9]{4,}\b")),
    ("unc-path", re.compile(r"\\\\[A-Za-z0-9._-]+\\[A-Za-z0-9$._-]+")),
    ("host-reference", re.compile(
        "(?i)(?:" + "|".join(_HOST_MARKERS) + ")")),
)


def _git(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", "-C", str(ROOT), *args],
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )


def _default_range() -> str | None:
    for base in ("main", "origin/main"):
        merged = _git("merge-base", "HEAD", base)
        if merged.returncode == 0:
            return f"{merged.stdout.strip()}..HEAD"
    if _git("rev-parse", "--verify", "HEAD^").returncode == 0:
        return "HEAD^..HEAD"
    return None


def _diff(args: argparse.Namespace) -> str:
    command = ["diff", "--no-color", "--unified=0"]
    if args.range is not None:
        command.append(args.range)
    elif args.staged:
        command.append("--cached")
    elif args.worktree:
        command.append("HEAD")
    else:
        resolved = _default_range()
        if resolved is None:
            command.append("HEAD")
        else:
            command.append(resolved)
    result = _git(*command)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise SystemExit(2)
    return result.stdout


def _scan(diff_text: str) -> list[tuple[str, int, str, str]]:
    findings: list[tuple[str, int, str, str]] = []
    current: str | None = None
    new_line = 0
    for raw in diff_text.splitlines():
        if raw.startswith("+++ b/"):
            current = raw[6:]
            continue
        if raw.startswith("+++ /dev/null"):
            current = None
            continue
        hunk = HUNK_RE.match(raw)
        if hunk is not None:
            new_line = int(hunk.group(1))
            continue
        if not raw.startswith("+") or raw.startswith("+++"):
            if raw.startswith(" "):
                new_line += 1
            continue
        content = raw[1:]
        if current is not None and "hygiene-allow" not in content:
            for name, pattern in PATTERNS:
                for match in pattern.finditer(content):
                    findings.append((current, new_line, name, match.group(0)))
        new_line += 1
    return findings


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--range", help="git diff range, for example HEAD^..HEAD")
    group.add_argument("--staged", action="store_true",
                       help="scan the index (git diff --cached)")
    group.add_argument("--worktree", action="store_true",
                       help="scan the working tree against HEAD")
    args = parser.parse_args(argv)

    findings = _scan(_diff(args))
    print("==> diff hygiene")
    if not findings:
        print("    no absolute user paths, tokens or host references in added lines")
        print("hygiene: PASS")
        return 0

    unique = sorted(set(findings))
    for path, line, rule, match in unique:
        print(f"    {path}:{line}: {rule}: {match}")
    print(f"hygiene: FAIL ({len(unique)} finding(s))")
    return 1


if __name__ == "__main__":
    sys.exit(main())
