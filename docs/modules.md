# Mapa de módulos (estado 2026-11-30)

Este documento describe el árbol que existe hoy en `src/runtime` y
`src/frontend`, no el que existió durante las olas de refactor. Base:
`558024f` (blob v10, ABI 8). Si una nota de ola de más abajo contradice el
árbol, manda el árbol.

Objetivo del mapa: que cada archivo tenga una responsabilidad nombrable y que
las fronteras se puedan comprobar con `tools/quality/check_boundaries.py`. El
detalle de los gates está en [`quality.md`](quality.md).

## Vista de tres capas

```
HTML/CSS  ──>  frontend Rust  ──>  documento .wnui (blob v10)  ──>  runtime C
              (build time)         contrato binario              layout, estado,
              --emit-blob          + builtin embebido             pintado, ABI
```

- El frontend no se distribuye con el runtime: produce el documento.
- El runtime no parsea HTML/CSS ni conoce el modo standalone/embedded.
- `include/webnative.h` (ABI 8) es la única superficie que ve el host.

## Árbol del motor

```
src/runtime/
  runtime_r2.c            CLI y dispatch de la herramienta de referencia
  tools/runtime/          módulos internos de la herramienta (no SDK)
    runtime_private.h     superficie privada compartida
    state.c               estado del programa (core, documento, opciones)
    support.c             reloj, escape JSON, parseo de tamaños
    render.c              vista offscreen y readback PNG
    report.c              informe de layout, resumen y dump
    fixtures.c            búsqueda de nodos de los fixtures con nombre
    states.c              barrido hover/press/selected
    window.c              ventana Win32, mensajes y loop de frames
    demo_dynamic.c        demo de 11 etapas (--dynamic)
    input.c               demo de 10 etapas (--input)
  tools/wn_dump.c         wnui-dump: proyección de debug (no contrato)

  core/
    wn_core.c             builtin, ciclo de vida, estilos, geometría, clone/remove
    kind_ops.c/.h         tabla de capacidades por tipo de nodo
    scroll.c/.h           servicio de scroll x/y (X reservado)
    size_override.c       override porcentual de tamaño (ABI 8)
    layout.c              entrada del pase de layout
    layout/
      block.c             flujo de bloque, márgenes automáticos
      flex.c              líneas, wrap, shrink flexible y alineación cruzada
      grid.c              grid v2 `repeat(auto-fill, px)`
      absolute.c          relative offsets, absolute/fixed y sticky
      clip.c              scissor en espacio de pantalla
      hierarchy.c         rebuild de hijos y traslación de subárbol
      layers.c            paint list ordenada, stacking contexts y comandos
    paint.c               pasadas, capas, overlay E8 y display list pública
    paint/
      state.c             colores y peso efectivos por estado
      primitives.c        streams, quads, anillos, sombra, imagen, vídeo
      glyphs.c            una pasada de texto (shaping, align, ellipsis)
      clip.c              apertura/cierre de batches por clip
      overlay.c           scrollbars sintéticas y overlay de subtítulos
      gradient.c          geometría de gradientes lineales y radiales
    hit_test.c            máquina del puntero y prioridad de controles
    hit/
      nodes.c             nodo pintado superior y burbujeo accionable
      geometry.c          rect/clip por nodo, rueda y scroll
    model/
      arena.c             slots, generaciones, payloads y enlaces
      handles.c           accessors validados y búsqueda
      state.c             hover/press/selected/focus/disabled y visibilidad
      text.c              override de texto de nodos
      dirty.c             flags dirty/needs_layout
      geom.c              overrides de geometría (ABI 7)
      class.c             cascada de clases v8 por slot
      class_apply.c       merge de declaraciones y resolución de valores
      token.c             tokens v10 en runtime (`wn_core_set_token`)
      token_value.c       gramática de valores de token
      token_color.c       gramática de color de token
    input/
      state.c             registros de input, UTF-8, métricas y scroll local
      text_edit.c         edición, caret/selección y foco
      keys.c              teclas y codepoints para el input enfocado
      ime.c               composición IME y eventos
      clipboard.c         copiar/cortar/pegar sobre la selección
      paint.c             texto, selección, caret, foco y composición
    wn_core_internal.h    superficie privada del core
    input_internal.h      costura de core/input
    layout_internal.h     contrato del layout
    paint/paint_internal.h costura de core/paint
    model/model_internal.h, class_internal.h, token_internal.h

  document/
    wn_blob.c             loader/validator del .wnui
    wn_blob_v10.c         campos v10 (fill, STOPS, aspect, calc)
    wn_document_classes.c CLASSES/RULES y máscara por nodo
    wn_document_tokens.c  tabla TOKENS de solo lectura
    wn_blob_map.c         mapeo de archivo en solo lectura
    wn_blob_error.c       errores tipados del loader
    wn_blob.h             structs on-disk y constantes de formato
    wn_document_format.h  UiNode/UiInput internos
    wn_document_internal.h refcount y storage del documento

  media/
    media_core.c          API media del core: consultas, eventos, transporte
    media_snapshot.c      E5a2: un frame de un archivo local, fuera de sesión
    media_registry.c      cadena de proveedores (agnóstica del proveedor)
    media_null.c          proveedor nulo, siempre al final
    media_test.c          proveedor sintético (solo tests)
    media_mf.h            contrato interno del proveedor MF
    media_controls.h      contrato interno de la barra nativa
    media_subtitles.h     contrato interno del parser de subtítulos
    session/              motor de la sesión media
      session.c           máquina de estados por nodo y ticks inline
      worker.c            hilo por sesión, comandos, pacing y drenaje
      clock.c             reloj inyectado y aritmética de anclas
      node_media.c        estado por nodo, anillo de frames y upload
      session_internal.h  superficie privada de la sesión
    mf/                   proveedor Media Foundation
      provider.c          registro, ciclo de vida, metadatos
      decoder.c           SourceReader, lectura, seek/flush, leases
      formats.c           negociación, strides, NV12/P010/BGRA
      snapshot.c          extracción one-shot
      audio.c             stream de audio del mismo SourceReader
      mf_internal.h       costura del proveedor
    controls/             barra nativa de `<video controls>`
      layout.c            geometría, disponibilidad y regiones
      paint.c             barra, pistas, iconos y tiempo
      state.c             estado de la sesión proyectado en la barra
      input.c             puntero, teclado y drag
      controls_internal.h costura de la barra
    audio/
      audio_session.c     estado de audio por sesión, reloj audible
      audio_convert.c     resampler y remezcla deterministas
      audio_wasapi.c      sink WASAPI shared event-driven
      audio_wasapi_ring.c anillo de 200 ms del sink
      audio_wasapi_notify.c IMMNotificationClient
      audio_internal.h, audio_wasapi*.h
    subtitles/
      parse.c             tokenizer SRT/WebVTT y timestamps
      index.c             merge sort, índice max-end y lookups
      io.c                carga de archivo y liberación
      pool.c              asignación y contadores live de test
      api.c               accessors de solo lectura
      tracks.c            sidecars, selección, delay y conjunto activo
      subtitles_internal.h

  view/                   API embedded (`wn_view_*`)
    api.c                 identidad, estado y lookup por nombre
    lifecycle.c           creación, teardown y cambio de documento
    node.c                superficie por handle (props, árbol, overrides)
    input.c               eventos, teclado, IME y clipboard
    render.c              frame, resize, present y readback
    media.c               cadena de proveedores y glue por nodo
    subtitles.c           sidecars del host y snapshot del overlay
  view_internal.h         superficie privada de view/*
  wn_view.h               ABI embedded
  media_composition.c     registro de los proveedores compilados
  wn_clipboard.c/.h       backends de clipboard (Windows / memoria)
  wn_app.c                capa standalone sobre wn_view
  wn_app_nodes.c          setters por nodo de la ABI standalone
  wn_app_media.c          forwards de transporte y subtítulos de la ABI standalone
  wn_class_api.c          ABI de la cascada de clases v8
  host_win32.c            ventana, WndProc, DPI y bucle de frames
  host_win32_ime.c        backend IMM32 (composición, caret y candidatos)
  host_win32_internal.h   estado del host compartido por los dos .c
  wn_common.c             errores thread-local y utilidades

  text/
    wn_text.h             contrato: measure, shape, rasterize
    text_directwrite.cpp  backend Windows (caras, avances, cobertura gris)
    text_runtime.c        instancia única, familias, bloque de línea
    text_atlas.c          atlas dinámico y caché de glifos/runs

  renderer/
    d3d11/
      internal.h          tipos privados y costura del backend
      renderer.c          vtable wn_renderer, upload y teardown
      device.c            device, swapchain, targets, buffers, resize
      pipelines.c         shaders HLSL y PSOs
      images.c            decode WIC y caché LRU
      text.c              subida del atlas de glifos
      video.c             sink, anillo, YUV y constantes por draw
      video_import.c      import D3D11VA
      layers.c            targets offscreen por profundidad
      draw.c              scissor, ranges y replay por capas
      render.c            frame: clear, pasadas y present
      readback.c          captura BGRA y PNG vía WIC
  renderer_wgpu.c         backend wgpu-native (parkeado, deuda de tamaño)
  renderer_wgpu_shaders.h WGSL de los shaders del backend wgpu
  renderer_wgpu_stub.c    stub cuando `WN_WGPU=OFF`
  wn_renderer.h           vtable de renderer
  wn_media.h              API media interna del core
  wn_media_session.h      registros de sesión compartidos con el core
  wn_ime.h, wn_host.h, wn_internal.h, wn_core.h
```

`include/webnative.h` y `include/webnative_media.h` siguen congelados (ABI 8 y
`WN_MEDIA_ABI_VERSION 1`). Nada de `tools/runtime/`, `media/*` ni
`renderer/d3d11/` se exporta desde `webnative.dll`: `wn_renderer.h` es la
frontera del renderer.

## Frontend Rust

```
src/frontend/src/
  main.rs, lib.rs          CLI (`--emit-blob`, `--pilot`, `--strict-subset`)
  cli/
    subset.rs              diagnóstico del subset
    subset/properties.rs   propiedades y valores
    subset/selectors.rs    selectores y pseudos
    subset/values.rs       gramáticas de valor
  parse/
    dom.rs                 HTML y atributos
    css.rs                 hojas, reglas y declaraciones
  style/
    cascade.rs             cascada y herencia
    cascade_values.rs      resolución de valores de cascada
    style_ext.rs           bordes, sombras, unidades relativas
    background.rs          fondo y alfa
    color.rs               gramática de color
    gradient.rs            gradientes a descriptores v10
    calc.rs                `calc()` a las vías de longitud
    vars.rs                custom properties y `var()`
    grid.rs                valores de grid v2
    state.rs               estilos de estado
  emit/
    ui_tree.rs             árbol intermedio
    blob.rs                escritor del .wnui
    blob_box.rs            cajas min/max
    blob_fill.rs           fill y stops
    class_table.rs         CLASSES/RULES
    class_values.rs        declaraciones interpretadas
    tree_values.rs         valores del árbol
```

Los tests viven en `src/frontend/tests/`; los fixtures de conformidad de layout
en `src/runtime/tests/layout_conformance/`.

## Manifiesto de fuentes

`tools/sources.json` es la única lista de unidades de traducción. Hoy declara
**115 archivos**, **14 grupos** y **6 sets**:

| Set | Grupos |
|---|---|
| `engine` | `core`, `subtitles`, `view`, `app`, `host`, `renderer_d3d11`, `media_audio` |
| `runtime` | `tool_main`, `tool_runtime` + el set `engine` |
| `runtime_tools` | `tool_main`, `tool_runtime` |
| `core` | `core` |
| `subtitles` | `subtitles` |
| `dump` | `tool_dump` |

`standalone_groups` (los elige el consumidor): `renderer_wgpu`,
`renderer_wgpu_stub`, `media_mf` y `media_test`.

Detalle que confunde al leer el árbol: el grupo `core` incluye unidades que
viven bajo `media/` (`media_core.c`, `media/controls/*`,
`media/audio/audio_session.c` y `audio_convert.c`) porque se compilan con el
core y usan su superficie privada; `media/audio/audio_wasapi*.c` forma el grupo
`media_audio` y `media/mf/*` es un grupo standalone. CMake y
`tools/wn_cli/suites.py` leen el manifiesto; `check_sources.py` exige que todo
`.c/.cpp` de producto aparezca exactamente una vez.

## Ratchet de tamaño

Cap blando 800 líneas, cap duro objetivo 1500. El techo solo baja. Estado de
`tools/quality/file-size-exceptions.txt`: **10 excepciones** y **un archivo por
encima del cap duro** (`renderer_wgpu.c`).

| Archivo | Líneas | Techo | Motivo declarado |
|---|---:|---:|---|
| `src/runtime/renderer_wgpu.c` | 2483 | 2483 | espejo wgpu del D3D11; partir en M6 |
| `src/frontend/src/style/color.rs` | 1349 | 1349 | parser de color; partir tras las olas del runtime |
| `src/frontend/src/cli/subset.rs` | 1239 | 1239 | scanner del subset; ídem |
| `src/frontend/src/parse/css.rs` | 987 | 987 | parser CSS; ídem |
| `src/runtime/core/wn_core.c` | 940 | 940 | builtin, ciclo de vida y overrides |
| `src/runtime/text/text_runtime.c` | 907 | 907 | runtime de texto |
| `src/runtime/document/wn_blob.c` | 898 | 898 | loader/validator del contrato |
| `src/runtime/host_win32.c` | 861 | 861 | host Win32 |
| `src/runtime/text/text_directwrite.cpp` | 846 | 846 | backend DirectWrite |
| `src/runtime/wn_app.c` | 825 | 825 | capa standalone |

Los módulos nacidos de las olas M1-M6 están por debajo del cap blando; el
mayor no exceptuado es `core/layout/flex.c` (797). Un archivo que crezca se
parte; no se añade una excepción dentro de una ola.

Las cifras de la tabla son las del gate (`check_sizes.py`), que cuenta todas
las líneas físicas del archivo.

## Fronteras

`check_boundaries.py` revisa **172 archivos de producto**. La deuda conocida
son **12 aristas** en `tools/quality/boundary-exceptions.txt`:

| Regla | Archivo | Include | Motivo |
|---|---|---|---|
| `core_to_document` | `core/wn_core.c` | `document/wn_blob.h` | el core lee la cabecera del blob |
| `core_to_document` | `core/wn_core_internal.h` | `document/wn_blob.h` | el core embebe el loader |
| `core_to_document` | `core/wn_core_internal.h` | `document/wn_document_internal.h` | el core embebe el estado del documento |
| `core_to_media` | `core/hit_test.c` | `media/media_controls.h` | hit de la barra E8 vive en core |
| `core_to_media` | `core/paint.c` | `media/media_controls.h` | pintado de la barra E8 vive en core |
| `core_to_media` | `core/wn_core.c` | `wn_media.h` | la API media se declara vía `wn_core.h` |
| `core_to_media` | `core/wn_core_internal.h` | `wn_media.h` | sesión embebida por valor en el core |
| `core_to_media` | `wn_core.h` | `wn_media.h` | la cabecera del core expone la API media |
| `core_to_platform` | `wn_core.h` | `wn_ime.h` | el IME es parte de la cabecera del core |
| `document_to_core` | `document/wn_document_internal.h` | `wn_core.h` | el documento reusa tipos de nodo |
| `media_to_core_internal` | `media/controls_internal.h` | `core/wn_core_internal.h` | la barra lee estado del nodo |
| `media_to_core_internal` | `media/media_core.c` | `core/wn_core_internal.h` | la sesión lee estado del nodo |

Las reglas activas son las mismas siete de [`quality.md`](quality.md):
`core_to_media`, `core_to_document`, `core_to_platform`, `document_to_core`,
`media_to_core_internal`, `registry_to_mf` e `include_to_src`.

## Reglas de dependencia

```
core/model        <- core/layout, core/paint, core/hit, core/input, document, media, renderer, view
document          <- core/model, include
media/*           <- core/model, media/provider, media/subtitles
media/session/*   <- media_core (accessors wn_media_core_*), sin core/** ni document/**
media/controls/*  <- media_controls.h; lee el core por la arista registrada
media_composition <- core API, media/provider (solo producto)
renderer/*        <- core/model, renderer/sink
view              <- core, media, media_composition, renderer, platform
```

Lo que el gate prohíbe hoy: una arista nueva de `core -> media`,
`core -> document`, `core -> platform`, `document -> core`,
`media -> core_internal`, `media_registry -> media_mf` o `include -> src`.

## Historia de las olas (resumen)

Las notas largas por ola se retiraron de este documento; lo que sigue es lo que
explica el árbol actual.

| Ola | Qué movió |
|---|---|
| M1 | `runtime_r2.c` (1.745) a `tools/runtime/`; `media_subtitles.c` (1.115) a `media/subtitles/` |
| M2 | `renderer_d3d11.c` (3.348) a doce unidades en `renderer/d3d11/` |
| M3a | composición de proveedores (`media_composition.c`) y modelo del core en `core/model/` |
| M3b | `media_core.c` (2.509) a `media/session/` |
| M4a | `media_mf.c` (2.435) a `media/mf/` |
| M4b | `core/paint.c` (1.655) a `core/paint/`; `core/hit_test.c` a `core/hit/` |
| M5-layout | `core/layout.c` a `core/layout/` (block, flex, grid, absolute, clip, hierarchy, layers) |
| M5-input | `core/input.c` a `core/input/` (state, text_edit, keys, ime, clipboard, paint) |
| M6-controls | `media_controls.c` a `media/controls/` |
| M6-view | `wn_view.c` (2.424) a `view/` |
| app | `wn_app.c` a `wn_app_nodes.c` y `size_override.c`; `wn_app_media.c` llega con E7b |
| blob v8 | cascada de clases en runtime (`core/model/class*.c`) |
| blob v9 | `min/max` en el registro de nodo y en layout |
| blob v10 | gradientes (`paint/gradient.c`), tokens (`core/model/token*.c`), `aspect-ratio` y `calc()` |
| E5b/E7b | audio WASAPI (`media/audio/`) y subtítulos del host (`view/subtitles.c`, overlay) |

`renderer_wgpu.c` sigue sin partir: es la única deuda por encima del cap duro y
está parkeado hasta que se retome el backend wgpu. Los gradientes solo están
conectados en D3D11; el WGSL existe en `renderer_wgpu_shaders.h` pero el
pipeline no los usa.
