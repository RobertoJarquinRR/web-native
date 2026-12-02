# Toolchains

Two lanes build the same source. They differ only in the C/C++ compiler:

| lane | C compiler | C standard | C++ | status |
|---|---|---|---|---|
| clang (reference) | `clang-cl` (LLVM 23+) | C23 (`/std:clatest`) | C++17 | green |
| msvc (fallback) | `cl.exe` (VS 2022/2026 Build Tools) | C17 | C++17 | green |

Both use the MSVC ABI, the Windows SDK headers and the MSVC link libraries.
`clang-cl` needs `vcvars64.bat` exactly like `cl.exe`: the compiler changes,
not the platform toolchain. `rustc` keeps its own linker choice and is
unaffected by this switch.

## Selecting a lane

The library targets take the compiler from CMake; the suite lane takes it
from `WN_CC`. Leaving both unset selects MSVC.

```powershell
# clang lane
$env:CC = "clang-cl"; $env:CXX = "clang-cl"   # CMake targets
$env:WN_CC = "clang-cl"                        # suites
python tools\cli.py build --emit --no-wgpu --clean
python tools\cli.py test all --no-wgpu

# msvc lane (default)
Remove-Item Env:CC, Env:CXX, Env:WN_CC
python tools\cli.py build --emit --no-wgpu --clean
python tools\cli.py test all --no-wgpu
```

`--clean` is required whenever the compiler changes: CMake caches the
compiler in `CMakeCache.txt` and refuses to mix them.

## Why the standard follows the compiler

`src/runtime/CMakeLists.txt` sets `CMAKE_C_STANDARD 23` on the clang lane
and keeps 17 otherwise, and `tools/wn_cli/suites.py` picks `/std:clatest` or
`/std:c17` from the driver name. MSVC's C compiler has no C23 mode, so a
single fixed standard would either drop the clang lane back to C17 or break
the fallback lane.

CMake expresses C23 for clang-cl as `-clang:-std=c23`; `clang-cl` accepts
it, and `__STDC_VERSION__` is `202311L`.

## Version floor

The compiler is coupled to the MSVC STL installed beside it. MSVC 14.52 (VS
18) refuses every clang older than 22 in `yvals_core.h`:

```
error: static assertion failed: error STL1000: Unexpected compiler version,
expected Clang 22 or newer.
```

So the floor is whatever the installed STL demands, not a free choice: clang 20
next to that STL cannot compile a single C++ translation unit, and the failure
lands in `text_directwrite.cpp`, not in the toolchain.

CI pins the compiler instead of following the image. The runner already ships
LLVM 20 at `C:\Program Files\LLVM`, where a plain `choco install llvm` is a
no-op for an installed package, so the clang lane runs
`choco upgrade llvm --version=23.1.3` and then checks the resolved
`clang-cl` against a floor of 22, printing the clang and MSVC toolset versions
before the build starts. Bump the pin here, in the workflow and in
`docs/release-checklist.md` when the image moves to a newer STL.

## Evidence

Measured with clang-cl 23.1.6 against MSVC 14.51 on the same host and commit:

- 229/229 CMake targets, 0 warnings at `/W3`, 0 at `/W4 /WX` for D3D11.
- `test all --no-wgpu` green in C17 and C23, and green on the MSVC lane.
- Pixels: no drift; `-ffp-contract` needed no override.
- Perf: 12/12 wall-clock budgets, no measurable regression (fps, dropped
  frames, seek, UI frame).
- The 17 clang-only warnings the first `/W4 /WX` pass reported are fixed.
- Instrumented run (`-fsanitize=address,undefined -fno-sanitize-recover=all`)
  over the `blob` and `media` suites: 0 findings. That covers the two places
  where a memory error would be a security bug (the blob parser reads bytes it
  does not own) or invisible (frame lifetime across the media worker). One-off
  verification, not a CI lane: the gate does not run sanitizers.

## Open work to drop cl.exe

- [x] CI: `offline-d3d11` runs both lanes as a matrix (`msvc`, `clang`). The
      `vswhere` step stays in both because it provisions the SDK and the CRT,
      which `clang-cl` also uses; it no longer claims to verify the compiler.
      The clang lane pins LLVM itself (see **Version floor**) and refuses to
      build below 22 instead of inheriting the image's LLVM 20.
      The `wgpu` job still runs msvc only.
- [x] Docs: `README.md` requirements, `AGENTS.md`, `docs/release-checklist.md`
      toolchain table and `docs/conventions.md`. The `/W4 /WX` mentions in
      `docs/media-roadmap.md`, `docs/support.md` and `src/runtime/README.md`
      are left alone on purpose: the claim is true on both lanes.
- [ ] Keep the msvc lane for two or three waves as a bisect tool: a failure
      that only appears on one lane is a codegen or header question, not a
      logic one. Remove it in its own commit once the clang lane has run
      green for that long.
- [ ] Optional, separate from the compiler switch: `-Wextra` (measured: 0
      warnings on the engine today, so it is free), sanitizers, `#embed` for
      the generated blob header.

## Not needed

- `include/webnative.h` keeps its `_MSC_VER` check: `clang-cl` defines it,
  so the export macro stays `__declspec(dllexport)`. Do not build the DLL
  with plain `clang` (GNU driver), where `_MSC_VER` is undefined.
- The `#pragma warning(disable : 4702)` in two media tests: `clang-cl`
  accepts the pragma and reports nothing, so they are inert.
- `if(MSVC)` in `src/runtime/CMakeLists.txt`: CMake treats `clang-cl` as an
  MSVC-like toolchain, so the `/W4 /WX` contracts and
  `_CRT_SECURE_NO_WARNINGS` already apply to both lanes.
