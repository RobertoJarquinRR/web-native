# Runtime test suites

Los gates vivos se ejecutan con `wn-cli`:

```powershell
python tools\cli.py test all
python tools\cli.py test all --no-wgpu
python tools\cli.py test suite <nombre>
```

## Artefactos (una corrida, un directorio)

Cada corrida escribe en un directorio propio:

    %TEMP%\wn-tests\run-<pid>-<n>\<suite>\...

Ninguna suite escribe ya en el checkout, así que dos gates en paralelo (varios
agentes en la misma máquina) no se pisan los blobs, PNG, binarios ni informes.
El CLI imprime el directorio al final de la corrida. Para fijar la ubicación:

```powershell
$env:WN_TEST_OUT = "$env:TEMP\wn-artifacts"   # o: --out-dir <directorio>
python tools\cli.py test all --no-wgpu
```

Cada corrida crea un subdirectorio `run-<pid>-<n>` exclusivo dentro de la base
indicada; nunca reutiliza uno existente. Las páginas de fixture se copian a ese
directorio antes de que `make_images.py`/`make_poster.py` escriban al lado del
HTML que consume `frontend-rust`, y los goldens se leen siempre del repo.

El demo ABI de `input` hace Ctrl+C/X/V contra el portapapeles de Windows, que
es un recurso de toda la máquina. La suite toma un mutex con nombre
(`Local\wn-test-clipboard`) solo durante esa invocación, de modo que dos
corridas de este harness no se pisen el portapapeles entre sí, y reintenta la
invocación si falla: el propio Windows abre el portapapeles unos milisegundos
después de cada escritura (historial de portapapeles) y el `OpenClipboard`
inmediato del demo puede recibir `ERROR_ACCESS_DENIED`. Cada intento se imprime
y el fallo final se propaga; ninguna comprobación del demo cambia.

Las mediciones con presupuesto de tiempo de `media` (`media_thread_test`,
el smoke de Media Foundation, el anillo de rendimiento y el benchmark E5a1) se
remiden si la medición se pasa del presupuesto por la carga de otra corrida en
la misma máquina: se imprime cada medición y un fallo real falla todos los
intentos (política de AGENTS.md para pruebas sensibles al tiempo). Ninguna
comprobación cambia.

| Suite | Directorio | Cubre |
|---|---|---|
| `css` | `css/` | radios, borde uniforme, sombra, imagen; píxeles + campos vía `wnui-dump --json` |
| `fidelity` | `fidelity/` | E1: font-weight, `text-align`, `line-height`, `margin:auto`, flex; overrides de layout/estilo v7 |
| `dynamic` | `dynamic/` | `set_visible`, clone/append/remove, demo ABI |
| `input` | `input/` | caret, selección, clipboard, demo ABI |
| `offscreen` | `offscreen/` | readback, caché de imágenes, D3D11 vs wgpu |
| `text` | `text/` | contrato de texto (backend falso), medición DirectWrite, atlas, wrapping, documento |
| `blob` | `blob/` | loader `.wnui`, builtin vs archivo, píxeles (`max=0`) |
| `media` | `media/` | blob v7 `<video>` (`src=0` incluido), layout/paint, `media_null`, ABI v8, sesión inline + worker, `media_test`, sink RGBA D3D11, smoke real de Media Foundation y parser SRT/WebVTT E7a |
| `dump` | `dump/` | `wnui-dump` texto/JSON, golden y errores de archivo |

Todos los fixtures emiten el documento con `frontend-rust --emit-blob` desde
HTML/CSS y lo embeben como `builtin_blob.h`. No hay árbol JSON intermedio ni
cabeceras de nodos generadas.

## `input`

El demo ABI (`examples/input.c`) y el demo de ventana
(`tools/runtime/window.c`) comparten el seam `wn_clipboard_ops`
(`src/runtime/wn_clipboard.h`): una tabla de `set/get` cuyo valor por defecto
es el portapapeles real de Windows. La suite pasa `--clipboard=memory` a ambos
demos, de modo que copy/cut/paste usan un buffer del proceso y el resultado no
depende de qué otro programa tenga abierto el portapapeles del escritorio. El
core no cambia: `wn_core_input_copy/cut/paste` siguen recibiendo el buffer del
llamador y las mismas comprobaciones de selección se ejecutan igual.

Comprobación manual de la integración real, fuera del gate:

```powershell
# desde src/runtime/tests/input/out, con el escritorio libre
.\input.exe --frames 8 --clipboard=windows
```

Debe imprimir `input: clipboard copy + paste = "abca"` e `input: PASS`. Si otro
proceso mantiene el portapapeles abierto puede fallar: esa dependencia es
justamente la que la suite ya no tiene, y por eso esta prueba es manual.

## `text`

`contract_test.c` corre sobre `fake_text.c`, un backend determinista instalado con
`wn_text_test_use_backend()` (hook de test, fuera del ABI): la lógica de contrato
no toca DirectWrite en tiempo de ejecución. El binario, en cambio, se compila como
el resto de la suite: incluye `text_directwrite.cpp`, enlaza `dwrite.lib` y necesita
`fixture/builtin_blob.h` del directorio de la corrida porque
`wn_core.c` lo incluye para
`wn_document_builtin()`. Bloquea que `max_width` siga siendo solo una pista del
backend, el corte greedy con slices exactos, `set_text` (medida + geometría
pintada), el aislamiento de la caché de líneas por texto/tamaño/peso/ancho —todas
las comprobaciones usan la familia `"fake"`, así que la separación por familia no
se ejerce— y la supervivencia de entradas publicadas a una tormenta de fallos.
`text_block_test.c` fija el bloque derivado que comparten layout, paint e input
(alto de caja, leading medio, altura medida de una línea sin restricción, y el
espaciado/centrado vertical de las líneas pintadas). También fija la
bandera interna `measured`: con un backend cuyo `measure` falla pero cuyo
`shape` sigue funcionando, el bloque conserva la caja sintética para
layout/paint y el input vuelve a su fallback histórico `1.35 * font_size`.
`measure_test.c` es el
smoke del backend real: en Windows debe pasar; fuera de Windows, donde no hay
backend, reporta `SKIP`.

## `media`

`media/page/index.html` es una página real con cinco `<video>`: póster, sin
póster, `object-fit: contain`, `object-fit: cover` y sin tamaño CSS (default
300×150). `make_poster.py` genera un póster determinista 300×150. La suite fija
el hash del blob v7, verifica la sección `media` y sus rechazos de loader
(`media_blob_test.c`, incluido `src = 0` para el nodo reproductor del host), el
HTML→blob→load→layout/paint (`media_layout_test.c`), la cadena de proveedores,
el handshake, los eventos y la ABI (`media_abi_test.c`).

E4 añade el camino real de frame con el proveedor sintético `media_test`
(solo tests; no está en el CMake de producto):

- `media_test_provider_test.c`: PTS monótono, duración, determinismo,
  seek y contrato de `wn_frame_lease`.
- `media_session_test.c`: máquina de estados completa, preload/autoplay,
  idempotencia, seek/clamp, loop, ENDED→restart, nodo sin fuente y fugas de
  buffer. Reloj inyectado, sin hilos.
- `media_frame_test.c` + `verify_media_frames.py`: póster → primer frame →
  seek → pausa sobre D3D11 offscreen (`frame_poster/first/seek/paused.png`),
  tres `wn_video_batch` con textura real y `object-fit` fill/contain/cover.

`runtime_media.exe` sigue pintando póster/placeholder sin proveedor;
`verify_media.py` conserva la comprobación exacta de geometría y color de esa
ruta. Sin proveedor, `open` termina en `WN_MEDIA_UNSUPPORTED_CONTAINER`; nunca
se simula reproducción.

E5a añade el hilo por sesión y el decodificador real:

- `media_thread_test.c`: reloj inyectado y el modo worker activado con
  `wn_core_set_media_threads()`. Fija OPENING→OPENED, play/pause, seek con
  flush+serial (ningún frame anterior al target), seek en reproducción, loop,
  ENDED, `close` bloqueado <500 ms, detach contado y el peor frame de UI <16 ms.
- `media_mf_smoke.c` + `verify_mf_frames.py`: MP4 H.264/AAC real (640×360, 6 s)
  por `media_mf` y el sink D3D11 offscreen. Exige 30+ frames, PTS creciente,
  seek a 3 s, `mf_first/mid/seek.png` no vacíos y distintos, y reporta el peor
  render (≈4 ms en el hardware de referencia). MKV es best-effort: reproduce o
  falla con error tipado, nunca crash. Si MF o el códec no están, imprime
  `SKIP` con motivo.
- Los fixtures MP4/MKV viven en
  `C:\Users\Rober\AppData\Local\Temp\opencode\media-fixtures`; son locales y no
  entran al repo. `media_test` sigue siendo el golden determinista.

E7a añade el parser de subtítulos, todavía sin overlay:

- `media/subtitles/` (`parse.c`, `index.c`, `io.c`, `pool.c`, `api.c` y
  `subtitles_internal.h`) parsea SRT y WebVTT desde memoria o archivo, indexa
  cues, aplica un delay firmado en el lookup y resuelve el conjunto activo y el
  siguiente cue por búsqueda binaria.
- `subtitles_test.c` cubre formatos, BOM/CRLF, solapes, cues malformados,
  offsets, seeks, errores de archivo y fugas en cargas repetidas (160 checks).

E5c añade la ruta de color y hardware:

- `media_color_test.c` + `verify_media_color.py` cubren NV12/P010,
  BT.601/709/2020, limited/full y rotación 90/180/270 (100 sondas RGB).
- `media_bench.c` reporta formato, imports nativos, tiempos de import/upload,
  CPU y FPS; la ruta hardware usa D3D11VA + `ID3D11VideoProcessor`, y
  `WN_MEDIA_MF_SOFTWARE=1` fuerza NV12 software.
- Medido en Intel HD: 1080p 29.9 fps con import típico 0.4–0.7 ms,
  CPU 1.6–2.6 % y peor frame UI 1.5 ms; software NV12 baja a CPU 61–76 %.

## `dump`

`dump/canonical.txt` es el golden de la proyección de texto del blob canónico
(960x640). Lo produce `src/runtime/tools/wn_dump.c` con el mismo loader del
runtime. El golden detecta cambios silenciosos del dump; **no es un contrato**:
la invariante primaria es el SHA-256 del `app.wnui` y el render idéntico al
builtin (`blob`). Si el formato del dump cambia a propósito, se regenera el
golden junto con el blob.

## `css`

`css/page/{card,control,none}.html` + `.css` son páginas reales; la suite las
compila con `frontend-rust --emit-blob`, fija sus tres hashes y comprueba los
campos del documento con `wnui-dump --json`. `verify_css.py` conserva además las
comprobaciones de píxeles contra `expected/control_legacy.png`, que no se
modifica: `control` demuestra que la ruta sin CSS v3 es idéntica a la de antes.

## Layout overrides (ABI v7)

`core/layout_override_test.c` corre dentro del suite `fidelity` con un blob
construido en memoria (sin GPU ni fixtures): fija tamaño y posición, comprueba
el rect resultante y la reconstrucción de la display list, restaura con
`WN_AUTO` (incluido un ancho porcentual y un par `right`/`bottom`), valida la
base de un clon y confirma que handles/valores inválidos y un nodo `static`
para `set_position` no cambian nada.

## Style overrides (ABI v7)

`core/style_override_test.c` corre con el backend de texto falso sensible a
familia/tamaño/peso (sin DirectWrite) y un documento construido en memoria:
fija que el color de texto llega a los vértices de glifo y hereda desde un
contenedor (con prioridad del override propio y reset por nodo/ancestro), que
el fondo cambia la pasada sólida de un nodo `static` y se restaura, que
familia/tamaño/peso cambian la medida y el layout y vuelven a la métrica
compilada, que la capa de familia recursiva llega a los descendientes sin tocar
la caja de una imagen, que un clon copia el override y su reset cae en su base
compilada, y que handles/valores/máscaras inválidos no cambian nada.

## Histórico

El piloto vivo es `benchmarks/pilot-media-library/` y se ejecuta con
`python tools\cli.py bench pilot`; el runtime no consume JSON intermedio.
