# Mapa de módulos (M0-M4a)

Estado tras las olas M0 (guardrails), M1 (herramienta y subtítulos), M2
(renderer D3D11 y manifiesto de fuentes), M3a (composición de proveedores y
modelo del core), M3b (partición de la sesión media) y M4a (partición del
proveedor Media Foundation). El objetivo es que cada archivo tenga una responsabilidad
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
    media_core.c          API media del core: consultas, eventos y transporte
    session/              motor de la sesión media (M3b)
      session_internal.h  superficie privada de las partes (no exportada)
      session.c           máquina de estados por nodo, apertura y ticks inline
      worker.c            hilo por sesión, mutex/cond, comandos y drenaje
      clock.c             reloj inyectado y aritmética de anclas y posición
      node_media.c        estado por nodo, anillo de frames, upload al sink
    media_mf.h            contrato interno del proveedor MF
    mf/                    proveedor Media Foundation (M4a)
      mf_internal.h       superficie privada entre las unidades
      provider.c          registro, ciclo de vida, metadatos y diagnósticos
      decoder.c           SourceReader, lectura, seek/flush, pool y leases
      formats.c           negociación, strides y conversión NV12/P010/BGRA
      snapshot.c          extracción one-shot (wn_media_snapshot_file)
    media_registry.c      cadena de proveedores (agnóstica del proveedor)
    media_controls.c/.h   controles nativos de <video>
    subtitles/            parser SRT/WebVTT y pistas del host (E7a/E7b)
      subtitles_internal.h  structs y helpers privados del módulo
      parse.c             tokenizer, UTF-8, timestamps, bloques
      index.c             merge sort, índice max-end y lookups
      io.c                carga de archivo (con motivo tipado) y liberación
      pool.c              asignación y contadores live de test
      api.c               accessors de solo lectura
      tracks.c            set de sidecars, selección, delay y conjunto activo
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
  wn_media_session.h      registros de sesión media compartidos con el core (M3b)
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

## Fronteras de M3b: sesión media

`media_core.c` era 2.509 líneas y mezclaba la API del core, la máquina de
estados, el hilo worker, el reloj, el anillo de frames, el upload al sink y el
snapshot. Ahora la superficie del core queda en `media_core.c` y el motor vive
en cuatro unidades bajo `media/session/`, que solo comparten
`session_internal.h`:

| Módulo | Líneas | Responsabilidad |
|---|---:|---|
| `media_core.c` | 713 | API que llama el core: consultas por nodo, eventos tipados, registry, transporte (open/play/pause/seek/close), snapshot E5a2 y los accessors de `struct wn_core`. Único TU media que incluye `core/wn_core_internal.h`. |
| `session/session.c` | 625 | máquina de estados por nodo, apertura determinista de la cadena de proveedores, transiciones, eventos tipados y ticks inline. |
| `session/worker.c` | 573 | hilo por sesión, mutex/cond, cola de comandos (seek), pacing por reloj y drenaje del anillo media→UI. |
| `session/node_media.c` | 697 | estado por nodo, overrides de fuente, anillo de frames con leases, decode inline, upload al sink y liberación de texturas. |
| `session/clock.c` | 63 | reloj inyectado (`wn_core_set_media_clock`), anclas y posición. |
| `session/session_internal.h` | 105 | superficie privada entre las partes y constantes de la sesión. |
| `wn_media_session.h` | 184 | registros `WnMediaSession`/`WnMediaNode`/anillo de eventos compartidos con el core. |

- El contrato no cambia: `wn_media.h`, `include/webnative_media.h`, la ABI v8,
  el blob v7 y las firmas `wn_core_media_*`/`wn_core_node_media_*` son
  idénticas. No se mueve ningún campo de struct, estado, evento ni timing.
- La ruta inline determinista es la misma: con `WN_MEDIA_THREADS=0` todo se
  abre y decodifica desde `wn_core_media_tick` en el UI thread y el reloj
  inyectado se lee en `clock.c`. `media_session_test` cubre las mismas
  transiciones y el mismo orden de eventos (46 checks) y `media_thread_test`
  el modo worker (40 checks).
- Los registros de sesión se movieron a `src/runtime/wn_media_session.h`
  (fuera de `include/`) porque el core embebe el anillo
  `WnMediaPendingEvent` y guarda un `WnMediaNode` por slot de su arena.
  `core/wn_core_internal.h` lo incluye y conserva la arista conocida a
  `wn_media.h` (deuda E5).
- `media/session/` no incluye `core/**`: lee el core solo por los accessors
  `wn_media_core_*` que implementa `media_core.c`. La excepción
  `media_to_core_internal` de `media_core.c` sigue siendo la única deuda
  media→core y no se añadió ninguna línea nueva.


## Fronteras de M4a: proveedor Media Foundation

`media_mf.c` era 2.435 líneas y mezclaba registro, ciclo de vida,
metadatos del contenedor, negociación de formato, conversión de frames,
D3D11VA, pool y snapshot. Ahora son cuatro unidades bajo `media/mf/` y un
header privado; ninguna pasa el cap blando de 800 líneas.

| Módulo | Líneas | Responsabilidad |
|---|---:|---|
| `mf/provider.c` | 769 | vtable `wn_media_provider_ops`, registro, contadores de diagnóstico, COM/MF startup (`MfRuntime`), `probe`/`open`/`streams`/`close`/`destroy`, metadatos (contenedor, códec, color, rotación, perfil 10-bit) y `mf_read_info`. Único TU con `initguid.h`. |
| `mf/decoder.c` | 515 | ciclo del `IMFSourceReader` (creación, selección del primer stream), bucle `ReadSample`, fallback software, pool de buffers, leases de frame/nativo, `seek`/`flush`. |
| `mf/formats.c` | 466 | negociación NV12/P010/RGB32, geometría y stride del tipo actual, pool sizing, conversión BGRA y YUV de dos planos, e import D3D11VA. |
| `mf/snapshot.c` | 634 | extracción one-shot E5a2: reader temporal, seek, lectura hasta el primer frame ≥ target, escala en C y lease BGRA8. |
| `mf/mf_internal.h` | 166 | `MfRuntime`, `MfPool`, `MfOutput`, `MfSession`, contadores compartidos y la costura entre las cuatro unidades. |

- La vtable, `WN_MEDIA_ABI_VERSION`, `media_mf.h` y la prioridad de la cadena
  (`media_composition.c`) no cambian. Los cuerpos se movieron sin editar; solo
  se quitó `static` a la costura (`mf_enter`, `mf_status`, `mf_read_info`,
  `mf_create_reader_ex`, `mf_pool_*`, `mf_read`, `mf_receive_*`, `mf_seek`,
  `mf_flush`, `mf_refresh_current`, `mf_set_video_output`, `mf_decode`, ...)
  y se declararon en `mf_internal.h`.
- El estado de diagnóstico sigue en un único sitio (`provider.c`) y lo leen
  los accessors de `media_mf.h`; los contadores no cambian de tipo ni de
  semántica. El pool de frames, el hilo por sesión y la ruta D3D11VA se
  mudaron completos.
- `media_mf.c` desaparece de `file-size-exceptions.txt`; los cuatro TUs se
  declaran en el grupo `media_mf` de `tools/sources.json` y no se añade
  ninguna excepción ni se sube ningún techo.
- Evidencia: 19 checks del smoke, 6/6 frames MF, 49 checks + 8/8 del snapshot,
  87 + 100/100 de color, 42/42 frames, 93 + 18/18 de controles y bench, con
  los PNG deterministas byte a byte idénticos (solo `bench_sustain.png`
  cambia, y también cambia entre dos ejecuciones de la base).

## Fronteras de M4b: paint y hit testing

`core/paint.c` era 1.655 líneas y `core/hit_test.c` 376. La construcción del
display list y la máquina de estados del puntero quedan en esos dos archivos;
la geometría, los colores de estado, los glifos, los batches y las scrollbars
viven en `core/paint/`, y la resolución de nodos y las consultas de geometría
en `core/hit/`. Los módulos de pintura solo comparten
`paint/paint_internal.h`.

| Módulo | Líneas | Responsabilidad |
|---|---:|---|
| `core/paint.c` | 288 | Orden de las pasadas, modelo de capas/comandos (`paint_draws`), overlay E8 de controles y publicación de `wn_display_list`. Único TU de pintura que incluye `media/media_controls.h`. |
| `paint/paint_internal.h` | 43 | Superficie privada: las once funciones que cruzan un TU (primitivas, glifos, scrollbars y cierre de batches). |
| `paint/state.c` | 244 | Colores y peso efectivos por estado (CSS > data-* > override del host) y herencia del texto generado. |
| `paint/primitives.c` | 745 | Crecimiento de los streams, transform/opacidad, quads y anillos redondeados, sombra, glifos, imágenes y póster/frame/placeholder de vídeo. |
| `paint/glyphs.c` | 167 | Una pasada de texto: shaping, `text-align` por línea, `text-overflow: ellipsis` y un quad por glifo del atlas. |
| `paint/clip.c` | 159 | Scissor por batch: abre o reutiliza batches por clip, crece las listas y cierra el span de vértices. |
| `paint/overlay.c` | 109 | Scrollbars sintéticas de `overflow:auto|scroll`: no son nodos y no participan del hit testing. |
| `core/hit_test.c` | 186 | Máquina de estados del puntero (move/down/up/leave) y prioridad de los controles nativos; único TU de hit que incluye `media/media_controls.h`. |
| `hit/nodes.c` | 57 | Nodo pintado superior (orden inverso del paint list) y burbujeo al ancestro accionable. |
| `hit/geometry.c` | 155 | Frescura de layout, rect y clip por nodo, rueda y offsets de scroll, `scroll_node_into_view`. |

- No hay `paint/display.c`: el builder se queda en `paint.c` porque la pasada
  del overlay E8 está dentro de `wn_core_build_display_list` y es el único
  punto de pintura que llama a `wn_media_controls_available/paint`. Moverla a
  un TU nuevo habría creado una arista `core_to_media` nueva (el gate solo
  conoce la de `paint.c`) y extraerla habría reescrito el cuerpo del builder.
  Por la misma razón `hit_test.c` conserva el puntero: las llamadas media-first
  están intercaladas en las cuatro funciones, así que un `hit/media.c` habría
  exigido extraer bloques de sentencias en vez de mover cuerpos literales.
- No hay `hit_internal.h`: los tres TUs de hit solo intercambian funciones ya
  declaradas en `wn_core.h` (`wn_core_node_at`, `wn_core_hit_test`) y en
  `wn_core_internal.h` (`ensure_layout_for_hit`), así que un header privado
  habría quedado vacío.
- Auditoría de definiciones: 50 funciones en `paint.c` y 15 en `hit_test.c`;
  las 65 siguen existiendo exactamente una vez y su cuerpo es byte a byte el
  mismo. Once pasan de `static` a externas por la costura
  (`push_rounded_quad`, `push_box_shape`, `push_box_shadow`,
  `push_image_quad`, `push_video_poster`, `push_video_frame`,
  `video_has_frame`, `push_video_placeholder`, `build_text_geometry`,
  `build_scrollbars`, `finalize_draw_batches`). No hay renombres.
- `tools/sources.json` suma siete `.c` al grupo `core`; CMake y
  `tools/wn_cli/suites.py` no cambian.
- Ratchet: `paint.c` sale de `file-size-exceptions.txt` (1.655 → 288); no se
  sube ningún techo ni se añade ninguna excepción. `hit_test.c` nunca estuvo
  listado. Todos los módulos nuevos están por debajo del cap blando (el mayor
  es `primitives.c`, 745).
- Fronteras: las doce aristas conocidas siguen igual. La deuda `core_to_media`
  de `paint.c` y `hit_test.c` se queda en esos dos archivos, que es justo lo
  que la separación layout/hit de los controles debe resolver.
- Evidencia: los 73 PNG y los 19 JSON del gate de renderer/media/fidelidad son
  byte a byte idénticos a los del build base (los JSON ignorando campos de
  tiempo); no cambia ningún vértice, batch, orden de pasada ni resultado de
  hit.
- Esto desbloquea dos costuras: la pasada de subtítulos puede entrar como un
  pass de overlay en `paint/overlay.c` sin tocar el builder ni las primitivas,
  y la geometría/hit de `media_controls.c` puede separarse detrás de la
  arista `core_to_media` ya registrada sin añadir una nueva.

## Ratchet y fronteras tras M2-M4b


- Se borró la excepción de tamaño de `renderer_d3d11.c` (3.348 líneas): el
  archivo ya no existe y sus once módulos están por debajo del cap blando. No
  se añadió ninguna excepción nueva ni se subió ningún techo.
- `wn_core.c` bajó de 1.965 a 1.013 líneas y su techo se ajustó a 1.013. Los
  cinco módulos nuevos de `core/model` están por debajo del cap blando.
- `wn_view.c` sigue en 2.424 líneas (su techo): la composición es una línea y
  no se permitió crecer el archivo.
- `media_core.c` bajó de 2.509 a 713 líneas: su entrada de
  `file-size-exceptions.txt` desaparece. Los cuatro módulos de
  `media/session/` están por debajo del cap blando; no se subió ningún techo
  ni se añadió ninguna excepción.
- `media_mf.c` (2.435 líneas) desaparece: su entrada de
  `file-size-exceptions.txt` se borra y los cuatro módulos de `media/mf/`
  están por debajo del cap blando. No se subió ningún techo ni se añadió
  ninguna excepción.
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
media/session/*   <- media_core (accessors wn_media_core_*), sin core/**
                   ni document/**
media_composition <- core API, media/provider (solo producto)
renderer/*        <- core/model, renderer/sink
view              <- core, media, media_composition, renderer, platform
```

`check_boundaries.py` falla con una arista nueva de `core -> media`,
`core -> document`, `document -> core`, `media -> core_internal`,
`media_registry -> media_mf` o `include -> src`. La deuda actual está en
`tools/quality/boundary-exceptions.txt`; cada ola debe borrar sus líneas.

## Qué hace M4 (dos frentes)

M4a ya partió `media_mf.c` en `media/mf/` sin cambiar contrato ni
comportamiento. Queda M4b: partir `core/paint.c` (1.655) y `core/hit_test.c`
separando la construcción del display list, las pasadas sintéticas (controles
nativos y scrollbars) y el hit testing de controles; `media_controls.c` sigue
siendo el dueño de su geometría.

`wn_view.c` (2.424) y `renderer_wgpu.c` (2.505, parkeado hasta M6) conservan
su techo. Se mantienen el blob v7, los hashes, los PNG, el reloj inyectado y el
modelo de hilos; cualquier archivo que crezca debe partirse, no ganar una
excepción.
