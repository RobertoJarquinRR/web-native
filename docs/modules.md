# Mapa de módulos (M0-M2)

Estado tras las olas M0 (guardrails), M1 (herramienta y subtítulos) y M2
(renderer D3D11 y manifiesto de fuentes). El objetivo es que cada archivo
tenga una responsabilidad nombrable y que las fronteras se puedan comprobar con
`tools/quality/check_boundaries.py`. No cambia la ABI, ni el blob, ni el
comportamiento.

## Motor

```
src/runtime/
  runtime_r2.c            CLI, carga del documento, ciclo de vida y dispatch
  tools/runtime/          módulos internos de la herramienta de referencia
    runtime_private.h     superficie privada compartida (no SDK)
    state.c               estado del programa (core, documento, opciones)
    support.c             reloj, escape JSON, parseo de tamaños
    render.c              vista offscreen y readback PNG
    report.c              informe de layout, resumen y dump
    fixtures.c            búsqueda de nodos de los fixtures con nombre
    states.c              barrido hover/press/selected
    window.c              ventana Win32, mensajes y loop de frames
    demo_dynamic.c        demo de 11 etapas (--dynamic)
    input.c               demo de 10 etapas (--input)
  core/                   modelo, layout, paint, input, hit test, scroll
  document/               blob .wnui y ownership del documento
  media/
    media_core.c          sesión, worker, reloj y ABI media
    media_mf.c/.h         proveedor Media Foundation
    media_registry.c      cadena de proveedores
    media_controls.c/.h   controles nativos de <video>
    subtitles/            parser SRT/WebVTT (E7a)
      subtitles_internal.h  structs y helpers privados del módulo
      parse.c             tokenizer, UTF-8, timestamps, bloques
      index.c             merge sort, índice max-end y lookups
      io.c                carga de archivo y liberación
      pool.c              asignación y contadores live de test
      api.c               accessors de solo lectura
  text/                   contrato de texto y backend DirectWrite
  renderer/d3d11/         backend D3D11 (M2)
    internal.h            tipos privados (WnD3D11, imagen, vídeo, capas)
    renderer.c            vtable wn_renderer, upload de frame y teardown
    device.c              dispositivo, swapchain, render target, buffers, resize
    pipelines.c           fuentes HLSL y pipeline state objects
    images.c              decode WIC y caché LRU de imágenes
    text.c                subida del atlas de glifos
    video.c               sink, anillo de texturas, YUV y constantes por draw
    video_import.c        import D3D11VA (video processor y superficies)
    layers.c              targets offscreen por profundidad de grupo
    draw.c                scissor, draws por rango y replay por capas
    render.c              un frame: clear, pasadas planas y present
    readback.c            captura BGRA y PNG vía WIC
  wn_view.c/.h            API embedded
  wn_app.c/.h             capa de app standalone
  host_win32.c            ventana, WndProc, DPI, IME
```

`include/webnative.h` y `include/webnative_media.h` siguen congelados. Nada de
`tools/runtime/`, de `media/subtitles/` ni de `renderer/d3d11/` se exporta
desde `webnative.dll`: `wn_renderer.h` es la única frontera del renderer y su
vtable no cambió.

## Fronteras de M1

- `runtime_r2.c` era 1.745 líneas y mezclaba CLI, render, informes, estados,
  ventana, demos e input. Ahora es el dueño del CLI y del ciclo de vida; cada
  forma de salida tiene su módulo.
- El estado compartido (`g_core`, `g_document`, contadores de vértices,
  opciones de ejecución) vive en `tools/runtime/state.c` y se declara en
  `runtime_private.h`. No hay variables globales ocultas en los módulos.
- La salida se preservó: `--render`, `--report`, `--states`, `--dynamic`,
  `--input`, `--frames`, `--dump` y `--help` producen el mismo stdout (salvo
  tiempos), el mismo JSON (salvo tiempos) y PNG byte a byte idénticos.
- `media_subtitles.c` era 1.115 líneas. El parser quedó en `parse.c`; el
  orden/índice y las consultas en `index.c`; la lectura de archivo y el free en
  `io.c`; la asignación y contadores en `pool.c`; los accessors en `api.c`.

## Fronteras de M2: renderer D3D11

`renderer_d3d11.c` era un único archivo de 3.348 líneas con device, shaders,
pipelines, imágenes, texto, vídeo, D3D11VA, capas, draws, readback y la vtable.
Ahora son once unidades y un header privado; ninguna pasa el cap blando de 800
líneas.

| Módulo | Líneas | Responsabilidad |
|---|---:|---|
| `internal.h` | 270 | `WnD3D11`, `WnD3D11Image`, `WnD3D11VideoTexture`, `WnD3D11LayerTarget` y la superficie privada entre módulos. |
| `renderer.c` | 222 | `wn_renderer_d3d11()`, `g_d3d11_ops`, upload del display list, destroy, getters, error y accessor del sink. Es el único TU con `initguid.h`. |
| `device.c` | 639 | `D3D11CreateDevice` (hardware, WARP como fallback explícito), swapchain flip/discard, render target offscreen, buffers dinámicos, sampler/blend/raster y resize. |
| `pipelines.c` | 352 | Shaders HLSL (sólido, texto, imagen, vídeo RGBA/YUV, composición) y creación de VS/PS/input layout. |
| `images.c` | 288 | Decode WIC a RGBA8 y caché LRU por ruta con presupuesto (`WN_IMAGE_CACHE_MB`). |
| `text.c` | 62 | Subida del atlas R8 de glifos (serial + puntero como invalidación). |
| `video.c` | 575 | Sink E4/E5c, anillo de 4 texturas, upload NV12/P010/RGBA, matriz BT.601/709/2020 y constantes por draw. |
| `video_import.c` | 363 | Import D3D11VA: enumerador/procesador de vídeo, color space y pool de superficies del decoder. |
| `layers.c` | 86 | Target RGBA8 por profundidad de anidamiento para grupos de opacidad. |
| `draw.c` | 259 | Scissor, draws por rango (sólido, imagen, glifo, vídeo), orden de pasadas y replay por comandos de capa. |
| `render.c` | 269 | Frame: clear, viewport, pasadas planas o por capas, captura opcional y present. |
| `readback.c` | 105 | Copia a staging, map y PNG BGRA con WIC. |

- La vtable `wn_renderer_ops` y `wn_renderer_d3d11()` son idénticas; el estado
  sigue viviendo en un único `WnD3D11` opaco al core.
- Se preservó la ruta de vídeo completa: anillo de 4 texturas, NV12/P010 con
  dos planos, shaders YUV y la importación D3D11VA con `video processor`
  (sin readback a CPU). Los frames y las métricas de `media_*` no cambian.
- Evidencia: los 73 PNG generados por el gate (CSS, posición, z-index, estados,
  opacidad, offscreen, input, fidelity, media/YUV/D3D11VA) son byte a byte
  idénticos a los del renderer pre-split, y los verificadores de geometría,
  color y paridad visual pasan sin relajar tolerancias.
- El renderer conserva `/W4 /WX`; ahora el flag se aplica a todo el grupo
  `renderer_d3d11` del manifiesto, no a un archivo suelto.

## Manifiesto de fuentes

`tools/sources.json` es la única lista de unidades de traducción del motor:

- `groups`: nombre -> lista ordenada y sin duplicados de rutas relativas al
  repo. No hay globs; un archivo nuevo se declara a mano.
- `sets`: nombre -> grupos en orden. `engine` (biblioteca), `runtime`
  (runtime_r2 completo), `runtime_tools`, `core`, `subtitles` y `dump`.
- `standalone_groups`: `renderer_wgpu`, `renderer_wgpu_stub`, `media_mf` y
  `media_test`. El consumidor elige la variante según `WN_WGPU`/CMake o
  `wgpu_available()` en las suites; la lista de archivos no se duplica.

CMake resuelve los sets con `string(JSON)` y falla si un grupo, un set o un
archivo no existe. `tools/wn_cli/sources.py` hace la misma validación para las
suites. `tools/quality/check_sources.py` añade la comprobación de cobertura:
todo `.c/.cpp` de producto bajo `src/runtime` (sin `tests/`, `examples/`,
`generated/` ni `build/`) debe aparecer exactamente una vez. Así un archivo
olvidado o movido rompe el gate en vez de desaparecer del binario.

## Ratchet y fronteras tras M2

- Se borró la excepción de tamaño de `renderer_d3d11.c` (3.348 líneas): el
  archivo ya no existe y sus once módulos están por debajo del cap blando. No
  se añadió ninguna excepción nueva ni se subió ningún techo.
- `check_boundaries.py` no cambia: el split no crea aristas nuevas (el renderer
  sigue en la zona `other` y solo incluye `wn_renderer.h`/`wn_internal.h`).
  Tampoco desaparece ninguna arista del baseline; las deudas de M3-M6 siguen
  listadas.

## Reglas de dependencia

Objetivo (se aplica cuando la ola correspondiente lo permita):

```
core/model   <- core/layout, core/paint, core/input, document, media, renderer, view
document     <- core/model, include
media/*      <- core/model, media/provider, media/subtitles
renderer/*   <- core/model, renderer/sink
view         <- core, media, renderer, platform
```

`check_boundaries.py` falla con una arista nueva de `core -> media`,
`core -> document`, `document -> core`, `media -> core_internal`,
`media_registry -> media_mf` o `include -> src`. La deuda actual está en
`tools/quality/boundary-exceptions.txt`; cada ola debe borrar sus líneas.

## Qué hace M3 (siguiente costura)

M2 solo documenta la siguiente separación; no mueve todavía `media_core.c`,
`media_mf.c`, `wn_core.c`, `wn_view.c`, `core/paint.c`, `core/hit_test.c` ni
`renderer_wgpu.c`.

1. **Composición de proveedores.** El registro deja de conocer Media
   Foundation. `media_registry.c` expone alta de proveedores y la composición
   de producto registra `media_mf` desde donde se construye la cadena
   (`wn_view`/`wn_app` o un `media_composition.c`). Entonces se borra la
   excepción `registry_to_mf` y `media_mf.h` queda privado del proveedor.
2. **Modelo del core.** Extraer `core/model` de `wn_core.c`: arena de nodos,
   handles, nombres/clases y dirty flags separados del builtin y de la carga
   del documento. `wn_core.c` conserva la API pública sobre ese modelo.
3. **Sesión media.** Partir `media_core.c` en `media/session.c` (máquina de
   estados), `media/worker.c` (hilo y cola), `media/clock.c` (reloj
   inyectado) y `media/node_media.c` (estado por nodo y upload). El contrato
   `wn_media.h` y `media_subtitles.h` no cambian; los tests inline con reloj
   inyectado deben seguir pasando sin tocar el thread real.
4. **Gates de M3.** Mantener el blob v7 y los PNG; borrar las excepciones de
   tamaño/frontera que desaparezcan; no tocar `renderer_wgpu.c` (M6) ni la ABI.
