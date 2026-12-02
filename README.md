# webnative

Motor experimental de **HTML + CSS a UI nativa GPU**, sin navegador, sin
WebView, sin Skia y sin Electron.

El contrato central es el **documento `.wnui`** (blob v10): el frontend Rust lo
produce en build time desde HTML/CSS, y el motor calcula layout, estado y
pintado en runtime sobre una vtable de backend. El backend de producto es
**D3D11** en Windows; **wgpu-native** (D3D12 / Vulkan / Metal) sigue en el
árbol como alternativa, pero está parkeado. La página builtin va embebida como
blob en la DLL y la carga el mismo loader que un consumidor.

> **Estado (2026-11-30, base `558024f`):** blob **v10**, ABI **C 8**
> (`WN_MEDIA_ABI_VERSION 1`), 12 suites de gate y conformidad de layout
> **196/201**. El runtime es blob-only: el frontend Rust produce `.wnui` con
> `--emit-blob` y el builtin es un blob embebido. `wnui-dump` imprime una
> proyección de debug (texto o `--json`) que **no es un contrato**.

> **R1 está archivado.** La primera prueba —hornear un `display_list.json`
> post-layout en un `.exe` estático— duplicaba renderizador y layout. Vive en
> [`archive/r1-static/`](archive/r1-static/README.md) como referencia histórica,
> fuera del producto y de los tests.

> **Origen:** nació como un experimento personal para usar HTML/CSS como
> lenguaje de vista de apps desktop nativas, sin el peso de Electron/WebView y
> sin aprender otro framework de UI. La historia completa está en
> [`docs/origin.md`](docs/origin.md).

## Tres capas

```
HTML/CSS ──> frontend Rust ──> documento .wnui (blob v10) ──> runtime C
             build time        contrato binario            layout · estado · paint
             --emit-blob       + builtin embebido          renderer · ABI C
```

1. **Frontend (Rust).** Parsea HTML/CSS, resuelve la cascada y escribe el blob.
   Es el único compilador; no se distribuye con el runtime.
2. **Documento.** El `.wnui` es el contrato: nodos, strings, clases, reglas,
   tokens, estados, inputs, media y stops de gradiente. Cualquier lenguaje
   puede producirlo o leerlo.
3. **Runtime (C17).** Carga el blob, calcula layout, mantiene el estado, pinta
   en GPU y expone la ABI C. No parsea HTML/CSS ni conoce el modo
   standalone/embedded.

La lógica de negocio vive en el **host**; el motor solo pone la vista y los
eventos.

## Qué es / Qué no es

| Es                                                    | No es                            |
| ----------------------------------------------------- | -------------------------------- |
| Una plataforma de UI nativa con HTML/CSS como vista   | Un navegador o un WebView        |
| Un motor C pequeño con ABI C para hosts C#/C/C++/Rust | Un motor JS o una plataforma web |
| Layout, grid, scroll, imágenes, texto y vídeo en GPU  | Un visor de webs content-heavy   |
| Un subset cerrado y medible                           | "Soportar toda la web"           |

## Estado

| Capa | Estado |
|---|---|
| Frontend **Rust** (canónico) | ✅ parse, cascada, clases, tokens, gradientes, `calc()`; emite blob v10 |
| Documento `.wnui` (blob v10) | ✅ registro de nodo de **404 B**; `CLASSES`, `RULES`, `TOKENS`, `STOPS`; `min/max`, `aspect-ratio` y `calc()` |
| Runtime C | ✅ layout block/flex/grid, scroll, imágenes, texto, estados, clases, tokens, gradientes |
| ABI C **8** | ✅ standalone (`wn_app_*`) y embedded (`wn_view_*`); media en `WN_MEDIA_ABI_VERSION 1` |
| Renderer | ✅ D3D11 (producto, Windows); wgpu-native compila y sirve de fallback, parkeado |
| Media | ✅ Media Foundation (H.264/HEVC), WASAPI, subtítulos SRT/WebVTT y barra nativa; ver límites |
| Herramienta | ✅ `runtime_r2`, `wnui-dump`, `wn-cli` (build/run/test/bench/setup) |
| AOT HTML → `.exe` | 🗄️ archivado en `archive/r1-static` (histórico) |

Los límites concretos —CSS, media y plataforma— están cerrados y fechados en
[`docs/limitations.md`](docs/limitations.md). El mapa del código está en
[`docs/modules.md`](docs/modules.md).

## Números actuales

| Medida | Valor | Evidencia |
|---|---:|---|
| Conformidad de layout (corpus Taffy) | **196/201** (1081 skipped, 5 failed) | assert del gate + corrida del 2026-11-30 (43,5 s) |
| Suites del gate | 12 | `tools/wn_cli/commands/test.py` |
| Gate completo `test all --no-wgpu` | ~7 min (395 s hasta la suite media) | medición local del 2026-11-30, no un umbral de CI |
| Blob | v10, nodo 404 B | `WN_BLOB_VERSION`, [`blob-v10.md`](docs/blob-v10.md) |
| ABI | C 8; media 1 | `include/webnative.h`, `include/webnative_media.h` |
| Excepciones de tamaño | 10 (1 por encima del cap duro) | `tools/quality/file-size-exceptions.txt` |
| Aristas de frontera conocidas | 12 | `tools/quality/boundary-exceptions.txt` |
| Unidades del manifiesto | 115 archivos, 14 grupos, 6 sets | `tools/sources.json` |

Los 5 fallos de conformidad son casos del corpus que el motor todavía no
resuelve; el gate fija el marcador y solo permite subirlo. No son un gate de
píxeles: la paridad visual contra Chromium no tiene runner hoy (ver
limitaciones).

La última ejecución completa en esta máquina (2026-11-30, bajo carga) se
detuvo en la suite `media`: `media_bench` no alcanzó 29 fps sostenidos a
1080p ni el frame de UI por debajo de 16 ms. Es un umbral de rendimiento, no
de corrección. `layout_conformance` se ejecutó aparte y dio 196/201; `dump` no
llegó a ejecutarse en esa pasada.

## Construir y ejecutar el gate

Requisitos: Windows 10/11 x64, Visual Studio 2022/2026 Build Tools (C++ x64:
aportan los headers del SDK, la CRT y el linker que usan los dos carriles),
Rust stable y Python 3.12. El compilador por defecto es MSVC; el carril con
clang-cl, cómo elegirlo y el estado de la migración están en
`docs/toolchain.md`.

```powershell
# 1. Dependencia nativa opcional de wgpu (solo si se compila con wgpu)
python tools\cli.py setup wgpu

# 2. Frontend Rust + blob builtin + runtime + DLL (D3D11, sin wgpu)
python tools\cli.py build --emit --no-wgpu

# 3. Gate completo (12 suites: Rust, ABI, css, fidelity, dynamic, input,
#    offscreen, text, blob, media, dump, layout conformance)
python tools\cli.py test all --no-wgpu

# Suites sueltas
python tools\cli.py test suite media --no-wgpu
python tools\cli.py test suite layout_conformance --no-wgpu

# Calidad del árbol (rápidos, sin red)
python tools\quality\check_sizes.py
python tools\quality\check_boundaries.py
python tools\quality\check_sources.py
python tools\quality\check_hygiene.py --range main..HEAD
```

`test all` necesita los binarios: si falta
`src/runtime/build/release/runtime_r2.exe`, el gate falla con un mensaje
explícito en vez de compilar por su cuenta. wgpu se activa con
`python tools\cli.py setup wgpu` y `test all` sin `--no-wgpu`. Los rótulos de
las suites 9 y 10 (`blob v8`, `media v1 phase A`) son históricos: cubren el
loader v10 y la fase completa de media.

Render offscreen de la UI staged:

```powershell
python tools\cli.py run -- --render 1280 800 out.png
```

## Estructura

```
src/
  frontend/           frontend canónico en Rust (parse, style, emit, cli)
  runtime/            motor C17: core, document, media, view, app, text, renderer
  ir/                 histórico del IR retirado (no producción)
include/              ABI pública congelada (webnative.h, webnative_media.h)
tools/
  cli.py              entry point de build/run/test/bench/setup
  quality/            gates de tamaño, fronteras, manifiesto e higiene
  sources.json        única lista de unidades de traducción
benchmarks/           paridad de frontends, paridad visual y métricas
spec/                 fixtures originales del contrato
docs/                 arquitectura, blob, ABI, módulos, límites y convenciones
archive/              historia congelada (R1, frontends legacy, experimentos)
third_party/          wgpu-native v29.0.1.1 (headers; DLL vía setup)
```

`src/runtime` se organiza en `core/` (modelo, layout, paint, hit, input),
`document/` (loader y blob), `media/` (sesión, MF, controles, audio,
subtítulos), `view/` (API embedded), `wn_app*` (standalone), `text/` y
`renderer/`. El mapa archivo por archivo está en [`docs/modules.md`](docs/modules.md).

## Documentación

- [`docs/limitations.md`](docs/limitations.md) — límites cerrados y fechados.
- [`docs/modules.md`](docs/modules.md) — mapa de módulos, ratchet y fronteras.
- [`docs/origin.md`](docs/origin.md) — por qué existe el proyecto.
- [`docs/subset-v1.md`](docs/subset-v1.md) — contrato HTML/CSS v1.
- [`docs/support.md`](docs/support.md) — matriz de soportado / no soportado.
- [`docs/architecture.md`](docs/architecture.md) — capas, contratos y flujo.
- [`docs/wnui-format.md`](docs/wnui-format.md) — secciones del blob y `wnui-dump`.
- [`docs/blob-v10.md`](docs/blob-v10.md) — formato vigente (v8/v9 son históricos).
- [`docs/quality.md`](docs/quality.md) — gates y cómo actualizar baselines.
- [`docs/media-v1.md`](docs/media-v1.md) — contrato de `<video>`, audio y subtítulos.
- [`docs/abi.md`](docs/abi.md) — ABI C y reglas de compatibilidad.
- [`src/runtime/README.md`](src/runtime/README.md) — runtime R2 y sus suites.
- [`archive/benchmarks-r1/SPEC.md`](archive/benchmarks-r1/SPEC.md) — subset de paridad congelado (histórico).
- [`docs/conventions.md`](docs/conventions.md) — nombres y reglas del repo.

## Principios

1. **Sin navegador.** Nada de WebView, Chromium, Skia ni Electron.
2. **El documento `.wnui` es el contrato.** Cualquier lenguaje puede producir
   o consumir el blob.
3. **Build time vs runtime.** El frontend compila en build time; el `.exe` no
   depende de Python ni de Rust.
4. **Paridad medible.** Mismo input → mismo blob → mismos píxeles; cuando no
   hay runner, se dice.
5. **Subset cerrado.** Fuera del contrato = diagnóstico, no silencio.

## Licencia

MIT. Ver `LICENSE` y `THIRD_PARTY_NOTICES.md` para las dependencias
(wgpu-native y Gumbo).
