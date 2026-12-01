# Calidad y carriles del motor

Este documento describe los gates baratos que protegen el refactor modular.
Los cuatro scripts viven en `tools/quality/`, solo usan la biblioteca estándar de
Python y no hacen red, ni escriben código, ni modifican sus propios baselines.

Estado a 2026-11-30: **10** excepciones de tamaño (una por encima del cap
duro, `renderer_wgpu.c`), **12** aristas de frontera conocidas y **115**
archivos en **14** grupos y **6** sets. El mapa del código está en
[`modules.md`](modules.md).

Se ejecutan antes de cada commit y en el job `quality` de
`.github/workflows/engine.yml`:

```powershell
python tools/quality/check_sizes.py
python tools/quality/check_boundaries.py
python tools/quality/check_sources.py
python tools/quality/check_hygiene.py
```

## Manifiesto de fuentes (`check_sources.py`)

`tools/sources.json` es la única lista de unidades de traducción del motor.
La consumen CMake (`src/runtime/CMakeLists.txt`) y `tools/wn_cli/suites.py`;
ninguno mantiene ya su propia copia de las listas de renderer, core o
herramientas.

- `groups`: nombre estable -> lista ordenada de rutas relativas al repo.
- `sets`: nombre estable -> grupos en orden; el consumidor elige el set y,
  cuando corresponde, añade el grupo de la variante (`renderer_wgpu`,
  `renderer_wgpu_stub`, `media_mf`).
- `standalone_groups`: grupos que solo compone un consumidor concreto
  (variantes de backend y el proveedor de test); así un nombre mal escrito no
  queda huérfano en silencio.
- No hay globs: un archivo nuevo se declara en su grupo. Los grupos están
  ordenados y sin duplicados para que el manifiesto sea determinista.

El checker falla si el manifiesto no existe, si una ruta no apunta a un
archivo, si un grupo o set es desconocido, si una entrada está duplicada o
fuera de orden, si un grupo no lo referencia ningún set ni la lista de
standalone, y si un `.c/.cpp` de producto bajo `src/runtime` (sin
`tests/`, `examples/`, `generated/` ni `build/`) no aparece exactamente
una vez. CMake y `suites.py` fallan de la misma forma al cargar el
manifiesto, así que un archivo olvidado rompe el build en vez de desaparecer
del binario.

## Tamaño de archivo (`check_sizes.py`)

- Alcance: código de producto en `src/runtime/` y `src/frontend/src/`
  (`.c`, `.h`, `.cpp`, `.rs`). Quedan fuera `tests/`, `build/`, `out/`,
  `generated/`, `target/`, `third_party/`, `archive/` y `benchmarks/`.
- Líneas contadas: todas las líneas del archivo, incluidas blancas y
  comentarios. El gate mide el tamaño físico, no la densidad lógica.
- Cap blando: **800**. Cap duro objetivo: **1500**.
- Un archivo por encima del cap blando debe estar en
  `tools/quality/file-size-exceptions.txt` con su techo actual.
- Formato del archivo de excepciones: `<ruta> <techo> <razón>`. Las líneas
  que empiezan por `#` son comentario.
- El techo **solo baja**. El script compara el archivo de excepciones con el
  de la base (merge-base con `origin/main`/`main`, o `HEAD^`) y falla si un
  techo sube o si se añade una excepción nueva.
- También falla si un archivo supera su techo, si una excepción ya no
  corresponde a un archivo de producto o si el archivo ya no necesita
  excepción (está en o por debajo del cap blando).
- Si un archivo encoge, hay que bajar el techo en el mismo commit. Si llega al
  cap blando, se borra la entrada. `--strict-ceilings` convierte el aviso de
  techo holgado en error.
- Los archivos por encima del cap duro se listan en el resumen como deuda
  (`above the hard target`); son exactamente los que las olas M2–M6 deben
  partir.

## Fronteras (`check_boundaries.py`)

Reglas incluidas hoy:

| Regla | Falla cuando |
|---|---|
| `core_to_media` | un archivo de `src/runtime/core/` o `wn_core.h` incluye `media/**` o `wn_media.h` |
| `core_to_document` | core incluye `document/**` |
| `core_to_platform` | core incluye `wn_ime.h` |
| `document_to_core` | document incluye `wn_core.h` o `core/**` |
| `media_to_core_internal` | media incluye `core/**` |
| `registry_to_mf` | `media_registry.c` incluye `media_mf.h` |
| `include_to_src` | `include/**` incluye `src/**` |

La deuda conocida vive en `tools/quality/boundary-exceptions.txt` con formato
`<regla> <archivo> <include> <razón>`. Una arista nueva falla; una excepción
que ya no aparece se reporta como `stale` para que se borre. El checker solo
reporta: nunca reescribe includes ni el archivo de excepciones.

## Higiene de diff (`check_hygiene.py`)

Analiza solo las líneas añadidas de un diff, no todo el histórico. Detecta:

- rutas absolutas de usuario (perfil de Windows o home POSIX);
- tokens (`ghp_`, `github_pat_`, `sk-`, `AKIA...`, `xox...`) y claves PEM;
- asignaciones de secreto (`password = "..."`, `api_key: "..."`);
- nombres de máquina (`DESKTOP-...`, `LAPTOP-...`) y rutas UNC;
- referencias al host consumidor.

Uso:

```powershell
python tools/quality/check_hygiene.py --range HEAD^..HEAD
python tools/quality/check_hygiene.py --staged
python tools/quality/check_hygiene.py --worktree
```

Sin argumentos resuelve la merge-base con `origin/main` o `main`, luego
`HEAD^..HEAD` y, si no hay git, el árbol de trabajo. Una línea con el marcador
`hygiene-allow` se omite a propósito.

## Cómo actualizar un baseline

1. Partir el archivo y verificar el gate de comportamiento de la ola.
2. Bajar el techo en `file-size-exceptions.txt` o borrar la entrada.
3. Borrar de `boundary-exceptions.txt` las aristas que la ola haya eliminado.
4. Ejecutar los cuatro scripts y commitear la evidencia con el cambio.

Nunca se sube un techo ni se añade una excepción nueva dentro de una ola de
refactor: eso requiere una decisión de revisión separada.


## Carriles de test: corrección (`test all`) y rendimiento (`test perf`)

El reloj de pared no es una propiedad del artefacto: otra compilación en la
misma máquina puede perder un frame sin que exista una regresión. Por eso el
test se parte en dos carriles con contratos distintos:

| Carril | Comando | Qué exige | Determinista |
|---|---|---|---|
| Corrección | `python tools/cli.py test all --no-wgpu` | sesión, semántica de hilos, píxeles de controles/color/frames, snapshots, subtítulos, estructura del bench, hashes de blob y conteos de checks | sí: verde con la máquina cargada |
| Rendimiento | `python tools/cli.py test perf --no-wgpu` | fps sostenido, frames descartados, presupuestos de upload/seek/close y de frame de UI | no: mide la máquina y puede fallar bajo carga |

`test all` corre cada sonda exactamente una vez y no reintenta nada. Las
verificaciones de reloj de pared que las sondas imprimen se siguen ejecutando
(una sola vez) y se reportan como `perf-only` cuando fallan, pero no tumban
este carril; los chequeos estructurales de la misma sonda sí lo tumban.

`test perf` compila y corre las mismas sondas, sin reintentos, y exige cada
presupuesto y cada etiqueta de la tabla `PERF_BUDGETS` de
`tools/wn_cli/suites.py`. Imprime una línea por presupuesto con su umbral y el
veredicto, además de las métricas `[metric]`/`[info]` del binario:

- `media_thread_test`: peor frame de UI <= 16 ms; cierre con lectura bloqueada
  < 500 ms; espera de detach >= 400 ms y < 700 ms.
- `media_perf_test`: `upload_ms_last` < 2 ms.
- `media_bench` (1080p y 720p): `present_fps` >= 29; `dropped_delta` <= 2;
  seek corto hacia delante < 1500 ms; peor frame de UI <= 16 ms; en la ruta de
  software, upload típico < 2 ms y peor < 8 ms.
- `media_mf_smoke`: >= 30 frames decodificados dentro del plazo de 6 s; peor
  frame de render <= 16 ms.

Cómo leer un fallo de `test perf`: la línea `[perf] ... -> FAIL` nombra el
presupuesto y las líneas `[metric]`/`[info]` dan el valor medido. Si la
máquina estaba compilando o con carga, repetir en reposo antes de tratarlo como
regresión. Nunca se sube un umbral para hacerlo pasar y nunca se añade un
reintento: un umbral incorrecto se reporta y se cambia en una revisión aparte.

Los fixtures reales de media (`test-h264-aac.mp4`, `bench-1080p.mp4`,
`bench-720p.mp4`, `av-60s.mp4`) no están en el repo. Por defecto se buscan en
`%TEMP%/opencode/media-fixtures`; `WN_MEDIA_FIXTURES` apunta a otro
directorio. Si faltan, las sondas de Media Foundation imprimen `SKIP` en ambos
carriles.
