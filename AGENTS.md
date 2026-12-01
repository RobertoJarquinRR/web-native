# AGENTS.md

WebNative engine repository: a C17 runtime plus the Rust frontend that compiles
HTML/CSS into the `.wnui` blob (v10) and renders it through the D3D11/wgpu
vtable. Hosts consume `include/webnative.h`; this repository does not build,
link or name a host application.

## Layout

- `src/runtime/` - engine: `core/` (`model`, `layout`, `paint`,
  `hit`, `input`), `document/`, `media/` (`session`, `mf`, `controls`,
  `audio`, `subtitles`), `view/`, `text/`, `renderer/d3d11/`,
  `renderer_wgpu.c`, `wn_app.c`, `host_win32.c`. The file-by-file map is
  `docs/modules.md`.
- `src/runtime/tools/runtime/` - internal reference driver modules;
  `src/runtime/runtime_r2.c` is only the CLI and mode dispatch.
- `src/runtime/media/subtitles/` - SRT/WebVTT parser, cue index, file I/O,
  pool, track set and accessors.
- `src/frontend/` - Rust frontend (`--emit-blob`).
- `include/` - public ABI (frozen); `tools/` - wn-cli and quality gates;
  `docs/`, `spec/`, `benchmarks/`, `archive/` (frozen history).

## Build and test

```powershell
python tools/cli.py build --emit --no-wgpu
python tools/cli.py test all --no-wgpu        # full gate
python tools/cli.py test suite media --no-wgpu
python tools/cli.py test suite dynamic --no-wgpu
python tools/cli.py test suite input --no-wgpu
```

wgpu: `python tools/cli.py setup wgpu` then `python tools/cli.py test all`.
Quality gates (run before every commit):

```powershell
python tools/quality/check_sizes.py
python tools/quality/check_boundaries.py
python tools/quality/check_sources.py
python tools/quality/check_hygiene.py
```

Source lists live once in `tools/sources.json`; CMake and `suites.py` read
it and fail on an unknown or missing entry.

## Ownership and worktrees

- One worktree and one branch per wave under `webnative-wt/<wave>` on
  `refactor/<wave>`. Do not share a hotspot between two agents.
- Only the integration owner edits `src/runtime/CMakeLists.txt` and
  `tools/wn_cli/suites.py`; a module owner never edits those lists.
- Commits: move first (`git mv`), extraction second, evidence third. Never mix
  a move with logic, formatting or a feature.
- Do not commit temporary audit, proposal or scratch documents.

## Evidence gates

- `include/`, ABI v8 and blob v10 are frozen for behavior-preserving refactors.
- Media: all suites, `subtitles_test` 160 checks, pinned blob hashes and the
  dump golden.
- PNG goldens and visual parity must not drift.
- `media_thread_test` is timing-sensitive. If it fails once, rerun it; report
  both results and never hide the failure.

## Hard rules

- No behavior or feature change in a refactor wave.
- Do not touch public headers, blob hashes or generated goldens without a
  separate reviewed decision.
- File-size policy: soft 800 and hard target 1500 non-test lines. Exceptions
  live in `tools/quality/file-size-exceptions.txt`; ceilings may only go down.
- Boundary policy: known cycles are listed in
  `tools/quality/boundary-exceptions.txt`; a new core/media, core/document,
  document/core or registry/MF edge fails the gate.
- No absolute user paths, tokens, machine names or host references in code,
  docs or commits. Write "host".
- Keep build output in `build/` or `%TEMP%`, never in the repository root.
