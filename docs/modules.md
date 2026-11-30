# Mapa de módulos (M0/M1)

Estado tras la primera ola de modularización. El objetivo es que cada archivo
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
  wn_view.c/.h            API embedded
  wn_app.c/.h             capa de app standalone
  host_win32.c            ventana, WndProc, DPI, IME
```

`include/webnative.h` y `include/webnative_media.h` siguen congelados. Nada de
`tools/runtime/` ni de `media/subtitles/` se exporta desde `webnative.dll`:
`media/media_subtitles.h` es la única cabecera que ve el resto del runtime y su
contrato no cambió.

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
- `SUBTITLE_SOURCES` en `tools/wn_cli/suites.py` y la lista de CMake apuntan a
  los cinco archivos, y `subtitles_test` los compila todos (160 checks).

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

## Qué hace M2

1. Partir `renderer_d3d11.c` en `renderer/d3d11/` (renderer, device,
   pipelines, images, text, video, layers, draw, readback) manteniendo el
   vtable y los PNG goldens.
2. Bajar los techos de tamaño de los archivos que encojan y borrar las
   excepciones que desaparezcan.
3. Abordar la primera separación del controlador del host fuera de este repo;
   en el motor, M2 no toca `media_core.c`, `media_mf.c`, `wn_core.c`,
   `wn_view.c`, `paint.c` ni `hit_test.c`.
4. Evaluar un manifiesto único de fuentes (`tools/sources.json`) para dejar de
   duplicar las listas entre CMake y `suites.py`.
5. Revisar si el ciclo `media_registry -> media_mf` puede resolverse con una
   composición de producto que registre MF sin que el registro lo incluya.
