# Toolchain

One compiler builds this project: `clang-cl` from LLVM, with C23 as the only C
standard. `cl.exe` was the reference until 2026-12-02; it is gone, and so is the
C17 language mode.

| | |
|---|---|
| C compiler | `clang-cl` (LLVM 23+) |
| C standard | C23 (`/std:clatest`, `__STDC_VERSION__` 202311L) |
| C++ | C++17 |
| Platform toolchain | MSVC Build Tools: SDK headers, CRT and linker |

`clang-cl` keeps the MSVC ABI and the MSVC link libraries, so it still needs
`vcvars64.bat` exactly like `cl.exe` did. What changed is the compiler, not the
platform: the Build Tools stay installed. `rustc` keeps its own linker choice.

## Building

```powershell
$env:CC = "clang-cl"; $env:CXX = "clang-cl"   # CMake targets
$env:WN_CC = "clang-cl"                        # suites
python tools\cli.py build --emit --clean
python tools\cli.py test all
```

`WN_CC` defaults to `clang-cl`; it stays as an escape hatch for a later
compiler, not as a supported lane. `--clean` is required whenever the compiler
changes: CMake caches it in `CMakeCache.txt` and refuses to mix.

## How C23 is selected

`src/runtime/CMakeLists.txt` sets `CMAKE_C_STANDARD 23`, which CMake expresses
for clang-cl as `-clang:-std=c23`. The suite lane passes `/std:clatest`
directly. Both land on `__STDC_VERSION__ == 202311L`, and the C++ translation
units stay on `/std:c++17`.

## Version floor

The compiler is coupled to the MSVC STL installed beside it. MSVC 14.52 (VS 18)
refuses every clang older than 22 in `yvals_core.h`:

```
error: static assertion failed: error STL1000: Unexpected compiler version,
expected Clang 22 or newer.
```

So the floor is whatever the installed STL demands, not a free choice: clang 20
next to that STL cannot compile a single C++ translation unit, and the failure
lands in `text_directwrite.cpp`, not in the toolchain.

CI pins the compiler instead of following the image. The runner ships LLVM 20 at
`C:\Program Files\LLVM`, where a plain `choco install llvm` is a no-op for an
installed package, so the job runs `choco upgrade llvm --version=23.1.3` and
then checks the resolved `clang-cl` against a floor of 22, printing both
versions before the build starts. Bump the pin here, in the workflow and in
`docs/release-checklist.md` when the image moves to a newer STL.

## Evidence

- 229/229 CMake targets, 0 warnings at `/W3` and 0 at `/W4 /WX` for D3D11.
- `test all` green. Pixels: no drift, and `-ffp-contract` needed no override.
- Perf: 12/12 wall-clock budgets, no measurable regression against the retired
  msvc lane (fps, dropped frames, seek, UI frame).
- 17 clang-only warnings fixed, and 69 implicit conversions fixed under
  `-Wconversion`, which the gate now enforces on every C translation unit.
- The builtin document is embedded with `#embed`: the generated header is 11
  lines instead of 1219, and `objcache` treats the directive as a dependency, so
  a new blob invalidates the objects that read it.
- Instrumented run (`-fsanitize=address,undefined -fno-sanitize-recover=all`)
  over the `blob` and `media` suites: 0 findings.

## Sanitizers

The `sanitizers` CI job runs the two suites that matter most under
AddressSanitizer and UBSan on every push and pull request. It is not a separate
build of the product: it is a diagnostic run. The concurrency group is keyed by
commit, so both events share one live run.

| suite | why |
|---|---|
| `blob` | parses bytes it does not own, so an out-of-range offset is a security bug |
| `media` | shares frame lifetime across threads, where a use-after-free is invisible otherwise |

Locally:

```powershell
$env:PATH = "C:\Program Files\LLVM\bin;C:\Program Files\LLVM\lib\clang\23\lib\windows;" + $env:PATH
$env:WN_SANITIZE = "address,undefined"
python tools\cli.py test suite blob
python tools\cli.py test suite media
```

`test all` and `test perf` refuse to run with `WN_SANITIZE` set: the first would
re-run the whole gate instrumented, and the second would measure the sanitizer
instead of the code.

The lane needs `/MD` (ASan has no static-CRT support) and `/Zi` plus `/DEBUG`
(without symbols a report says `exe+0x1400020fb`, not `wn_blob.c:214`). Leaks
are out of scope: ASan on Windows does not report them, and the module live
counters plus the `bench` RSS already cover that.

## Why there is no second compiler

Keeping `cl.exe` would have meant C17-only source, a `#if` for every C23 idiom,
`#embed` behind `__has_embed`, and two CI lanes. The only thing it bought was
differential codegen: a second compiler to A/B a suspected codegen bug.

The measurement that settled it: during the migration the clang lane reported 86
issues in this source (17 warnings plus 69 implicit conversions) and the msvc
lane reported none. The defences that actually cover a codegen suspicion are
already here, and they are stronger:

- ASan and UBSan find undefined behaviour directly instead of inferring it from
  a second compiler.
- 17 pinned blob hashes detect any behavioural drift in the compiled document.
- Pixel goldens detect any drift in the float path.

Contingency if a codegen bug is ever suspected: build the same translation unit
at `-O0` and `-O2`, run it under ASan, and compare against the pinned artefacts.
Do not reintroduce a second compiler and a C17 constraint to get the A/B back.

## C23 in this tree

In use:

- `#embed` for the builtin document, so the header is a directive.
- `static_assert` instead of `_Static_assert`. The size contracts on the blob
  records are the reason it is everywhere.
- `thread_local` instead of `__declspec(thread)` for the last-error buffer and
  the blob diagnostic cache.

Considered and not adopted, with the reason:

- `nullptr`: the tree uses `NULL` consistently. Mixing both is worse than
  either, and a mechanical swap prevents no failure.
- `[[nodiscard]]` on `wn_status`: several call sites ignore the status of a
  cleanup call on purpose. The attribute needs an audit of every one of them
  before it stops being noise.
- `constexpr`: the remaining `#define`s are public ABI macros or live in
  preprocessor contexts, where an object cannot go.
- `enum : type` for the internal masks: the casts in `geom.c` stay, because
  integer promotion turns a small unsigned enum back into `int` for `~`, so a
  fixed underlying type would not remove them.

## Not needed

- `include/webnative.h` keeps its `_MSC_VER` check: `clang-cl` defines it, so
  the export macro stays `__declspec(dllexport)`. Do not build the DLL with
  plain `clang` (GNU driver), where `_MSC_VER` is undefined.
- The `#pragma warning(disable : 4702)` in two media tests: `clang-cl` accepts
  the pragma and reports nothing, so they are inert.
- `if(MSVC)` in `src/runtime/CMakeLists.txt`: CMake treats `clang-cl` as an
  MSVC-like toolchain, so the `/W4 /WX` contracts and
  `_CRT_SECURE_NO_WARNINGS` already apply.

## Open work

- [ ] Optional: `-Wextra` (measured at 0 warnings on the engine, so it is free).
