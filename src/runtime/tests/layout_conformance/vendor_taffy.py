"""Refresh the vendored Taffy fixture corpus.

Not used by the test run: the suite is offline and reads fixtures/ plus
manifest.json.  Run this only when the pinned Taffy revision changes:

    python vendor_taffy.py --taffy <path-to-taffy-checkout> --commit <sha>

The selection is every browser-captured flex/grid case whose filename marks it
border-box + ltr (*__border_box_ltr.xml).  The other variants duplicate the
same geometry with content-box or RTL, which the v1 contract does not accept.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
from pathlib import Path

REPOSITORY = "https://github.com/DioxusLabs/taffy"
GROUPS = ("flex", "grid")
SUFFIX = "__border_box_ltr.xml"
SELECTION = (
    "tests/xml/{flex,grid}/*__border_box_ltr.xml: border-box, left-to-right "
    "browser capture with a fixed root box"
)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--taffy", required=True, type=Path, help="Taffy checkout")
    parser.add_argument("--commit", help="source commit (default: git rev-parse HEAD)")
    parser.add_argument(
        "--suite",
        type=Path,
        default=Path(__file__).resolve().parent,
        help="suite directory (default: this script's directory)",
    )
    args = parser.parse_args()

    taffy = args.taffy.resolve()
    suite = args.suite.resolve()
    source = taffy / "tests" / "xml"
    if not source.is_dir():
        raise SystemExit(f"no tests/xml under {taffy}")

    commit = args.commit
    if not commit:
        commit = subprocess.run(
            ["git", "-C", str(taffy), "rev-parse", "HEAD"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout.strip()
    if len(commit) != 40 or any(char not in "0123456789abcdef" for char in commit):
        raise SystemExit(f"refusing non-SHA commit {commit!r}")

    fixtures = suite / "fixtures"
    if fixtures.exists():
        shutil.rmtree(fixtures)

    files: list[dict] = []
    totals: dict[str, int] = {}
    for group in GROUPS:
        directory = source / group
        if not directory.is_dir():
            raise SystemExit(f"missing fixture group {directory}")
        totals[group] = len(list(directory.glob("*.xml")))
        target = fixtures / group
        target.mkdir(parents=True, exist_ok=True)
        for path in sorted(directory.glob(f"*{SUFFIX}")):
            destination = target / path.name
            shutil.copyfile(path, destination)
            files.append(
                {"group": group, "name": path.name, "sha256": sha256(destination)}
            )

    license_source = taffy / "LICENSE"
    if license_source.is_file():
        shutil.copyfile(license_source, suite / "LICENSE.taffy")

    manifest = {
        "corpus": "taffy",
        "repository": REPOSITORY,
        "commit": commit,
        "license": "MIT",
        "license_file": "LICENSE.taffy",
        "fixture_root": "tests/xml",
        "selection": SELECTION,
        "source_totals": totals,
        "selected_totals": {
            group: sum(1 for entry in files if entry["group"] == group)
            for group in GROUPS
        },
        "count": len(files),
        "files": files,
    }
    (suite / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    print(
        f"vendored {len(files)} fixtures from {commit}: "
        + ", ".join(f"{group} {manifest['selected_totals'][group]}/{totals[group]}" for group in GROUPS)
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
