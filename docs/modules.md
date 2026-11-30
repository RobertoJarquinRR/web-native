# Mapa de módulos (M0-M3a)

Estado tras las olas M0 (guardrails), M1 (herramienta y subtítulos), M2
(renderer D3D11 y manifiesto de fuentes) y M3a (composición de proveedores y
modelo del core). El objetivo es que cada archivo tenga una responsabilidad
nombrable y que las fronteras se puedan comprobar con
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
  media_composition.c/.h  composición de producto de la cadena de proveedores
  core/                   API pública, builtin, estilos, geometría y edición
    model/                modelo de nodos (M3a)
      model_internal.h    superficie privada entre model y wn_core.c
      arena.c             slots, generaciones, payloads y enlaces de hijos
      handles.c           acceso validado, búsqueda y FOCUS_WITHIN
      state.c             máquina de estados, clases y visibilidad
      text.c              override de texto de nodos
      dirty.c             flags dirty/needs_layout
    wn_core.c             builtin, ciclo de vida, geometría, estilos, clone/remove
    layout.c, paint.c, input.c, hit_test.c, kind_ops.c, scroll.c
  document/               blob .wnui y ownership del documento
  media/
    media_core.c          sesión, worker, reloj y ABI media
    media_mf.c/.h         proveedor Media Foundation
    media_registry.c      cadena de proveedores (agnóstica del proveedor)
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

## Fronteras de M3a: composición y modelo del core

### Composición de proveedores

- `media_registry.c` ya no conoce Media Foundation: no incluye `media_mf.h`
  y `wn_media_registry_create()` devuelve una cadena vacía con `media_null`
  como último elemento no removible.
- `media_composition.c` (raíz de `src/runtime/`, grupo `view` del
  manifiesto) registra los proveedores compilados en
  `WN_MEDIA_PRIORITY_COMPILED` (100). `wn_view` la aplica en
  `view_install_media`, que corre tanto en la creación como en
  `wn_view_replace_document`; el core prestado de las suites y herramientas
  recibe la misma cadena.
- El orden no cambia: host (1000) → plugin (500) → compilado (100, MF) →
  `media_null` (0). Los tests de orden/prioridad y los 59 checks de
  `media_abi_test` siguen igual.
- `tools/quality/boundary-exceptions.txt` pierde `registry_to_mf`; la regla
  sigue en `check_boundaries.py` para que la arista no vuelva.

### core/model

`wn_core.c` era 1.965 líneas y mezclaba builtin, arena, handles, estados,
estilos, geometría, clonado y destrucción. Ahora conserva la API pública y el
builtin; el modelo vive en cinco unidades que solo comparten
`model_internal.h`:

| Módulo | Líneas | Responsabilidad |
|---|---:|---|
| `model/arena.c` | 303 | slot arena, generaciones, free list, payloads y enlaces padre/hijo |
| `model/handles.c` | 234 | accessors bounds-checked, búsqueda por nombre/id y FOCUS_WITHIN |
| `model/state.c` | 371 | hover/press/selected/focus/disabled, clases y visibilidad |
| `model/text.c` | 59 | override de texto y rechazo de caracteres de control |
| `model/dirty.c` | 43 | dirty/needs_layout y contador de rebuilds |
| `model/model_internal.h` | 38 | superficie privada entre model y `wn_core.c` |
| `wn_core.c` | 1.013 | builtin, ciclo de vida, geometría, estilos, clone/remove/append |

- No cambia ningún struct, id de nodo, generación, geometría, estilo, evento
  ni el comportamiento media. `wn_core.h` sigue siendo la única declaración
  de la API del core y las suites no se tocan.
- El estado sigue siendo un único `struct wn_core` privado: el split mueve
  implementaciones, no layout ni ownership. `wn_model_node_at()` valida el
  handle exactamente como antes.
- La extracción elimina ~950 líneas de `wn_core.c`; el techo baja de 1.965 a
  1.013.

### Manifiesto y gates

- `tools/sources.json` sigue siendo la única lista: los cinco `.c` nuevos
  van al grupo `core` y `media_composition.c` al grupo `view`; CMake y
  `suites.py` no cambian.
- `wn_view.c` estaba exactamente en su techo (2.424). La composición ocupa
  una línea y el comentario de `wn_view_replace_document` se condensó para no
  subir el archivo; no se añadió ninguna excepción.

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

## Ratchet y fronteras tras M2-M3a

- Se borró la excepción de tamaño de `renderer_d3d11.c` (3.348 líneas): el
  archivo ya no existe y sus once módulos están por debajo del cap blando. No
  se añadió ninguna excepción nueva ni se subió ningún techo.
- `wn_core.c` bajó de 1.965 a 1.013 líneas y su techo se ajustó a 1.013. Los
  cinco módulos nuevos de `core/model` están por debajo del cap blando.
- `wn_view.c` sigue en 2.424 líneas (su techo): la composición es una línea y
  no se permitió crecer el archivo.
- `registry_to_mf` desaparece de `boundary-exceptions.txt`. `wn_core.c`
  sigue con su arista conocida a `wn_media.h` (deuda E5); el resto de las
  deudas de M3b-M6 continúan listadas.
- `check_boundaries.py` conserva la regla `registry_to_mf` como guardia de
  regresión, aunque hoy no tenga excepciones. El renderer sigue en la zona
  `other` y solo incluye `wn_renderer.h`/`wn_internal.h`.

## Reglas de dependencia

Objetivo (se aplica cuando la ola correspondiente lo permita):

```
core/model        <- core/layout, core/paint, core/input, document, media, renderer, view
document          <- core/model, include
media/*           <- core/model, media/provider, media/subtitles
media_composition <- core API, media/provider (solo producto)
renderer/*        <- core/model, renderer/sink
view              <- core, media, media_composition, renderer, platform
```

`check_boundaries.py` falla con una arista nueva de `core -> media`,
`core -> document`, `document -> core`, `media -> core_internal`,
`media_registry -> media_mf` o `include -> src`. La deuda actual está en
`tools/quality/boundary-exceptions.txt`; cada ola debe borrar sus líneas.

## Qué hace M3b (siguiente costura)

M3a no mueve todavía `media_core.c`, `media_mf.c`, `core/paint.c`,
`core/hit_test.c`, `wn_view.c` (salvo la composición) ni `renderer_wgpu.c`.
La siguiente ola parte solo la sesión media, sin cambiar su contrato.

1. **`media/session.c`.** Máquina de estados por nodo (IDLE/OPENING/OPENED/
   PLAYING/PAUSED/SEEKING/BUFFERING/ENDED/ERROR), transiciones y eventos
   tipados que hoy viven en `media_core.c`.
2. **`media/worker.c`.** Hilo por sesión, mutex/cond, cola de comandos,
   pacing por reloj y drenaje de eventos al UI thread. El modo inline de los
   tests se queda como camino determinista.
3. **`media/clock.c`.** Reloj inyectado (`wn_core_set_media_clock`) y toda
   la aritmética anchor/posición/seek en un solo módulo, sin tocar el reloj
   real cuando la suite inyecta uno.
4. **`media/node_media.c`.** Estado por nodo, overrides de fuente, anillo de
   frames, upload al sink y liberación de texturas.
5. **Contrato y gates.** `wn_media.h` y `media_subtitles.h` no cambian; los
   tests inline con reloj inyectado deben pasar sin abrir hilos reales. Se
   mantienen el blob v7, los hashes y los PNG; se bajan los techos de
   `media_core.c` (2.509) y se borran las excepciones que desaparezcan. Ni
   `renderer_wgpu.c` (M6) ni la ABI entran en M3b.
