"""Content-addressed object cache shared by every suite compile.

Every suite used to compile the whole runtime into its own obj directory, so the
same translation unit was built once per suite (and several times inside one
suite).  This module compiles a TU at most once per effective input set and
hands the cached object to the linker.

Key
---
The object name is the SHA-256 of:

* the cache format version;
* a compiler identity (cl banner + stats of cl.exe, c1.dll and c2.dll + the
  MSVC and Windows SDK versions from the build environment + INCLUDE + CL);
* the absolute source path, normalized to "<repo>/..." or "<testout>/...";
* the SHA-256 of the source file contents;
* every compile flag and define, in command-line order;
* for each header the source transitively includes, the normalized path and
  the SHA-256 of its contents.

Include directories are deliberately not hashed by name.  Their effect is the
resolved header set above, which is both more precise (a TU that never includes
the suite fixture header is shared across suites) and safe (the scanner
re-resolves every #include against the current search path on each lookup, so a
shadowing file changes the key).

System headers (MSVC, Windows SDK, Program Files) are not hashed; the compiler
identity pins them.

Lookup does no compiling: it hashes the reachable headers, derives the key and
checks <key>.obj.  A miss compiles once with /sourceDependencies and compares
the compiler's include list with the scanner's.  If the compiler saw a
non-system header the scanner missed, the object is used for this link but not
stored, so a scanner gap can never serve a stale object.

Atomicity
---------
Objects are written to a fixed-length temporary name in the cache directory and
moved into place with os.replace (atomic on NTFS).  The object embeds its own
path, so the constant-length temporary name makes every writer's object the same
size (the bytes differ only in that embedded name); a lock is not needed because
all writers produce an equivalent object for the same key.  <key>.json sidecars
(size + dependency list) are written the same way.  A truncated or half-written
object is never visible: readers only open final names and verify the COFF
header and the recorded size.

The directory is disposable: deleting it only costs one cold compile.
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Sequence

from . import testout
from .core import (SHOW_INCLUDES_PREFIX, CliError, get_build_env, get_paths,
                   log_warn, run_cmd, run_cmd_capture)

CACHE_VERSION = "wn-obj-cache/2"
CACHE_DIR = "obj-cache"

_COFF_MACHINES = {
    b"\x64\x86",  # AMD64
    b"\x4c\x01",  # I386
    b"\xaa\x64",  # ARM64
    b"\x64\xaa",  # ARM64EC
}

# #embed resolves its file exactly like a quoted #include, so the scanner treats
# both as dependencies. Without this the cache would key on the header text alone
# and serve an object built from an older blob.
_INCLUDE_RE = re.compile(r'^\s*#\s*(?:include|embed)\s*(?:"([^"]+)"|<([^>]+)>)')
_DYNAMIC_INCLUDE_RE = re.compile(r'^\s*#\s*(?:include|embed)\s+[A-Za-z_]')
_DYNAMIC_TOKEN_RE = re.compile(r'__DATE__|__TIME__|__TIMESTAMP__')

_stats = {"hits": 0, "misses": 0, "uncached": 0}

_context: "_Context | None" = None
_hash_memo: dict[tuple[str, int, int], str] = {}
_includes_memo: dict[tuple[str, int, int], list[tuple[bool, str]] | None] = {}


def _compiler_family(cl: str) -> str:
    """Driver family: 'clang' for clang-cl, 'msvc' for cl.exe.

    The two drivers answer different questions: cl.exe writes a JSON dependency
    report with /sourceDependencies, clang-cl has no such option and reports the
    same include list on stderr through /showIncludes.
    """
    return "clang" if "clang" in Path(cl).name.lower() else "msvc"


@dataclass
class _Scan:
    """Static view of one TU: resolved headers, missing names, all paths."""

    headers: list[tuple[str, str]]
    missing: list[str]
    paths: set[Path]


class _Context:
    """Per-process cache context: compiler id, search roots, cache directory."""

    def __init__(self, cl: str) -> None:
        self.env = {key.upper(): value for key, value in get_build_env().items()}
        self.cl = str(Path(cl).resolve())
        self.system_roots = _system_roots(self.env)
        self.include_env = _include_env(self.env)
        self.cache_dir = get_paths().root / "build" / CACHE_DIR
        self.cache_dir.mkdir(parents=True, exist_ok=True)
        self.family = _compiler_family(self.cl)
        self.compiler_id = self._compiler_id()

    def _compiler_id(self) -> str:
        parts = [CACHE_VERSION, self.cl, self.family]
        # cl.exe keeps its front end and back end in c1.dll/c2.dll; clang-cl
        # carries both in the driver, so the driver stat plus its banner is the
        # whole identity.
        binaries = [("driver", Path(self.cl))]
        if self.family == "msvc":
            binaries += [("c1.dll", Path(self.cl).with_name("c1.dll")),
                         ("c2.dll", Path(self.cl).with_name("c2.dll"))]
        for name, path in binaries:
            try:
                stat = path.stat()
            except OSError:
                parts.append(f"{name}:missing")
                continue
            parts.append(f"{name}:{stat.st_size}:{stat.st_mtime_ns}")
        for key in ("VCTOOLSVERSION", "WINDOWSSDKVERSION",
                    "UNIVERSALCRTSDKSDKVERSION", "VCTOOLSINSTALLDIR",
                    "WINDOWSSDKDIR"):
            parts.append(f"{key}={self.env.get(key, '')}")
        try:
            probe = subprocess.run([self.cl], capture_output=True, text=True)
            lines = (probe.stdout + probe.stderr).splitlines()
        except OSError:
            lines = []
        banner = "clang version" if self.family == "clang" else "Compiler Version"
        parts.append(next((line for line in lines if banner in line), ""))
        parts.append("INCLUDE=" + ";".join(str(path) for path in self.include_env))
        parts.append("CL=" + self.env.get("CL", ""))
        parts.append("_CL_=" + self.env.get("_CL_", ""))
        return hashlib.sha256("\n".join(parts).encode("utf-8")).hexdigest()


def _context_value(cl: str) -> _Context:
    global _context
    if _context is None:
        _context = _Context(cl)
        return _context
    if os.path.normcase(_context.cl) != os.path.normcase(str(Path(cl).resolve())):
        raise CliError("obj-cache: compiler changed during a test run")
    return _context


def summary() -> str:
    """One line with this process's hit/miss counters."""
    return (f"obj-cache: {_stats['hits']} reused, {_stats['misses']} compiled, "
            f"{_stats['uncached']} uncached")


def reset_stats() -> None:
    for key in _stats:
        _stats[key] = 0


def _system_roots(env: dict[str, str]) -> tuple[str, ...]:
    roots = []
    for key in ("VCTOOLSINSTALLDIR", "VCINSTALLDIR", "WINDOWSSDKDIR",
                "UNIVERSALCRTSDKDIR", "PROGRAMFILES", "PROGRAMFILES(X86)",
                "WINDIR"):
        value = env.get(key)
        if not value:
            continue
        roots.append(os.path.normcase(str(Path(value).resolve())) + os.sep)
    return tuple(roots)


def _include_env(env: dict[str, str]) -> tuple[Path, ...]:
    value = env.get("INCLUDE", "")
    return tuple(Path(part) for part in value.split(";") if part.strip())


def _is_system(context: _Context, path: Path) -> bool:
    name = os.path.normcase(str(path))
    return any(name.startswith(root) for root in context.system_roots)


def _norm_path(path: Path) -> str:
    """Stable path token: repository and per-run scratch prefixes are elided."""
    resolved = Path(path).resolve()
    try:
        return "<repo>/" + resolved.relative_to(get_paths().root).as_posix()
    except ValueError:
        pass
    run_root = testout.configured_root()
    if run_root is not None:
        try:
            return "<testout>/" + resolved.relative_to(run_root).as_posix()
        except ValueError:
            pass
    return os.path.normcase(str(resolved)).replace(os.sep, "/")


def _file_hash(path: Path) -> str:
    """SHA-256 of a file, memoized by (path, size, mtime) for this process."""
    try:
        stat = path.stat()
    except OSError as exc:
        raise CliError(f"obj-cache: cannot stat {path}: {exc}") from exc
    token = (str(path), stat.st_size, stat.st_mtime_ns)
    cached = _hash_memo.get(token)
    if cached is not None:
        return cached
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    value = digest.hexdigest()
    _hash_memo[token] = value
    return value


def _includes_of(path: Path) -> list[tuple[bool, str]] | None:
    """Parsed #include and #embed directives of one file (quoted flag + name).

    None means the file uses a macro directive, expands __DATE__/__TIME__ or
    cannot be read; a TU that reaches such a file is compiled but never cached.
    """
    try:
        stat = path.stat()
    except OSError:
        return None
    token = (str(path), stat.st_size, stat.st_mtime_ns)
    if token in _includes_memo:
        return _includes_memo[token]
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        _includes_memo[token] = None
        return None
    if text.startswith("\ufeff"):
        text = text[1:]
    directives: list[tuple[bool, str]] = []
    for line in text.splitlines():
        if _DYNAMIC_TOKEN_RE.search(line) or _DYNAMIC_INCLUDE_RE.match(line):
            _includes_memo[token] = None
            return None
        match = _INCLUDE_RE.match(line)
        if match:
            quoted, angled = match.group(1), match.group(2)
            directives.append((quoted is not None, quoted or angled))
    _includes_memo[token] = directives
    return directives


def _resolve_include(context: _Context, current: Path, name: str, quoted: bool,
                     include_dirs: Sequence[Path]) -> Path | None:
    candidate = Path(name)
    if candidate.is_absolute():
        return candidate.resolve() if candidate.is_file() else None
    search: list[Path] = []
    if quoted:
        search.append(current.parent)
    search.extend(include_dirs)
    search.extend(context.include_env)
    for directory in search:
        found = directory / name
        if found.is_file():
            return found.resolve()
    return None


def _scan(context: _Context, source: Path, include_dirs: Sequence[Path]) -> _Scan | None:
    """Every non-system header reachable from a source, plus missing names."""
    root = source.resolve()
    stack = [root]
    seen: set[Path] = set()
    missing: set[str] = set()
    while stack:
        current = stack.pop()
        if current in seen:
            continue
        seen.add(current)
        if _is_system(context, current):
            continue
        directives = _includes_of(current)
        if directives is None:
            return None
        for quoted, name in directives:
            found = _resolve_include(context, current, name, quoted, include_dirs)
            if found is None:
                missing.add(name)
                continue
            if not _is_system(context, found):
                stack.append(found)
    headers = []
    for path in seen:
        if path == root or _is_system(context, path):
            continue
        headers.append((_norm_path(path), _file_hash(path)))
    headers.sort()
    return _Scan(headers=headers, missing=sorted(missing), paths=seen)


def _cache_key(compiler_id: str, source: Path, flags: Sequence[str],
               scan: _Scan) -> str:
    digest = hashlib.sha256()
    for part in (CACHE_VERSION, compiler_id, _norm_path(source),
                 _file_hash(source)):
        digest.update(part.encode("utf-8"))
        digest.update(b"\0")
    for flag in flags:
        digest.update(flag.encode("utf-8"))
        digest.update(b"\0")
    digest.update(b"headers\0")
    for path, content in scan.headers:
        digest.update(path.encode("utf-8"))
        digest.update(b"\0")
        digest.update(content.encode("utf-8"))
        digest.update(b"\0")
    digest.update(b"missing\0")
    for name in scan.missing:
        digest.update(name.encode("utf-8"))
        digest.update(b"\0")
    return digest.hexdigest()


def _valid_object(path: Path, expected_size: int | None = None) -> bool:
    try:
        stat = path.stat()
    except OSError:
        return False
    if stat.st_size <= 20:
        return False
    if expected_size is not None and stat.st_size != expected_size:
        return False
    try:
        with path.open("rb") as handle:
            head = handle.read(4)
    except OSError:
        return False
    if head[:2] not in _COFF_MACHINES:
        return False
    return int.from_bytes(head[2:4], "little") > 0


def _meta_size(path: Path) -> int | None:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    size = data.get("size")
    return size if isinstance(size, int) else None


def _atomic_write(path: Path, payload: bytes) -> None:
    temp = path.with_name(f"tmp-{os.getpid():08x}-{uuid.uuid4().hex[:8]}.json")
    try:
        temp.write_bytes(payload)
        os.replace(temp, path)
    except OSError:
        temp.unlink(missing_ok=True)
        raise


def _temp_object(cache_dir: Path) -> Path:
    # Constant name length: the object embeds this path, so a writer-independent
    # size keeps the cached size check stable across concurrent gates.
    return cache_dir / f"tmp-{os.getpid():08x}-{uuid.uuid4().hex[:8]}.obj"


def _reported_includes(dep_json: Path) -> set[str] | None:
    try:
        data = json.loads(dep_json.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    includes = data.get("Data", {}).get("Includes")
    if not isinstance(includes, list):
        return None
    result: set[str] = set()
    for entry in includes:
        raw = entry if isinstance(entry, str) else entry.get("Path")
        if not raw:
            continue
        path = Path(raw)
        if not path.is_absolute():
            path = dep_json.parent / path
        try:
            result.add(os.path.normcase(str(path.resolve())))
        except OSError:
            continue
    return result


def _reported_includes_show_includes(stderr: str, cwd: Path) -> set[str] | None:
    """Include list from a /showIncludes report.

    clang-cl prints one line per header on stdout, indented by depth and in the
    same wording cl.exe uses. None means the compiler printed no report at all,
    so the caller must not cache an object it cannot validate.
    """
    result: set[str] = set()
    found = False
    for line in stderr.splitlines():
        stripped = line.strip()
        if not stripped.startswith(SHOW_INCLUDES_PREFIX):
            continue
        found = True
        raw = stripped[len(SHOW_INCLUDES_PREFIX):].strip()
        if not raw:
            continue
        path = Path(raw)
        if not path.is_absolute():
            path = cwd / path
        try:
            result.add(os.path.normcase(str(path.resolve())))
        except OSError:
            continue
    return result if found else None


def _compile_uncached(context: _Context, source: Path, flags: Sequence[str],
                      include_dirs: Sequence[Path]) -> Path:
    """Compile a TU whose includes cannot be resolved statically."""
    temp_obj = _temp_object(context.cache_dir)
    command = [context.cl, *flags,
               *[f"/I{directory}" for directory in include_dirs],
               "/c", f"/Fo{temp_obj}", str(source)]
    run_cmd(command, cwd=context.cache_dir, use_build_env=True)
    return temp_obj


def object_file(cl: str, source: Path, cflags: Sequence[str],
                includes: Sequence[Path]) -> Path:
    """Return a cached object for one TU, compiling it only on a miss."""
    context = _context_value(cl)
    source = Path(source).resolve()
    if not source.is_file():
        raise CliError(f"obj-cache: source not found: {source}")
    include_dirs = [Path(path).resolve() for path in includes]
    scan = _scan(context, source, include_dirs)
    if scan is None:
        _stats["uncached"] += 1
        return _compile_uncached(context, source, cflags, include_dirs)

    key = _cache_key(context.compiler_id, source, cflags, scan)
    obj = context.cache_dir / f"{key}.obj"
    meta = context.cache_dir / f"{key}.json"
    if _valid_object(obj, _meta_size(meta)):
        _stats["hits"] += 1
        return obj

    _stats["misses"] += 1
    temp_obj = _temp_object(context.cache_dir)
    dep_json = context.cache_dir / f"tmp-{os.getpid():08x}-{uuid.uuid4().hex[:8]}.json"
    use_deps_json = context.family == "msvc"
    command = [context.cl, *cflags,
               *[f"/I{directory}" for directory in include_dirs],
               "/c"]
    command += (["/sourceDependencies", str(dep_json)] if use_deps_json
                else ["/showIncludes"])
    command += [f"/Fo{temp_obj}", str(source)]
    keep_temp = False
    try:
        completed = run_cmd_capture(command, cwd=context.cache_dir,
                                    use_build_env=True)
        reported_paths = (_reported_includes(dep_json) if use_deps_json
                          else _reported_includes_show_includes(
                              completed.stdout + completed.stderr,
                              context.cache_dir))
        if reported_paths is None:
            log_warn(f"obj-cache: no include report for {source.name}; "
                     "object is not cached")
            keep_temp = True
            return temp_obj
        reported = {path for path in reported_paths
                    if not _is_system(context, Path(path))}
        scanned = {os.path.normcase(str(path)) for path in scan.paths}
        unexpected = reported - scanned
        if unexpected:
            example = ", ".join(sorted(unexpected)[:3])
            log_warn(f"obj-cache: include scanner missed {example} for "
                     f"{source.name}; object is not cached")
            keep_temp = True
            return temp_obj
        try:
            os.replace(temp_obj, obj)
        except OSError:
            if _valid_object(obj):
                temp_obj.unlink(missing_ok=True)
            else:
                raise
        try:
            _atomic_write(meta, json.dumps({
                "size": obj.stat().st_size,
                "source": _norm_path(source),
                "deps": scan.headers,
                "missing": scan.missing,
            }).encode("utf-8"))
        except OSError:
            pass
        return obj
    finally:
        dep_json.unlink(missing_ok=True)
        if not keep_temp and temp_obj.exists():
            temp_obj.unlink(missing_ok=True)
