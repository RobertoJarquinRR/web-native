"""Per-run scratch directories for test artifacts.

Every `test` invocation owns its artifact tree, so two gates running at the
same time (several agents on one machine) never rewrite each other's blobs,
PNGs, reports or compiled test binaries.  A fixed path such as
`src/runtime/tests/<suite>/out` used to make a parallel run fail with
"corrupt node record" errors even though every suite passed on its own.

Layout:

    <base>/run-<pid>-<serial>/<suite>/...     one directory per suite

`<base>` is, in order of precedence:

    1. the `--out-dir` value passed to `wn-cli test ...`,
    2. `WN_TEST_OUT` when set,
    3. `%TEMP%/wn-tests` (or the platform temporary directory).

The run directory is created exclusively: if a stale directory with the same
pid and serial exists it is never reused, so a previous run can never leak an
artifact into a new one.  The CLI prints the directory at the end of every
run, and `WN_TEST_OUT` pins the base when a person wants to keep artifacts in
a known place:

    $env:WN_TEST_OUT = "$env:TEMP\\wn-artifacts"
    python tools/cli.py test all --no-wgpu

Suite fixtures that live in the repository are staged into the run directory
before a generator writes next to them (`suites._stage_page`), so the checkout
itself stays read-only during a test run.
"""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import tempfile

ENV_VAR = "WN_TEST_OUT"

_root: Path | None = None
_serial = 0


def _base_dir() -> Path:
    override = os.environ.get(ENV_VAR)
    if override:
        return Path(override).expanduser()
    return Path(tempfile.gettempdir()) / "wn-tests"


def _create_run_dir(base: Path) -> Path:
    """Exclusive run directory; an existing pid/serial pair is never reused."""
    global _serial
    base.mkdir(parents=True, exist_ok=True)
    while True:
        candidate = base / f"run-{os.getpid()}-{_serial}"
        _serial += 1
        try:
            candidate.mkdir()
        except FileExistsError:
            continue
        return candidate


def configure(path: str | Path | None = None) -> Path:
    """Pins the artifact base for this process and returns the run directory.

    `path` (the CLI `--out-dir`) wins over `WN_TEST_OUT`; None keeps the
    environment or the temporary default.
    """
    global _root
    base = Path(path).expanduser() if path is not None else _base_dir()
    _root = _create_run_dir(base)
    return _root


def root() -> Path:
    """The run directory, created on first use."""
    global _root
    if _root is None:
        return configure()
    return _root


def configured_root() -> Path | None:
    """The run directory when one exists; never creates or configures one.

    The object cache uses this to elide the per-run scratch prefix from its
    keys, so a cold compile and the next run produce the same object key.
    """
    return _root


def suite_dir(name: str) -> Path:
    """Per-suite directory under this run (created on demand)."""
    path = root() / name
    path.mkdir(parents=True, exist_ok=True)
    return path


def stage_tree(source: Path, dest: Path) -> Path:
    """Copies a read-only fixture tree into scratch so generators may write.

    Used for fixture pages whose assets are regenerated next to the HTML (the
    frontend resolves relative image URLs against the page directory).
    """
    if dest.exists():
        shutil.rmtree(dest)
    shutil.copytree(source, dest)
    return dest
