# Media v1 — `<video>` de primera clase y códecs como proveedores

> **Estado:** Fase A (E3a), E4, E5a, E5a1 (rendimiento), E5a.2 (snapshot one-shot), E5b (audio WASAPI, resampler, reloj maestro), E5c (NV12/P010, shaders YUV y D3D11VA), E7a (parser SRT/WebVTT), E7b (pistas añadidas por el host y overlay de texto) y E8a (controles nativos de video) implementadas. El elemento video, la seccion media (que nacio en blob v7), el registro de proveedores, media_null, la superficie wn_node_media_*, el driver de sesion con estados e hilo por sesion, media_test (solo tests), el sink D3D11 RGBA/BGRA y de dos planos NV12/P010, el proveedor real media_mf (Media Foundation, H.264/HEVC, D3D11VA) y el sink de audio WASAPI con resampler y reloj de audio (E5b) estan en el arbol. ASS/PGS, HDR y el resto de la fase E8b siguen fuera. Cualquier implementacion que contradiga este documento es un bug, no una variante.
>
> **Plan de ejecución:** `docs/media-roadmap.md` secuencia las olas E5–E8,
> sus gates y las estimaciones con agentes. Este documento sigue siendo el
> contrato; el roadmap no cambia la ABI ni el blob.
>
> **Modo de hilos (E5a):** el build de producto (`WN_MEDIA_THREADS=1`, por
> defecto en CMake) abre **un hilo de media por sesión**; todas las llamadas al
> proveedor ocurren ahí y la UI solo presenta/sube como máximo un frame por nodo
> y render. Los tests directos de `tools/wn_cli/suites.py` dejan la macro sin
> definir (inline, determinista) y `wn_core_set_media_threads(core, 1)` permite
> ejercer el worker desde `media_thread_test`. La API y las reglas de propiedad
> de §3.6 son las mismas en ambos modos.
>
> **Backend (decisión 2026-11-27):** Windows + D3D11 únicamente. Media
> Foundation es el primer decodificador real; wgpu queda aparcado y FFmpeg es un
> proveedor opcional futuro (E6), nunca una dependencia del core.
>
> **Controles nativos (E8):** un `<video controls>` ya no depende de un overlay
> del host. `src/runtime/media/controls/` dibuja y enruta la barra
> (play/pause, tiempo/duración, seek, mute y volumen) desde el estado real de la
> sesión, sin ABI ni blob nuevos. Siempre visible, sin auto-hide; fullscreen,
> PiP, velocidad y menús de pista quedan fuera de esta ola (§4.7).
>
> **Regla de oro:** `<video>` es un **elemento del runtime** (nodo, layout,
> pintado, eventos, estado). El **códec, el demuxer y el sink de audio son
> capacidades opcionales**. El motor nunca depende de FFmpeg para arrancar y
> nunca empaqueta un decodificador en el core.
>
> **Nota de estado (2026-11-30):** este documento nació con el bump a blob v7.
> El formato vigente es **blob v10**; la sección `media` (id 7) no cambió y
> `WN_MEDIA_ABI_VERSION` sigue en 1 con ABI C 8. Las referencias a "blob v7"
> describen el origen del contrato, no la versión actual. El mapa completo de
> archivos está en [`modules.md`](modules.md) y los límites cerrados en
> [`limitations.md`](limitations.md).

## 0. Resumen de la decisión

| Decisión | Elegido | Alternativa rechazada |
|---|---|---|
| Identidad del elemento | `kind = 6` (`video`) en el blob v7, con sección `media` | reutilizar `kind:image`, flag opcional en el nodo |
| Atributos del elemento | sección opcional `media` (id 7), 16 bytes por nodo | crecer `WnBlobNode` (252 B) para todos los nodos |
| Versión del blob | **un** bump a `WN_BLOB_VERSION 7` | lector dual v6/v7, shims de compatibilidad |
| Decodificación | proveedores enchufables (`wn_media_provider_ops`) | FFmpeg dentro del core |
| Proveedor obligatorio | `media_null` (siempre presente, nunca acierta) | cadena opcional que puede quedar vacía |
| Superficie de pintado | `wn_video_sink_ops` (interno, renderer) | exponer D3D11/wgpu en la ABI pública |
| Reloj maestro | sink de audio; reloj de pared si no hay audio | reloj de vídeo mandando sobre el audio |
| Subtítulos | cues en el runtime; libass/PGS como módulos opcionales | subtítulos dentro del decodificador |
| Prioridad de fases | software primero; D3D11VA después; wgpu diferido | zero-copy desde el día uno |

El ABI público sube a `WN_ABI_VERSION 8` (aditivo: funciones nuevas, familia de
eventos nueva, ningún struct existente cambia) y estrena cabecera propia
`include/webnative_media.h` con `WN_MEDIA_ABI_VERSION 1`, versionada aparte
porque la compilan terceros.

---

## 1. Alcance y no-goals

### 1.1 Semántica de `<video>`

`<video>` es un **elemento reemplazado** con caja propia, como `<img>`:

- Participa del layout normal (block/flex/grid, `position`, `z-index`,
  `overflow`, `opacity`, `border-radius`). `object-fit` (`fill|cover|contain`)
  vive en el nodo, no en el renderer.
- Su tamaño intrínseco **no se hornea**: lo publica el runtime cuando el
  proveedor abre el contenedor (`OPENED`) o cuando el póster se decodifica.
  Orden de resolución: `width`/`height` declarados en CSS → tamaño intrínseco
  conocido (media info con rotación aplicada, o póster) → `300 × 150` (default
  de elemento reemplazado, igual que HTML).
- `poster` se pinta mientras no se haya presentado ningún frame de vídeo:
  antes de `play()`, en `IDLE`, en `ERROR` y durante `SEEKING` si nunca hubo
  frame. Una vez presentado un frame, el último frame queda congelado en
  pausa; no se vuelve al póster (comportamiento HTML).
- `loop` reinicia en `duration_us` sin pasar por `ENDED`.
- `muted` arranca con ganancia 0 y **sin sink de audio** (ver §5.4).
- `controls` es **intención del documento**. Con el flag puesto, el motor
  dibuja y enruta su propia barra nativa (§4.7): no hay overlay del host, ni
  controles falsos, ni progreso inventado. Sin el flag el nodo no pinta barra y
  el host conserva la libertad de superponer la suya si lo desea.
- `autoplay` se honra siempre, también sin `muted`: esto es una app de
  escritorio, no un navegador, así que no hay política de gesto de usuario.
  Se documenta como desviación deliberada de la web.

Fuentes: **solo archivos locales**. `src` es una ruta (absoluta, relativa al
CWD del proceso — igual que `img` hoy — o UNC). Se rechaza cualquier cadena con
un esquema (`://`). No hay `<source>` hijos, ni `type`, ni `crossorigin`, ni
`MediaSource`, ni red, ni DRM, ni streaming adaptativo.

Sin JS: el host controla la reproducción con las funciones de §3.9. El
documento solo declara intención (`autoplay`, `loop`, `muted`, `controls`,
`preload`).

### 1.2 Qué significa "proveedor opcional"

Un **proveedor** implementa demux + decode. Es una capacidad del *proceso*, no
del documento:

- El documento no nombra códecs ni proveedores. El mismo `.wnui` abre en una
  build con FFmpeg y en una build sin él; la diferencia es qué archivos
  reproducen, no qué documento es válido.
- La cadena de proveedores siempre termina en `media_null`, que **nunca
  acierta** y produce un error tipado. Así "no hay códec" es un camino
  normal y testeable, no un `NULL` sin explicación.
- Un build sin ningún proveedor real sigue siendo válido: el motor compila,
  carga documentos con `<video>`, pinta póster/fondo y emite
  `WN_MEDIA_EVENT_ERROR` al intentar abrir.

### 1.3 No-goals de v1

- Red, HTTP/HLS/DASH, `MediaSource`, DRM (Widevine/PlayReady), captura de
  cámara/micrófono.
- Transcoding, filtros, ecualizador, efectos de audio.
- Multi-pista de vídeo simultánea (>1 stream de vídeo activo).
- `playbackRate != 1.0` (la superficie interna reserva
  `wn_media_session_set_rate`, que rechaza todo salvo `1.0` en las fases A–C).
- Subtítulos con estilos arbitrarios, karaoke, fuentes embebidas, bidi/RTL
  (limitación heredada del motor de texto).
- HDR real (salida PQ/scRGB) hasta la fase D.
- Reproducir audio sin un `<video>` que lo posea (no hay elemento `<audio>` en
  v1; un archivo solo-audio se abre igual en un nodo `video`).

### 1.4 El audio no se pinta

El audio **no entra en la display list**, no genera vértices, no toca el
atlas ni las texturas. Su camino (implementado en E5b, §5.1) es:

```
paquete → decode → resample → ring SPSC → sink (WASAPI/miniaudio) → dispositivo
```

Sin un dispositivo o con `WN_MEDIA_OPEN_AUDIO_OFF`, el reloj es virtual (§3.7)
y la reproducción es silenciosa. Con sink (E5b), el único contacto entre audio
y pintado es el **reloj**: el sink publica la posición audible y el vídeo se
agenda contra ella (§3.7, §5.2).

---

## 2. Sección media (nació en blob v7; sin cambios hasta v10)

### 2.1 Kind y registro de nodo

`WnBlobNode` **no cambia**: sigue midiendo 252 bytes y no gana campos. Un
`<video>` se identifica por:

```
kind = 6   /* WN_BLOB_NODE_VIDEO / R2_NODE_VIDEO / KIND_VIDEO */
```

`WnBlobNode` es el registro genérico de caja y estilo (geometría, colores,
flex, `position`, `z_index`, `opacity`, `object_fit`…). Todo eso aplica a
`<video>` sin cambios. Lo que es específico de media viaja en la sección 7.

El nodo declara además, obligatoriamente:

| Campo del nodo | Valor en `video` |
|---|---|
| `kind` | `6` |
| `object_fit` | `0/1/2` (`fill/cover/contain`), igual que `img` |
| `image_src` | **0** (el loader lo rechaza si no es 0) |
| `image_alt` | **0** (idem) |
| `image_width`, `image_height` | **0** (el tamaño intrínseco es runtime) |
| resto | igual que cualquier caja |

Reusar `image_src` para la ruta del vídeo sería exactamente el hack que este
documento prohíbe (§2.6).

### 2.2 Sección `media` (id 7)

Sección opcional, **ausente** si el documento no tiene ningún nodo `video`.
Secuencia de registros de 16 bytes en orden estricto de índice de nodo
(creciente, sin duplicados), uno por cada nodo `video`:

```c
/* src/runtime/document/wn_blob.h - sección media (formato v10) */
#define WN_BLOB_SECTION_MEDIA 7u

typedef struct {
    int32_t  node;      /* índice del nodo; kind debe ser 6 */
    uint32_t src;       /* strings offset; 0 = sin fuente todavía */
    uint32_t poster;    /* strings offset; 0 = sin póster */
    uint8_t  flags;     /* WN_MEDIA_FLAG_* */
    uint8_t  preload;   /* 0 none, 1 metadata (default), 2 auto */
    uint8_t  reserved[2]; /* 0 */
} WnBlobMediaRecord;   /* 16 bytes */

#define WN_MEDIA_FLAG_CONTROLS 0x01u
#define WN_MEDIA_FLAG_AUTOPLAY 0x02u
#define WN_MEDIA_FLAG_LOOP     0x04u
#define WN_MEDIA_FLAG_MUTED    0x08u
/* bits 4..7 reservados: el loader los rechaza */
```

`preload` replica el atributo HTML:

| Valor | Nombre | Efecto en runtime |
|---|---|---|
| 0 | `none` | no se abre sesión hasta `play()`; se pinta el póster |
| 1 | `metadata` | se abre y se hace `probe` (duración/streams) al cargar; sin decode |
| 2 | `auto` | se abre, `probe` y se decodifica el primer frame (queda en pausa) |

El default es `1`: el póster se ve y la duración está disponible para la barra
nativa (§4.7) sin gastar decode.

**Nodo reproductor sin fuente (`src = 0`).** Un `<video>` puede declararse sin
`src` para que el host lo use como reproductor: el documento reserva la caja, el
póster y el layout, y el host llama `wn_node_media_set_source` antes de
`open`/`play`. No es un hack de "imagen con ruta de vídeo": sigue siendo
`kind = 6`, con su sección `media` obligatoria, sus flags y su ciclo de vida.
`poster` es opcional. Sin fuente, el nodo pinta póster o placeholder y
`wn_node_media_open` devuelve `WN_ERR_STATE` (y emite `WN_MEDIA_EVENT_ERROR`
con `detail`), sin crash. `preload`/`autoplay` no abren un nodo sin fuente.
Esto es lo que el host necesita para congelar/descongelar su documento sin
hornear una ruta de reproducción (ver §11). El frontend emite `kind = 6` y un
registro `media` con `src = 0` cuando el `<video>` no declara `src`.

### 2.3 Validación del loader

Además de las validaciones actuales (orden, límites, offsets de strings), el
loader de v7 exige:

1. `version == 7`. Cualquier otra versión se rechaza con
   `wn_last_error() = "bad magic or version"`. Sin lector dual.
2. Si existe la sección 7:
   - tamaño múltiplo de 16, al menos un registro;
   - `node` en rango, estrictamente creciente;
   - `kind == 6` para ese nodo;
   - `flags & 0xF0 == 0`; `preload <= 2`; `reserved == 0`;
   - `src` es **0 (sin fuente todavía) o un offset no vacío sin `://`**. El
     registro `media` sigue siendo obligatorio: un nodo `video` sin registro es
     un blob corrupto. Un offset no-cero vacío o con esquema se rechaza;
   - `poster` válido como offset (0 permitido).
3. Todo nodo `kind == 6` tiene **exactamente** un registro en la sección 7.
   Un `video` sin registro, o un registro sobre un nodo que no es `video`, es
   un blob corrupto.
4. `image_src == 0`, `image_alt == 0`, `image_width == 0`, `image_height == 0`
   para nodos `video` (evita que el frontend hornee metadatos de imagen o
   tamaños adivinados).
5. La sección 7 no aparece si no hay nodos `video`.

`wnui-dump` imprime `kind=video` y una línea `media` por nodo; su formato sigue
sin ser contrato.

### 2.4 Lo que NO va en el blob

| Dato | Por qué no |
|---|---|
| proveedor/decodificador | es configuración de instalación, no contenido |
| códec, fourcc, perfil, nivel | lo descubre el proveedor al hacer `probe` |
| contenedor, duración, fps, timebase | metadatos de runtime; cambian con el archivo |
| ancho/alto intrínseco, rotación, HDR | ídem; se publican en `OPENED` |
| frame, textura, `texture_id`, superficie | estado vivo por vista; el blob es inmutable y `mmap` |
| sesión, `handle`, cola, reloj | estado vivo |
| posición, volumen, mute efectivo, pista de subtítulos | preferencias/estado del host |
| sink de audio, dispositivo, latencia | plataforma |
| errores, último estado | runtime |
| pista de subtítulos seleccionada, `subtitle_delay_ms` | preferencia de usuario |

El blob es un **documento**: inmutable, mapeado en solo lectura, compartido por
varias vistas y potencialmente por varios procesos. Meter estado de
reproducción ahí rompe esa propiedad y obliga a remapear/reescribir el archivo.

### 2.5 Política de versión y migración

**Un solo bump: `WN_BLOB_VERSION` de 6 a 7.** No hay bump por feature dentro
de la ola; los campos nuevos de media son aditivos en la sección 7 y no
vuelven a tocar la versión.

El bump es deliberado aunque la sección sea opcional, porque el contrato gana
un **kind de elemento** nuevo: un loader v6 rechazaría el documento con
"unknown kind", que es un diagnóstico peor que "wrong document version". El
número de versión identifica el contrato completo y hace que un toolchain a
medias falle en el sitio correcto.

Consecuencias, todas en el **mismo commit/PR**:

1. `src/runtime/document/wn_blob.h`: `WN_BLOB_VERSION 7`, sección 7 y
   `WnBlobMediaRecord`.
2. `WnBlobNode` **no** cambia de tamaño (252 B). `BLOB_NODE` del frontend Rust
   tampoco.
3. Todos los blobs fijados cambian, porque la cabecera lleva la versión:
   los 18 hashes de `PINNED_BLOBS` (`tools/wn_cli/suites.py`), el builtin
   embebido (`generated/builtin_blob.h`) y el golden
   `src/runtime/tests/dump/canonical.txt` (la primera línea pasa a
   `format=wnui/7`).
4. `docs/wnui-format.md` y `docs/architecture.md` actualizan v6→v7 en la misma
   entrega.
5. Los fixtures se regeneran, no se parchean a mano. El hash nuevo se revisa
   una vez (un punto de auditoría en lugar de dieciocho silenciosos).

**Prohibido:** lector que acepte 6 y 7, campo `version_min`, sección `media`
en v6 "si cabe", o un `#ifdef` de compatibilidad. Pre-1.0 se rompe limpio.

### 2.6 Hacks rechazados (explícito)

| Hack | Por qué se rechaza |
|---|---|
| `kind:image` con `src = "x.mp4"` y sniff por extensión | La identidad del elemento decide hit-test, estado, controles, audio, ciclo de vida y accesibilidad. `wn_node_set_image` "funcionaría" sobre un vídeo y la caché de imágenes (clave = ruta) mezclaría póster y vídeo. |
| Flag opcional `is_media` dentro del nodo imagen | Obliga a ramificar en todos los consumidores igualmente, crece el registro para todas las imágenes y no hay sitio para `controls/autoplay/loop/muted/preload` sin una tabla lateral. |
| Tabla lateral keyed por `node` sin kind nuevo | El nodo seguiría siendo `image`: layout/paint no sabrían que es reemplazado con vídeo, y `set_image`/`set_image_size` seguirían aceptándolo. |
| Meter el códec o el proveedor como string en el blob | Convierte una decisión de instalación en contenido, y crea una superficie de compatibilidad para nombres de códec. |
| Hornear duración/ancho/alto/rotación en el blob | Acopla el compilador a un demuxer, hace el blob dependiente del host y miente si el archivo cambia. |
| Guardar posición/textura/sesión en el blob | El blob es inmutable y compartido; además crece y se reescribe por frame. |
| Nodo `video` que en realidad pinta un `<img>` de póster y delega el playback al host | El host ya puede hacer eso **hoy** con un `img`; no es `<video>`, no hay reloj, ni `loop`, ni subtítulos, ni `object-fit` de vídeo. Se rechaza como sustituto. |

---

## 3. Arquitectura de runtime

### 3.1 Módulos y handles opacos

```
core (C, sin GPU, sin OS)
  └── wn_media_host         registro + sesiones, propiedad de wn_view
        ├── registry        cadena de proveedores, prioridades, plugins
        ├── session         estado, hilos, colas, reloj, scheduling
        └── sinks           vídeo (renderer) y audio (plataforma)

provider (opcional, DLL o compilado)   sinks (renderer / OS)
  demux + decode                          upload / import / present / write
```

Handles, todos opacos e inválidos fuera de su propietario:

```c
typedef struct wn_media_registry wn_media_registry; /* wn_view */
typedef struct wn_media_session  wn_media_session;  /* un nodo <video> vivo */
typedef struct wn_media_packet   wn_media_packet;   /* token del proveedor */
```

`wn_media_packet` no expone bytes al motor: el runtime lo trata como un *token*
que devuelve al mismo proveedor en `decode`. El motor nunca interpreta datos
de códec.

### 3.2 ABI pública de proveedor — `include/webnative_media.h`

Cabecera propia, C puro, sin tipos de C++/STL/.NET, sin excepciones, sin
`wchar_t`. Todo struct empieza por `uint32_t struct_size` (append-only) y toda
enumeración de *kind* reserva 0 para "desconocido".

```c
#define WN_MEDIA_ABI_VERSION 1u

typedef enum wn_media_status {
    WN_MEDIA_OK = 0,
    WN_MEDIA_AGAIN = 1,                 /* reintenta más tarde */
    WN_MEDIA_EOF = 2,
    WN_MEDIA_UNSUPPORTED_CONTAINER = 3,
    WN_MEDIA_UNSUPPORTED_CODEC = 4,
    WN_MEDIA_IO = 5,
    WN_MEDIA_CORRUPT = 6,
    WN_MEDIA_OOM = 7,
    WN_MEDIA_CANCELLED = 8,
    WN_MEDIA_GPU = 9,
    WN_MEDIA_INTERNAL = 10
} wn_media_status;
```

```c
typedef enum wn_container_kind {
    WN_CONTAINER_UNKNOWN = 0, WN_CONTAINER_MP4, WN_CONTAINER_MKV,
    WN_CONTAINER_WEBM, WN_CONTAINER_OGG, WN_CONTAINER_AVI
} wn_container_kind;

typedef enum wn_codec_kind {
    WN_CODEC_UNKNOWN = 0,
    WN_CODEC_H264, WN_CODEC_HEVC, WN_CODEC_VP8, WN_CODEC_VP9, WN_CODEC_AV1,
    WN_CODEC_AAC, WN_CODEC_OPUS, WN_CODEC_VORBIS, WN_CODEC_MP3, WN_CODEC_FLAC
} wn_codec_kind;

#define WN_MEDIA_BIT(kind) (1u << (kind))

typedef enum wn_pixel_format {
    WN_PIXEL_NONE = 0,
    WN_PIXEL_NV12 = 1,      /* 8-bit 4:2:0, 2 planos (Y + UV interleaved) */
    WN_PIXEL_P010 = 2,      /* 10-bit 4:2:0 en 16 bits, 2 planos */
    WN_PIXEL_RGBA8 = 3,     /* 8-bit RGBA, 1 plano */
    WN_PIXEL_BGRA8 = 4,     /* 8-bit BGRA, 1 plano (MF RGB32/ARGB32, E5a1) */
    WN_PIXEL_NATIVE = 16    /* superficie GPU opaca; ver native_kind */
} wn_pixel_format;

typedef enum wn_sample_format {
    WN_SAMPLE_NONE = 0, WN_SAMPLE_F32 = 1, WN_SAMPLE_S16 = 2
} wn_sample_format;

/* Discriminante de la superficie nativa. Nunca se incluye la cabecera del
 * backend: el puntero es opaco para el motor y solo lo consume el sink. */
typedef enum wn_native_kind {
    WN_NATIVE_NONE = 0, WN_NATIVE_D3D11 = 1, WN_NATIVE_D3D12 = 2,
    WN_NATIVE_VULKAN = 3, WN_NATIVE_METAL = 4
} wn_native_kind;

/* Máscara de color empaquetada en wn_video_frame.color. */
#define WN_MEDIA_COLOR(matrix, range, primaries, transfer) \
    ((uint32_t)(matrix) | ((uint32_t)(range) << 8) | \
     ((uint32_t)(primaries) << 16) | ((uint32_t)(transfer) << 24))
typedef enum wn_color_matrix {
    WN_MATRIX_BT601 = 0, WN_MATRIX_BT709 = 1, WN_MATRIX_BT2020_NCL = 2
} wn_color_matrix;
typedef enum wn_color_range { WN_RANGE_LIMITED = 0, WN_RANGE_FULL = 1 } wn_color_range;
typedef enum wn_color_primaries {
    WN_PRIMARIES_BT709 = 0, WN_PRIMARIES_BT2020 = 1, WN_PRIMARIES_DISPLAY_P3 = 2
} wn_color_primaries;
typedef enum wn_transfer_fn {
    WN_TRANSFER_SDR = 0, WN_TRANSFER_PQ = 1, WN_TRANSFER_HLG = 2
} wn_transfer_fn;
```

Capacidades y descubrimiento:

```c
typedef struct wn_media_caps {
    uint32_t struct_size;
    uint32_t flags;            /* WN_MEDIA_CAP_* */
    uint32_t containers;       /* WN_MEDIA_BIT(wn_container_kind) */
    uint32_t video_codecs;     /* WN_MEDIA_BIT(wn_codec_kind) */
    uint32_t audio_codecs;
    uint32_t pixel_formats;    /* WN_MEDIA_BIT(wn_pixel_format) */
    uint32_t max_video_width, max_video_height;
    uint32_t max_audio_channels;
} wn_media_caps;

#define WN_MEDIA_CAP_ASYNC        0x0001u /* decodifica fuera del hilo de UI */
#define WN_MEDIA_CAP_HW_DECODE    0x0002u /* produce WN_PIXEL_NATIVE */
#define WN_MEDIA_CAP_SUBTITLES    0x0004u /* expone streams TEXT/BITMAP */
#define WN_MEDIA_CAP_AUDIO        0x0008u
#define WN_MEDIA_CAP_SEEK         0x0010u
#define WN_MEDIA_CAP_HDR          0x0020u
```

Streams e info de contenedor:

```c
typedef enum wn_stream_type {
    WN_STREAM_UNKNOWN = 0, WN_STREAM_VIDEO, WN_STREAM_AUDIO,
    WN_STREAM_TEXT, WN_STREAM_BITMAP
} wn_stream_type;

typedef struct wn_media_stream_info {
    uint32_t struct_size;
    uint32_t type;                 /* wn_stream_type */
    uint32_t codec;                /* wn_codec_kind */
    int32_t  index;                /* índice del proveedor */
    int64_t  duration_us;
    int32_t  width, height;        /* vídeo: coded */
    int32_t  display_width, display_height; /* tras rotación y PAR */
    uint32_t rotation_deg;         /* 0/90/180/270 */
    int32_t  sample_rate, channels;/* audio */
    uint32_t color;                /* WN_MEDIA_COLOR(...) */
    char     language[4];          /* ISO-639-2 + NUL; "" si no hay */
} wn_media_stream_info;

typedef struct wn_media_info {
    uint32_t struct_size;
    uint32_t flags;                /* WN_MEDIA_INFO_* */
    uint32_t container;            /* wn_container_kind */
    uint32_t stream_count;
    int64_t  duration_us;
    wn_media_stream_info video;    /* primer stream de vídeo, o type=0 */
    wn_media_stream_info audio;    /* primer stream de audio, o type=0 */
} wn_media_info;

#define WN_MEDIA_INFO_SEEKABLE 0x01u
#define WN_MEDIA_INFO_VFR      0x02u
#define WN_MEDIA_INFO_HDR      0x04u
```

`probe` es barato (cabecera + índice, sin decode) y **debe** costar menos de
16 ms; el runtime lo llama desde el hilo de media, nunca desde el de UI.

Frames, paquetes y *leases*:

```c
/* El runtime llama release() exactamente una vez, desde cualquier hilo,
 * después de que el sink termine con el frame. Debe ser thread-safe y no
 * bloquear. */
typedef struct wn_frame_lease {
    void  *object;
    void  (*release)(void *context, void *object);
    void  *context;
} wn_frame_lease;

typedef struct wn_media_plane {
    const uint8_t *data;   /* NULL en un frame nativo */
    int32_t stride;        /* bytes por fila */
    int32_t width, height; /* muestras del plano */
} wn_media_plane;

typedef struct wn_video_frame {
    uint32_t struct_size;
    uint32_t format;                /* wn_pixel_format */
    int32_t  coded_width, coded_height;
    int32_t  display_width, display_height; /* rotación + PAR aplicados */
    uint32_t rotation_deg;
    uint32_t planes;                /* 1..3 */
    wn_media_plane plane[3];
    int64_t  pts_us;
    int64_t  duration_us;
    uint32_t flags;                 /* WN_FRAME_* */
    uint32_t color;                 /* WN_MEDIA_COLOR(...) */
    void    *native_texture;        /* WN_PIXEL_NATIVE: opaco, nunca deref */
    uint32_t native_kind;           /* wn_native_kind */
    uint32_t native_slice;          /* slice del array (D3D11VA DPB) */
    wn_frame_lease lease;
} wn_video_frame;

#define WN_FRAME_KEY      0x01u
#define WN_FRAME_EOS      0x02u
#define WN_FRAME_CORRUPT  0x04u
#define WN_FRAME_OVERLAY  0x08u  /* subtítulo bitmap (PGS/VobSub) */

typedef struct wn_audio_frame {
    uint32_t struct_size;
    uint32_t sample_format;         /* wn_sample_format */
    int32_t  sample_rate;
    int32_t  channels;
    uint32_t channel_mask;          /* máscara WAVE; 0 = por defecto */
    int32_t  frame_count;           /* muestras por canal */
    const void *data;               /* interleaved: frame_count * channels */
    int64_t  pts_us;
    wn_frame_lease lease;
} wn_audio_frame;

typedef struct wn_media_packet {
    uint32_t struct_size;
    uint32_t stream;                /* índice de wn_media_stream_info.index */
    uint32_t type;                  /* wn_stream_type */
    uint32_t flags;                 /* WN_PACKET_* */
    int64_t  pts_us;
    int64_t  duration_us;
    void    *token;                 /* opaco; válido hasta decode()/flush() */
} wn_media_packet;

#define WN_PACKET_KEY 0x01u
#define WN_PACKET_EOS 0x02u
```

Descripción de apertura y la vtable del proveedor:

```c
typedef struct wn_media_open_desc {
    uint32_t struct_size;
    const char *path_utf8;          /* válida durante open(); el proveedor copia */
    uint32_t flags;                 /* WN_MEDIA_OPEN_* */
    uint32_t allowed_formats;       /* formatos que el sink acepta; 0 = cualquiera CPU */
    uint32_t native_kind;           /* WN_NATIVE_* del sink; 0 = sin HW */
    void    *native_device;         /* opaco; solo para decodificación HW */
    int32_t  max_width, max_height; /* techo de resolución */
    int32_t  audio_sample_rate;     /* 0 = el del dispositivo */
    int32_t  audio_channels;
} wn_media_open_desc;

#define WN_MEDIA_OPEN_VIDEO_OFF 0x01u
#define WN_MEDIA_OPEN_AUDIO_OFF 0x02u
#define WN_MEDIA_OPEN_LOOP      0x04u

typedef struct wn_media_provider_ops {
    uint32_t struct_size;           /* sizeof(wn_media_provider_ops) */
    uint32_t abi_version;           /* WN_MEDIA_ABI_VERSION */
    const char *name;               /* "null", "ffmpeg-lgpl", "mf", ... */

    void (*caps)(void *context, wn_media_caps *out);
    wn_media_status (*probe)(void *context, const char *path_utf8,
                             wn_media_info *out);
    wn_media_status (*open)(void *context, const wn_media_open_desc *desc,
                            wn_media_session **out_session);
    wn_media_status (*streams)(void *context, wn_media_session *session,
                               wn_media_stream_info *out, uint32_t capacity,
                               uint32_t *out_count);
    wn_media_status (*read)(void *context, wn_media_session *session,
                            wn_media_packet *out);
    wn_media_status (*seek)(void *context, wn_media_session *session,
                            int64_t pts_us, uint32_t flags);
    wn_media_status (*decode)(void *context, wn_media_session *session,
                              const wn_media_packet *packet);
    wn_media_status (*receive_video)(void *context, wn_media_session *session,
                                     wn_video_frame *out);
    wn_media_status (*receive_audio)(void *context, wn_media_session *session,
                                     wn_audio_frame *out);
    wn_media_status (*flush)(void *context, wn_media_session *session);
    wn_media_status (*close)(void *context, wn_media_session *session);
    void (*destroy)(void *context);  /* libera el contexto del proveedor */
} wn_media_provider_ops;
```

Reglas de la vtable:

- `open` devuelve `WN_MEDIA_UNSUPPORTED_*` si tras `probe` el contenedor o el
  códec no son suyos; la cadena prueba el siguiente proveedor.
- `read` devuelve `WN_MEDIA_AGAIN` cuando no hay paquete inmediato; `EOF` al
  final; `CANCELLED` si `close`/`flush` está en curso.
- `decode` **no** bloquea más de 100 ms. Si el decodificador tiene su propio
  hilo, `receive_*` devuelve `AGAIN` mientras no haya frame.
- `seek` debe aceptar cualquier `pts_us` y colocar el siguiente `read` en el
  keyframe anterior o igual; el runtime descarta los frames con
  `pts < target`.
- `flush` vacía paquetes y frames pendientes; tras él, el runtime descarta
  todo frame con `serial` anterior (ver §3.6).
- `close` libera la sesión del proveedor; el runtime sigue siendo dueño del
  handle `wn_media_session *` que devolvió `open` solo hasta `close`.
- Ninguna función puede dejar escapar una excepción de C++ ni usar `std::`
  en la firma. Un proveedor C++ está obligado a envolver todo en `catch(...)`
  y devolver `WN_MEDIA_INTERNAL`.
- El proveedor **no** llama callbacks del motor. Todo es *pull*.

### 3.3 Sinks (interno) — `src/runtime/wn_media.h`

Los sinks no están en la cabecera pública: el host no los implementa y la ABI
pública no expone tipos de GPU.

```c
typedef struct wn_media_upload_stats {
    uint32_t struct_size;
    uint32_t uploads;         /* frames subidos desde el arranque */
    uint32_t imports;         /* texturas nativas importadas */
    uint32_t dropped;         /* frames descartados por el scheduler */
    double   last_upload_ms;
} wn_media_upload_stats;

typedef struct wn_video_sink_ops {
    uint32_t struct_size;
    uint32_t abi_version;              /* WN_MEDIA_SINK_ABI 1 */
    const char *name;
    uint32_t (*formats)(void *context);        /* máscara wn_pixel_format */
    uint32_t (*native_kind)(void *context);    /* WN_NATIVE_*; 0 = solo CPU */
    int (*device)(void *context, void **out_device); /* device opaco o NULL */
    /* Ruta software: sube planos NV12/P010/RGBA a una textura del renderer. */
    wn_media_status (*upload)(void *context, const wn_video_frame *frame,
                              uint64_t *out_texture);
    /* Ruta hardware: importa una textura nativa ya creada por el decodificador. */
    wn_media_status (*import_native)(void *context, void *native_texture,
                                     uint32_t slice, const wn_video_frame *desc,
                                     uint64_t *out_texture);
    void (*release_texture)(void *context, uint64_t texture);
    void (*stats)(void *context, wn_media_upload_stats *out);
} wn_video_sink_ops;

typedef struct wn_audio_sink_ops {
    uint32_t struct_size;
    uint32_t abi_version;
    const char *name;
    int (*open)(void *context, int32_t sample_rate, int32_t channels,
                uint32_t sample_format, uint32_t channel_mask);
    int (*write)(void *context, const wn_audio_frame *frame); /* puede bloquear */
    int (*pause)(void *context, int paused);
    int (*flush)(void *context);
    int (*set_gain)(void *context, float gain);   /* 0..1 */
    /* Posición audible en µs del timeline del stream, o -1 si no hay reloj. */
    int64_t (*clock_us)(void *context);
    int64_t (*latency_us)(void *context);
    int (*state)(void *context);                  /* WN_AUDIO_SINK_* */
    void (*close)(void *context);
} wn_audio_sink_ops;

#define WN_AUDIO_SINK_OK        0
#define WN_AUDIO_SINK_UNDERRUN  1
#define WN_AUDIO_SINK_DEVICE_LOST 2
#define WN_AUDIO_SINK_ERROR     3
```

`texture` es un `uint64_t` opaco, monótono, propiedad del renderer. `0` es
inválido. Vale hasta `release_texture` o hasta destruir el renderer. El motor
nunca lo interpreta: solo lo copia al `wn_video_batch` (§4.2).

### 3.4 Registro y descubrimiento

```c
/* src/runtime/wn_media.h */
#define WN_MEDIA_PRIORITY_USER    1000   /* registro explícito del host */
#define WN_MEDIA_PRIORITY_PLUGIN   500   /* DLL cargada por allowlist */
#define WN_MEDIA_PRIORITY_COMPILED 100   /* módulo compilado en la build */
#define WN_MEDIA_PRIORITY_NULL       0   /* terminador; nunca acierta */

int  wn_media_registry_add(wn_media_registry *r,
                           const wn_media_provider_ops *ops, void *context,
                           int32_t priority);
int  wn_media_registry_load(wn_media_registry *r, const char *dll_path);
void wn_media_registry_query(const wn_media_registry *r, wn_media_caps *out);
```

Cadena determinista:

1. Orden descendente de `priority`; empate → orden de registro.
2. `media_null` se añade siempre al final con `WN_MEDIA_PRIORITY_NULL`, no es
   removible y no puede duplicarse.
3. Selección por sesión: se recorre la cadena y se elige el primer proveedor
   cuyo `caps` incluya contenedor y códec **y** cuyo `probe` sobre el archivo
   concreto devuelva `WN_MEDIA_OK`. Si ninguno acierta, gana `media_null` y su
   error tipado.
4. La selección se hace **por archivo**, nunca por nodo ni por documento. Dos
   `<video>` con el mismo archivo pueden acabar en proveedores distintos si el
   primero falló y el segundo no.

**Plugins dinámicos.** Un `.dll` solo se carga si:

- el host lo pide explícitamente (`wn_app_load_media_provider`, §3.9), o
- aparece en la allowlist de configuración del proceso
  (`WN_MEDIA_PLUGINS`, rutas separadas por `;`), o
- está en `%LOCALAPPDATA%\webnative\media\` con el prefijo `wn_media_`.

Nunca se carga un plugin a partir de un archivo multimedia, de `src`, de un
`.wnui` ni de una ruta que venga del documento. Un vídeo no puede provocar la
carga de código.

Símbolo único exportado:

```c
/* exportado por el plugin */
int wn_media_provider_query(uint32_t abi_version,
                            const wn_media_provider_ops **out_ops,
                            void **out_context);
```

Handshake, en este orden y con error legible en `wn_last_error()`:

1. `abi_version != WN_MEDIA_ABI_VERSION` → rechazo.
2. `ops->struct_size < offsetof(...receive_audio) + sizeof(void*)` → rechazo
   (faltan operaciones obligatorias).
3. `ops->abi_version != WN_MEDIA_ABI_VERSION` → rechazo.
4. `name` vacío o `caps`/`open`/`close`/`destroy` nulos → rechazo.
5. Se copia la vtable y el contexto; el motor nunca libera memoria del plugin
   y el plugin nunca libera memoria del motor.

### 3.5 Sesión: ciclo de vida y máquina de estados

```c
typedef enum wn_media_state {
    WN_MEDIA_STATE_IDLE = 0,       /* sin sesión; se pinta el póster */
    WN_MEDIA_STATE_OPENING = 1,
    WN_MEDIA_STATE_PAUSED = 2,     /* lista, posición fija */
    WN_MEDIA_STATE_PLAYING = 3,
    WN_MEDIA_STATE_BUFFERING = 4,  /* faltan datos; último frame congelado */
    WN_MEDIA_STATE_SEEKING = 5,
    WN_MEDIA_STATE_ENDED = 6,
    WN_MEDIA_STATE_ERROR = 7       /* terminal hasta open/set_source */
} wn_media_state;
```

`OPENED` se alcanza desde `OPENING` y desemboca en `PAUSED` (posición 0, sin
frame presentado salvo `preload=auto`). No hay estado `OPEN` separado: "abierto
y en pausa" es el mismo estado y evita transiciones ambiguas.

| Desde | Disparo | A | Efecto |
|---|---|---|---|
| `IDLE` | carga con `preload>=metadata` o `play()` | `OPENING` | crea sesión en el hilo de media |
| `OPENING` | `OPENED` | `PAUSED` | publica `duration_us`, streams, tamaño intrínseco |
| `OPENING` | error | `ERROR` | evento `ERROR`; se pinta póster |
| `PAUSED` | `play()` | `PLAYING` | arranca/ancla el reloj, `audio->pause(0)` |
| `PLAYING` | `pause()` | `PAUSED` | congela el reloj, `audio->pause(1)` |
| `PLAYING` | cola de vídeo vacía y `!eof` | `BUFFERING` | último frame congelado; reloj de audio sigue |
| `BUFFERING` | `frames_ready >= 2` o `eof` | `PLAYING` | el reloj nunca salta hacia delante |
| `*` | `seek(t)` | `SEEKING` | `flush`, `seek`, limpia colas, `serial++` |
| `SEEKING` | primer frame con `pts >= t` | `PAUSED`/`PLAYING` | re-ancla el reloj en el frame |
| `PLAYING`/`BUFFERING` | `eof` y cola vacía | `ENDED` | evento `ENDED`; si `loop`, vuelve a 0 y `PLAYING` |
| `*` | error del proveedor/sink | `ERROR` | evento `ERROR`; sin reintento automático |
| `ERROR` | `open()` / `set_source()` | `OPENING` | nueva sesión; se conserva el póster |

Invariantes:

- Toda transición ocurre en el **hilo de UI** (dentro de `tick`), salvo el
  paso interno `PLAYING→BUFFERING` del hilo de media, que solo publica un flag
  atómico; la transición visible la aplica el hilo de UI.
- `ERROR` es terminal: no hay reintento automático silencioso. El host puede
  llamar `open()` otra vez.
- `ENDED` no libera la sesión: el último frame y la duración siguen legibles
  hasta `close()` o `set_source()`.
- `close()` desde cualquier estado destruye la sesión y vuelve a `IDLE`.

### 3.6 Hilos, colas y propiedad

| Recurso | Dueño | Notas |
|---|---|---|
| `wn_media_registry` | `wn_view` | se crea con la vista, se destruye al final |
| mapa nodo→sesión | hilo de UI | sin locks; una entrada por nodo `video` vivo |
| estado de la sesión (fuente de verdad) | hilo de UI | única escritura; el hilo de media publica `eof`, frames y eventos bajo el mutex de la sesión |
| hilo de media (1 por sesión) | runtime | llama **todas** las ops del proveedor, serializadas |
| `video_ready` (ring de 6 frames) | media → UI | SPSC; el UI consume, el media produce |
| `audio_ready` (ring 200 ms) | media → sink | SPSC dentro del sink; el hilo de render lo drena (§5.1) |
| `events` (ring de 16 en el core, 64 en el worker) | media → UI | MPSC bajo el mutex de la sesión |
| textura del frame actual | renderer | el sink la posee; el motor solo guarda el id |

Reglas:

1. El hilo de UI **nunca** espera al proveedor: no llama `probe`, `read`,
   `decode` ni `receive_*`. Sí hace, una vez por nodo y frame, el
   `upload`/`import_native` acotado del frame ya decodificado, porque el
   renderer es single-thread y su device/context no se comparte.
2. Todas las ops de proveedor se llaman desde el hilo de media, una cada vez.
   Un proveedor con hilos internos (Media Foundation) sigue obligado a
   aceptar llamadas solo desde ese hilo.
3. La única sincronización del módulo es el mutex corto por sesión que protege
   los anillos de vídeo y eventos (E5a) y el ring SPSC del sink de audio
   (E5b). El core y `wn_view_render` siguen sin locks.
4. `close()` señala cancelación (`CANCELLED` en `read`/`decode`), espera al
   hilo de media como máximo 500 ms y, si no termina, lo desasocia y filtra
   (`wn_media_thread_leaks++` en stats) antes que colgar la UI. Un proveedor
   que bloquee más de 100 ms por op incumple el contrato y se marca como
   defectuoso.
5. `release()` de una *lease* puede llegar desde el hilo de render (el sink
   terminó de subir el frame) o desde el hilo de media (frame descartado).
   Debe ser thread-safe.
6. **E5a:** el build de producto abre un hilo de media por sesión
   (`WN_MEDIA_THREADS=1`); el bucle de UI solo drena eventos, mantiene el reloj y
   sube como máximo un frame por nodo y render. Los tests directos de las suites
   compilan con la macro sin definir (inline, determinista, sin locks) y el test
   de worker activa el modo con `wn_core_set_media_threads`. Los presupuestos de
   esta tabla son los mismos en ambos modos.
7. `serial` es un contador por sesión que sube en `seek()` y `flush()`. El
   runtime lo guarda en su entrada de cola (no en `wn_video_frame`, que es del
   proveedor) y descarta cualquier frame que llegue con un `serial` anterior.

Presupuestos de cola:

| Cola | Capacidad | Política al llenarse |
|---|---|---|
| paquetes | 32 | el hilo de media para de leer (backpressure del demuxer) |
| vídeo decodificado | 6 frames (tope duro 64 MB) | se descarta el **más viejo** (`dropped++`) |
| audio | 200 ms (E5b, dentro del sink) | el hilo de media espera (nunca se descarta audio ya decodificado) |
| eventos | 16 en el core / 64 en el worker | se descarta el más viejo |

Implementación E5a/E5a1: los anillos son estructuras acotadas protegidas por un
mutex corto por sesión; el hilo de media **nunca** llama al proveedor con el
mutex tomado, y el hilo de UI solo lo toma para copiar/retirar un frame o drenar
eventos. El worker mantiene **como máximo un paquete en curso** (`read` →
`decode` → `receive`) y aplica *backpressure* dejando de leer cuando el anillo de
vídeo está lleno o el paquete va más de **500 ms** por delante del reloj. La
capacidad efectiva baja de 6 a 2 cuando un frame pesa más de 32 MB
(`quantize` por `WN_MEDIA_QUEUE_BYTE_BUDGET`, 64 MB por nodo), así que 4K no
multiplica la memoria por seis. La cola de 32 del contrato es el techo cuando
exista un hilo de demux separado (E6). `wn_media_thread_leaks` cuenta los workers
desasociados tras agotar el presupuesto de `close`.

**SEEKING es pegajoso (E5a1):** el estado no sale de `SEEKING` cuando el frame
llega a la cola, sino cuando `wn_core_media_present` lo sube al sink. Así el
reloj no arranca antes de que el usuario vea la imagen y `seek_ms` mide lo que
realmente espera. `wn_core_media_metrics` (interno, sin ABI) publica
`seek_ms_last/worst`, `seek_count`, `decode_ms_last/worst`, `upload_ms_last/worst`,
`queue_depth/capacity`, `decoded`, `presented`, `dropped`, `buffering_count` y
`hardware_decode`. `WN_MEDIA_LOG=1` imprime la misma línea cada 120 frames.

### 3.7 Reloj A/V, buffering y frame drop

Hay dos fuentes de reloj y una sola regla de selección:

```c
/* hilo de UI, una vez por frame */
int64_t wn_media_clock_us(const wn_media_session *s, int64_t now_us)
{
    if (s->audio_master && s->audio_clock_ok)
        return s->audio->clock_us(s->audio_ctx);   /* posición audible */
    /* reloj virtual: solo avanza mientras PLAYING */
    return s->anchor_position_us +
           (s->state == WN_MEDIA_STATE_PLAYING
                ? (now_us - s->anchor_wall_us) * s->rate
                : 0);
}
```

- **Maestro = audio** cuando hay stream de audio, no está `muted` y el sink
  está abierto y sin underrun.
- **Maestro = reloj virtual** en el resto de casos (solo vídeo, `muted`,
  dispositivo perdido, `audio_off`).
- El reloj virtual se ancla en `play()` (`anchor_wall_us = now`,
  `anchor_position_us = position`), se congela en `pause()` y se re-ancla en
  `seek()` y al cambiar de maestro.
- Un underrun de audio **no** adelanta el reloj: la sesión pasa a `BUFFERING` y
  el reloj devuelve la última posición audible. Nunca hay salto hacia delante.

Selección de frame de vídeo:

```
objetivo = clock_us + render_lead_us
render_lead_us = clamp(vsync_interval_us, 0, 2 * frame_interval_us)
frame elegido = el de mayor pts_us con pts_us <= objetivo
```

- `vsync_interval_us` lo publica el renderer (16 667 µs si no hay dato): es el
  adelanto necesario para que el frame esté listo en el siguiente present.

- Si `pts_us < clock_us - 2 * frame_interval_us` → **tarde**: se libera sin
  presentar (`dropped++`), no se reordena la cola.
- Si el frame elegido ya está presentado (`same texture_id`) no se re-sube.
- `frame_interval_us` sale del delta de `pts` de los dos últimos frames (sirve
  para VFR); con un solo frame se usa `duration_us`; sin datos, 16 667 µs.
- `muted` y solo-audio no agendan vídeo.

`BUFFERING` se declara cuando `video_ready == 0 && !eof && state == PLAYING`;
se sale con `video_ready >= 2` o `eof`. El último frame presentado se queda en
pantalla: no se pinta negro.

El motor pide frames al host mientras haya alguna sesión en
`PLAYING`/`BUFFERING`/`SEEKING`:

- `wn_view_needs_render()` devuelve 1 (incluye `wn_core_media_active`).
- `wn_app` registra `host_config.wants_frame`; el host, cuando lo pide,
  espera con `MsgWaitForMultipleObjects(..., 16, QS_ALLINPUT)` en vez de
  bloquear en `WaitMessage()`, y vuelve a dormir cuando no hay nada que
  pintar. Un vídeo reproduciéndose se pinta a la tasa de pantalla sin que el
  host pida nada.
El build de producto compila con `WN_MEDIA_THREADS=1` (la CLI lo fija al
configurar): el worker decodifica fuera del hilo de UI y el presentador solo
elige el frame debido, así que una lectura de Media Foundation no bloquea el
bucle. El modo inline queda para tests y hosts embedded. Con el worker, un
vídeo 1080p a 24 fps se presenta a 24 fps con 0 descartes; en inline la misma
lectura bloquea el hilo ~80 ms y lo deja en ~12 fps descartando la mitad.

- `wn_app_set_tick_ms` y `max_frames` quedan como overrides explícitos
  (animaciones propias del host, tests deterministas), no como requisito para
  ver el vídeo. Un host embedded usa su propio loop y llama `wn_view_render`
  a su ritmo; si llega antes de tiempo, el render es barato.

### 3.8 Eventos al host

```c
typedef enum wn_media_event_type {
    WN_MEDIA_EVENT_OPENED = 0,        /* duración, streams, tamaño intrínseco */
    WN_MEDIA_EVENT_FIRST_FRAME = 1,   /* ya se puede dejar de pintar el póster */
    WN_MEDIA_EVENT_STATE = 2,         /* cambió wn_media_state */
    WN_MEDIA_EVENT_PROGRESS = 3,      /* ~4 Hz mientras PLAYING; para el scrubber */
    WN_MEDIA_EVENT_ENDED = 4,
    WN_MEDIA_EVENT_ERROR = 5,
    WN_MEDIA_EVENT_AUDIO_DEVICE_LOST = 6,
    WN_MEDIA_EVENT_AUDIO_DEVICE_RESTORED = 7
} wn_media_event_type;

typedef struct wn_media_event {
    uint32_t struct_size;
    uint32_t type;             /* wn_media_event_type */
    wn_node_id node;           /* nodo <video> que lo origina */
    int32_t  state;            /* wn_media_state tras el evento */
    int32_t  error;            /* wn_media_status; 0 si no aplica */
    int64_t  position_us;
    int64_t  duration_us;
    const char *detail;        /* UTF-8, solo durante el callback */
} wn_media_event;

typedef void (*wn_media_event_cb)(void *userdata, const wn_media_event *event);
```

- Se entregan en el **hilo de UI**, desde `wn_view_render`/`wn_view_tick`
  (nunca desde el hilo de media), en el orden en que se produjeron.
- `detail` es propiedad del motor y solo vive durante el callback; el host que
  lo guarde debe copiarlo.
- No se reutiliza `wn_event`: sus campos ya están sobrecargados tres veces
  (`target_id`, `key`, `x/y/width/height`) y media necesita `pts`, `duration`,
  `state` y `error` sin ambigüedad.
- `PROGRESS` se emite como máximo cada 250 ms; el host puede ignorarlo y leer
  `wn_node_media_get_state` por frame.

### 3.9 ABI pública (v8, aditiva)

En `include/webnative.h`, sin tocar ningún struct existente:

```c
/* Registro de proveedores (por app/vista, no global). */
WN_API wn_status wn_app_register_media_provider(wn_app *app,
        const wn_media_provider_ops *ops, void *context, int32_t priority);
WN_API wn_status wn_app_load_media_provider(wn_app *app, const char *dll_path);
WN_API wn_status wn_view_register_media_provider(wn_view *view,
        const wn_media_provider_ops *ops, void *context, int32_t priority);
WN_API wn_status wn_view_load_media_provider(wn_view *view, const char *dll_path);

/* Eventos de media (hilo de UI). */
WN_API wn_status wn_app_on_media_event(wn_app *app, wn_media_event_cb cb,
                                       void *userdata);
WN_API wn_status wn_view_on_media_event(wn_view *view, wn_media_event_cb cb,
                                        void *userdata);

/* Control por nodo. `node` debe ser kind==video; si no, WN_ERR_UNSUPPORTED. */
WN_API wn_status wn_node_media_open(wn_app *app, wn_node_id node);
WN_API wn_status wn_node_media_play(wn_app *app, wn_node_id node);
WN_API wn_status wn_node_media_pause(wn_app *app, wn_node_id node);
WN_API wn_status wn_node_media_seek(wn_app *app, wn_node_id node,
                                    int64_t position_us);
WN_API wn_status wn_node_media_set_volume(wn_app *app, wn_node_id node,
                                          float gain);      /* 0..1 */
WN_API wn_status wn_node_media_set_muted(wn_app *app, wn_node_id node, int muted);
WN_API wn_status wn_node_media_set_loop(wn_app *app, wn_node_id node, int loop);
WN_API wn_status wn_node_media_set_source(wn_app *app, wn_node_id node,
                                          const char *path_utf8);
WN_API wn_status wn_node_media_select_subtitle(wn_app *app, wn_node_id node,
                                               int32_t stream_index); /* -1 off */
WN_API wn_status wn_node_media_set_subtitle_delay(wn_app *app, wn_node_id node,
                                                  int32_t delay_ms);

/* Lecturas. Devuelven un struct copiado; sin buffers del motor. */
typedef struct wn_media_state_info {
    uint32_t struct_size;
    int32_t  state;          /* wn_media_state */
    int32_t  error;          /* wn_media_status */
    int64_t  position_us;
    int64_t  duration_us;
    uint32_t stream_flags;   /* WN_MEDIA_INFO_* del archivo abierto */
    float    volume;
    int32_t  muted, loop;
} wn_media_state_info;

WN_API wn_status wn_node_media_get_state(wn_app *app, wn_node_id node,
                                         wn_media_state_info *out);
```

Semántica:

- `open` es **asíncrono**: devuelve `WN_OK` si la petición se aceptó y el
  resultado llega como `OPENED` o `ERROR`. En el modo inline de tests la
  transición ocurre dentro de la misma llamada; con el worker (E5a) ocurre en un
  `tick` posterior. El retorno sigue siendo "petición aceptada": un `media_null`
  devuelve `WN_OK` y encola `ERROR`. Un nodo sin `src` es la excepción explícita:
  devuelve `WN_ERR_STATE` y encola el `ERROR` tipado.
- `open` fuerza la apertura aunque `preload = none`; es el "cargar ahora" del
  host.
- `play` sobre `IDLE` abre primero (equivale a `open` + `play`).
- `seek` está permitido en cualquier estado salvo `ERROR`; en `IDLE` solo fija
  la posición de arranque.
- `set_source` destruye la sesión, vuelve a `IDLE`, sustituye la ruta y
  re-aplica `preload`. Marca layout dirty (el tamaño intrínseco cambia).
- `set_volume`/`set_muted`/`set_loop` son estado de runtime: **no** modifican
  el blob.
- `get_state` nunca bloquea y es válido en cualquier estado.
- No hay `wn_node_media_close` en la ABI v8: el cierre interno ocurre al
  destruir el nodo, reemplazar el documento o `set_source`. Un host que quiera
  "stop" hace `pause` + `seek(0)`.
- `wn_node_set_image` sobre un nodo `video` devuelve `WN_ERR_UNSUPPORTED`;
  `wn_node_media_*` sobre un nodo que no es `video`, ídem.
- `wn_node_clone` copia la sección `media` (intención), **no** la sesión: el
  clon arranca en `IDLE` y no reproduce audio hasta que el host lo pida.

### 3.10 Errores y fallback

| `wn_media_status` | `wn_status` expuesto | UX |
|---|---|---|
| `WN_MEDIA_OK` | `WN_OK` | — |
| `WN_MEDIA_AGAIN` | `WN_OK` | se reintenta; invisible |
| `WN_MEDIA_EOF` | `WN_OK` | estado `ENDED` |
| `WN_MEDIA_UNSUPPORTED_CONTAINER` | `WN_ERR_UNSUPPORTED` | póster + evento con `detail` |
| `WN_MEDIA_UNSUPPORTED_CODEC` | `WN_ERR_UNSUPPORTED` | póster + evento |
| `WN_MEDIA_IO` | `WN_ERR_IO` | póster + evento |
| `WN_MEDIA_CORRUPT` | `WN_ERR_PARSE` | póster + evento; se conserva lo decodificado |
| `WN_MEDIA_OOM` | `WN_ERR_OUT_OF_MEMORY` | póster + evento |
| `WN_MEDIA_CANCELLED` | — | sin evento (lo pidió el motor) |
| `WN_MEDIA_GPU` | `WN_ERR_GPU` | un reintento en software; si falla, evento |
| `WN_MEDIA_INTERNAL` | `WN_ERR_INTERNAL` | póster + evento |

Fallback:

1. Si la ruta hardware falla (`GPU` o `import_native` distinto de `OK`), la
   sesión se reabre **una vez** con `native_kind = 0` y `allowed_formats` CPU.
2. Si el proveedor elegido falla en `open`, se prueba el siguiente de la
   cadena **solo** para `UNSUPPORTED_*`; para `IO`/`CORRUPT` no se insiste
   (mismo archivo, mismo fallo).
3. `media_null` produce `UNSUPPORTED_CONTAINER` con
   `detail = "no media provider claims <path>"`.
4. La UI de error **no** la inventa el core: pinta póster si existe, si no el
   fondo del nodo, y emite el evento. El host decide el texto/icono. Esto evita
   que el motor tenga copy ni i18n.

---

## 4. Renderizado

### 4.1 Layout y `object-fit` en el core

`<video>` se layouta como un elemento reemplazado. La caja y el
`object-fit` se resuelven en `core/paint.c` con la misma matemática que
`push_image_quad` (rect + `padding`, UVs de `cover`/`contain`), generalizada a
un `push_replaced_quad(kind, resource, ...)`. El renderer **no** decide layout,
recorte ni `object-fit`: recibe un quad con UVs ya resueltos.

Tamaño intrínseco: el core mantiene un par por nodo
(`intrinsic_w`, `intrinsic_h`) con esta prioridad:

1. `display_width/display_height` del frame decodificado (rotación y PAR ya
   aplicados);
2. tamaño del póster decodificado (WIC, misma caché que `img`);
3. `300 × 150`.

Cuando llega `OPENED` o el primer frame con un tamaño distinto, el core marca
layout dirty (una sola vez por valor). El ABI existente
`wn_node_set_image_size` sigue siendo solo para `img`; el vídeo no lo necesita
porque el dato viene del proveedor.

### 4.2 Display list: `wn_video_batch`

Se añade un array propio, sin reinterpretar `wn_image_batch` (que sigue keyed
por ruta):

```c
/* wn_core.h */
typedef struct {
    int first, count;                 /* rango en image_vertices */
    float clip_x, clip_y, clip_w, clip_h;
    uint64_t texture;                 /* id del sink; 0 = nada que pintar */
    uint32_t format;                  /* wn_pixel_format */
    uint32_t color;                   /* WN_MEDIA_COLOR(...) */
    uint32_t flags;                   /* WN_VIDEO_BATCH_* */
} wn_video_batch;

/* La rotación ya está resuelta en los UV del core; el flag OVERLAY solo marca
 * que el batch se compone encima del frame de vídeo (subtítulo bitmap). */
#define WN_VIDEO_BATCH_OVERLAY 0x01u

typedef struct {
    /* ... campos actuales ... */
    const wn_video_batch *video_batches;
    int video_batch_count;
} wn_display_list;
```

- La geometría reutiliza `wn_image_vertex` (pos + uv + alpha): es el mismo
  quad texturizado y `opacity < 1` sigue funcionando por vértice.
- El batch lleva `format` y `color` porque el shader debe convertir YUV→RGB in
  situ; el renderer no adivina el espacio de color.
- `texture == 0` (sin frame todavía) emite **cero** batches: se pinta solo el
  fondo/póster. Nunca se dibuja una textura sin inicializar.
- Los batches de vídeo entran en el replay por item, con el mismo clip y orden
  de stacking que el resto; un `<video>` dentro de un grupo `opacity < 1` se
  compone como cualquier hoja.

### 4.3 Ruta software (fase B, la primera)

1. El proveedor decodifica a `NV12` (o `P010`/`RGBA8`) en memoria del sistema.
2. El hilo de UI elige el frame y llama `sink->upload(frame, &texture)`.
3. El renderer D3D11 mantiene por proceso un ring de **4 slots** por
   (tamaño, formato):
   - `B8G8R8X8_UNORM` para BGRA8 software (el alfa indefinido de MF no vuelve
     transparente el vídeo) y `R8G8B8A8_UNORM` para RGBA8;
   - **NV12 = dos texturas por slot**, `R8_UNORM` (Y) + `R8G8_UNORM` (UV);
   - **P010 = dos texturas por slot**, `R16_UNORM` (Y) + `R16G16_UNORM` (UV).
   Se suben ambos planos con `UpdateSubresource` desde el buffer pooled del
   proveedor. El id es único por subida y `release_texture` **devuelve el slot a
   la lista libre**: no se crea ni se destruye una textura por frame. NV12/P010
   consumen 8 texturas (4 Y + 4 UV) y reutilizan las mismas durante toda la
   sesión. El coste medido de un 1080p NV12 software es ~1.4 ms típico (peor
   ~2.8 ms) frente a ~5–7 ms del BGRA de E5a1; a 720p baja a ~0.8 ms típico. El
   BGRA/RGBA sigue existiendo como fallback y para `media_test`.
4. El shader de vídeo recibe `format`, `color` (matriz + rango) y
   `rotation_deg` en el batch. Para YUV muestrea Y y UV con dos SRV, aplica la
   matriz BT.601/BT.709/BT.2020 y el rango limitado/completo, y escribe RGB
   opaco multiplicado por la opacidad del vértice. Para RGBA/BGRA solo muestrea
   y aplica la rotación. La rotación y el recorte visible/textura se resuelven
   en el shader sobre las UV de display, así que `object-fit` y el clipping
   siguen siendo geometría del core.
5. El ring se indexa por tamaño/formato; un cambio de resolución o de formato lo
   recrea una vez (coste de arranque). Hoy hay **un** ring por renderer; dos
   vídeos simultáneos de tamaños distintos se recrearían entre sí. Ese caso
   queda fuera de E5c.

### 4.3.1 E5a1 medidas (Windows, Intel HD Graphics, D3D11 offscreen)

Banco reproducible: `tools/wn_cli/suites.py` → suite `media` →
`media_bench.exe`, fixtures reales `bench-1080p.mp4` (10 s, 1920×1080, 30 fps,
H.264) y `bench-720p.mp4`, ventana de 3 s a 60 Hz.

| Métrica | Antes (E5a) 1080p | Después (E5a1) 1080p | Antes 720p | Después 720p |
|---|---:|---:|---:|---:|
| FPS presentados | 20.8 | **26.2–28.9** | 28.8 | **29.9–30.2** |
| Subida peor (ms) | 19.5 | **7.8–11.9** (típica 5–6) | 20.9 | **3.6–4.8** (típica 2.0) |
| Frame de UI peor (ms) | 105.0 | **8.0–12.0** | 44.9 | **3.8–7.7** |
| Seek 0→5 s (ms) | 5903 | **5159–6123** | 2649 | **2274–2365** |
| Seek 5→2 s (ms) | 2379 | **2129–2512** | 1052 | **916–952** |
| Forward 2→2.5 s (ms) | n/a (rebobinaba) | **456–540** | n/a | **213–234** |
| Forward 2.5→5 s (ms) | n/a (rebobinaba) | **2651–2887** | n/a | **1166–1245** |
| Ring de texturas | 1 textura/frame | 4 fijas (92 subidas, 0 creación extra) | 1/frame | 4 fijas |
| Buffers decodificados | malloc/free por frame | 6 buffers pooled (alloc=6, reuse=134) | — | igual |

Límites reales de estas fixtures y de este hardware:

- **1080p30 no se sostiene al 100 %**: MF tarda ~33–37 ms por `ReadSample`
  (decode + conversión RGB32) y el objetivo son 33.3 ms. Se queda en ~28 fps;
  con decodificación por hardware solicitada (DXVA) frente a software la
  diferencia medida es pequeña (~28 vs ~25 fps) porque el cuello es la
  conversión/descarga a CPU, no el decode. El estado pasa a `BUFFERING` en vez
  de presentar frames irregulares. El arreglo de fondo es la ruta nativa
  D3D11VA/NV12 de E5c, que elimina la copia a CPU.
- **Seek largo < 1.5 s no es alcanzable con estas fixtures**: solo tienen
  keyframes en 0 y ~8.33 s. Un seek a 5 s obliga a decodificar ~5.7 s de vídeo;
  el tiempo medido es GOP + throughput del decoder. Con un GOP de 2 s el mismo
  código baja a ~1.5–2 s. No se finge un frame anterior al target.
- **Forward seek (E5a1):** si el destino está por delante de la última muestra
  leída (≤30 s), el proveedor **no rebobina al keyframe**: sigue leyendo y el
  core descarta los frames < target. Medido: 2→2.5 s en **456 ms** (1080p) /
  **213 ms** (720p); 2.5→5 s en **2651 ms** / **1166 ms**. Sin la optimización,
  2.5→5 s re-decodificaría desde el keyframe 0 (~5.5 s). Para que sea correcto,
  `flush()` ya **no** llama `IMFSourceReader::Flush` (ese Flush descarta la
  ventana prefetch y deja la siguiente lectura al final de la ventana, medido
  ~6.1 s tras un seek a 0); solo suelta el sample en curso. Un seek backward o
  que cruce `last_read` sigue usando `SetCurrentPosition` (keyframe + decode).
- **Subida < 2 ms no se alcanza a 1080p BGRA en este iGPU** (~5–6 ms típicos,
  8.7 peor). El `memcpy` de 8.3 MB son ~1.2 ms; el resto es la copia del driver.
  A 720p sí baja de 2 ms típicos. E5c la elimina con `import_native`.
- El primer uso de cada uno de los 4 slots y la creación del ring son coste de
  arranque; `upload_ms_worst` solo cuenta a partir del quinto frame presentado y
  el banco descarta los primeros 8 renders de UI.
- Durante un **seek** el decoder corre a máxima velocidad y compite por CPU: la
  subida y el frame de UI pueden llegar a ~40–50 ms en ese tramo (medido, no
  oculto). En reproducción estable el peor frame de UI es ~8 ms a 1080p y ~4 ms
  a 720p. El banco publica ambos (`worst_ui_render_ms` y
  `worst_seek_render_ms`).

### 4.3.2 E5c medidas (Windows, Intel HD Graphics, D3D11 offscreen)

Fixture `bench-1080p.mp4` (1920x1080, 30 fps) y `bench-720p.mp4` (1280x720,
30 fps), ventana de 3 s a 60 Hz, D3D11 offscreen. La ruta hardware usa
D3D11VA + `ID3D11VideoProcessor`; la software fuerza
`WN_MEDIA_MF_SOFTWARE=1` y sube NV12 de dos planos.

| Métrica | 1080p HW | 720p HW | 1080p NV12 SW | 720p NV12 SW |
|---|---:|---:|---:|---:|
| FPS presentados | **29.9** | **29.9** | **29.9** | **29.9** |
| import típico / peor (ms) | 0.4–0.7 / 0.9 | 0.4 / 0.8 | — | — |
| upload típico / peor (ms) | — | — | **1.4 / 2.8** | **0.8 / 4.8** |
| CPU del proceso | **1.6–2.6 %** | 2.1–3.1 % | 61–76 % | 23 % |
| frame de UI peor (ms) | **1.5** | 1.1 | 3.1 | 5.0 |
| seek 0 → 5 s (ms) | 184 | 92 | 761 | 341 |
| seek 5 → 2 s (ms) | 28 | 24 | 406 | 162 |
| forward 2 → 2.5 s (ms) | 8 | 5 | 47 | 24 |
| forward 2.5 → 5 s (ms) | 30 | 30 | 434 | 154 |
| texturas del ring | 4 (BGRA VP) | 4 | 8 (4 Y + 4 UV) | 8 |

Lectura:

- La ruta hardware **no descarga ni convierte RGB32 en CPU**: `upload_ms` es 0,
  `native_imports` avanza y `sink_imports` coincide con los frames presentados.
  El coste de CPU del proceso baja a ~1.6 % a 1080p.
- La ruta software NV12 también alcanza 30 fps, pero el decode de MF y la copia
  de dos planos consumen CPU (61–76 % a 1080p). Es el fallback honesto, no el
  camino preferido.
- El seek mejora de forma drástica frente a E5a1 (1080p 0→5 s: 5.1–6.1 s →
  184 ms en hardware / 761 ms en software) porque el decoder ya no convierte
  cada frame a RGB32 antes de entregarlo.

### 4.4 Ruta hardware (fase C: D3D11VA)

```
provider -- device() --> decoder D3D11VA (MF_SOURCE_READER_D3D_MANAGER)
        +-- frame.native_texture = ID3D11Texture2D* (NV12/P010, slice)
                |
sink import_native -- VideoProcessorBlt --> BGRA ring texture
                |
                +-- texture_id --> wn_video_batch.texture
```

- El renderer crea el device con `D3D11_CREATE_DEVICE_VIDEO_SUPPORT` y expone
  `device()`/`native_kind = WN_NATIVE_D3D11` solo si
  `ID3D11VideoDevice`/`ID3D11VideoContext` están disponibles. El proveedor
  crea `IMFDXGIDeviceManager` sobre ese device y activa
  `MF_SOURCE_READER_D3D_MANAGER`; el decoder D3D11VA produce superficies
  NV12/P010 sin mapear.
- **D3D11 no tiene SRV planar para NV12/P010.** El sink envuelve el slice del
  decoder en un `ID3D11VideoProcessorInputView` y lo blitea con
  `VideoProcessorBlt` a un slot BGRA del ring del renderer. Es una conversión
  **en GPU, sin readback a CPU y sin asignar texturas por frame**, pero no es
  zero-copy literal: el video processor escribe una textura del renderer porque
  un pixel shader D3D11 no puede muestrear la superficie planar directamente.
  Se documenta así para no vender una propiedad que la API no ofrece.
- La superficie del decoder y su input view quedan referenciadas por el slot del
  ring hasta que el slot se reutiliza (4 frames), de modo que el trabajo GPU en
  cola no lee una superficie DPB reciclada.
- `sink_stats.imports` y `metrics.native_imports` cuentan los frames
  importados; `import_ms_last/worst` mide la llamada al sink. El fallback es la
  subida software de NV12/P010 (§4.3), nunca un frame vacío.
- Si el device no soporta vídeo, el sink declara `native_kind = 0`, MF abre en
  software y entrega NV12 de sistema. No hay ruta hardware fingida.
- **wgpu queda diferido a la fase D**: importar una textura D3D11 en wgpu exige
  `wgpu_texture_from_d3d11` (o memoria externa Vulkan) y una sincronización
  adicional. Si el renderer activo es wgpu, el sink declara `native_kind = 0`
  y se usa software; no se finge zero-copy.

### 4.5 YUV, HDR/10-bit y rotación

- Matriz, rango, primarios y transferencia salen del contenedor cuando existen.
  En MF se leen `MF_MT_YUV_MATRIX`, `MF_MT_VIDEO_NOMINAL_RANGE`,
  `MF_MT_VIDEO_PRIMARIES` y `MF_MT_TRANSFER_FUNCTION` del tipo nativo. Si
  faltan: BT.709 limited para HD y BT.601 limited para SD. Nota: los nombres de
  `MFNominalRange` están invertidos en la API; `0_255` es rango completo.
- El shader YUV soporta BT.601, BT.709 y BT.2020 no constante, con rango
  limitado o completo y profundidad de 8 (NV12) o 10 bits (P010). P010 se
  almacena como 10 bits alineados a la izquierda en 16; el shader escala la
  muestra `R16_UNORM` para recuperar el código de 10 bits y aplica los offsets
  exactos (`64/1023`, `512/1023`). La salida sigue siendo la swapchain 8-bit
  actual.
- **HDR real no entra en v1**: no hay tone mapping, no hay salida PQ, no hay
  swapchain `R10G10B10A2`. Los archivos HDR se ven planos y apagados; se
  documenta y se marca `WN_MEDIA_INFO_HDR`. Plan HDR en E8.
- Rotación: `MF_MT_VIDEO_ROTATION` (0/90/180/270) se publica en
  `rotation_deg`; los frames sintéticos también la ejercen. El shader aplica
  la rotación a las UV de display antes del recorte visible/textura, así que
  `object-fit` y el clipping siguen siendo geometría del core.
  `display_width/height` ya viene intercambiado para 90/270, así que layout y
  tamaño intrínseco son correctos desde el primer frame. Limitación medida: el
  source MP4 de Media Foundation de este Windows devuelve
  `MF_MT_VIDEO_ROTATION = 0` para un fixture generado con `rotate=90`; el
  código lee el atributo cuando existe y la rotación está cubierta por el test
  sintético 90/180/270.
- `P010` real: este Windows no tiene el decoder HEVC Main10 instalado
  (`MF_E_TOPO_CODEC_NOT_FOUND`), así que la evidencia 10-bit es sintética
  (barras P010 BT.709/601). La ruta MF solicita P010 cuando el perfil nativo es
  10-bit y el sink lo acepta; si el decoder no está, el proveedor devuelve un
  error tipado y la cadena termina en `media_null`.

### 4.6 Reglas de hilo del renderizado

1. `wn_view_render` no decodifica, no espera al proveedor y no llama más de un
   `upload`/`import_native` por nodo y frame.
2. `upload` puede tardar (copia de CPU a GPU) pero está acotado por resolución;
   se mide y se expone en `upload_stats.last_upload_ms`. Si supera 4 ms de
   forma sostenida, se baja la resolución de decode (política del proveedor),
   no se bloquea la UI.
3. Ningún puntero de backend cruza `include/webnative.h`. La única superficie
   con punteros nativos es `webnative_media.h` (`native_texture`,
   `native_device`), y son opacos por contrato: el motor no los desreferencia.
4. El renderer no guarda `wn_media_session *`; solo ids de textura. Cuando la
   sesión muere, el `wn_media_host` llama `release_texture` de todos sus ids.

### 4.7 Controles nativos (E8)

Un nodo `video` con `WN_MEDIA_FLAG_CONTROLS` pinta y enruta su propia barra.
El módulo es **interno** (`src/runtime/media/controls/` y `media_controls.h`): no añade
funciones públicas, no toca el blob y no guarda estado en el documento. La barra
lee posición, duración, volumen, mute y estado de la **sesión viva**; no tiene
reloj, progreso ni animación propios.

#### 4.7.1 Layout

La barra se calcula desde la **caja de contenido** del nodo (padding descontado),
no desde el frame escalado:

- Alto: `clamp(0.16 * alto_caja, 20 px, 40 px)`; si el alto de la caja es menor,
  la barra ocupa la caja. Ancho: todo el contenido.
- Si el contenido mide menos de **72 × 18 px**, no se pinta barra (el nodo
  conserva póster/placeholder y el host puede superponer la suya).
- Escala interna: padding, botones, pista y knob se derivan del alto de la barra;
  una caja de 160 × 90 produce una barra de 20 px con seek utilizable.
- Orden de izquierda a derecha: **play/pause**, **tiempo**, **seek**,
  **volumen**, **mute**. El seek es flexible. Si el ancho no alcanza, primero se
  omite el tiempo y después el volumen; el seek conserva un mínimo de 12 px o se
  deshabilita.
- Todos los rects quedan dentro de la barra, la barra dentro de la caja y el
  conjunto se recorta con el clip efectivo del ítem (viewport ∩ overflow de los
  ancestros). `object-fit` solo cambia los UV del frame: la barra se ancla a la
  caja del elemento, igual que en HTML, y nunca se sale del nodo.

#### 4.7.2 Pintado

- La geometría va a una **lista de batches overlay** propia, compartiendo el
  array de vértices sólidos. Los renderers la reproducen **después del frame de
  vídeo** y antes del texto normal, de modo que la barra queda encima de la
  imagen sin tapar el vídeo con la pasada sólida histórica.
- Los rects redondeados usan `wn_paint_box` (misma matemática que bordes y
  placeholders). El texto (`0:08 / 0:10`) usa el atlas y la vtable de texto del
  motor; no hay copy ni i18n en el core.
- La opacidad del ítem y los grupos `opacity < 1` se aplican igual que al resto
  del nodo. La barra respeta el clip y el `border-radius` del ítem.
- **Siempre visible**: no hay auto-hide, ni temporizadores, ni ticks extra. Si la
  sesión está pausada, la barra no se mueve; si está reproduciendo, el host ya
  pide frames por el reloj de la sesión.
- Paleta: fondo oscuro translúcido, iconos claros, pista translúcida y relleno
  claro. En **ERROR** el fondo y la pista pasan a tonos rojizos. En
  **IDLE/OPENING** (no listo) los iconos y pistas se atenúan. El foco de teclado
  añade una línea de acento en el borde superior de la barra.

#### 4.7.3 Mapa de estado

| Estado de sesión | Barra | Play/pause | Seek | Mute/volumen |
|---|---|---|---|---|
| `IDLE`, `OPENING` | visible, atenuada | deshabilitado | deshabilitado | deshabilitado |
| `PAUSED` | visible | habilitado (play) | habilitado | habilitado |
| `PLAYING` | visible | habilitado (pause) | habilitado | habilitado |
| `BUFFERING` | visible | habilitado (pause) | habilitado | habilitado |
| `SEEKING` | visible | deshabilitado | habilitado | habilitado |
| `ENDED` | visible | habilitado (replay) | habilitado | habilitado |
| `ERROR` | visible, paleta de error | deshabilitado | deshabilitado | deshabilitado |

- Sin duración conocida, el tiempo de duración es `--:--` y el seek queda
  deshabilitado (el resto de la barra sigue visible).
- `muted` dibuja el altavoz tachado y deja el relleno de volumen a cero; el
  `volume` real se conserva para el desmute.
- Un nodo **sin fuente** o un proveedor que falla acaba en `ERROR` o `IDLE`
  según el caso: en ambos se pinta la barra atenuada/roja si hay sitio. No se
  finge reproducción ni se oculta el estado.
- Formato de tiempo: `M:SS` y `H:MM:SS` a partir de una hora. El valor sale del
  reloj de la sesión; en pausa no cambia.

#### 4.7.4 Interacción y enrutado

- El hit test resuelve primero el nodo superior pintado bajo el puntero y, si es
  un `video` con controles, comprueba la barra **antes** del nodo DOM/vídeo. Un
  press sobre play/seek/mute/volumen devuelve el nodo de vídeo como target, no
  entra en la máquina press/select y **no** burbujea a un ancestro accionable.
- `pointer_down`: play/pause alterna; mute alterna; seek y volumen fijan el
  valor y arrancan un drag. `pointer_move`: el drag se mantiene aunque el
  puntero salga de la barra y el valor se **clampa** al rango. `pointer_up`:
  aplica el último valor y termina el drag. `pointer_leave`: cancela el drag.
- Seek: `t = clamp((x - seek.x) / seek.w, 0, 1)` y
  `wn_core_media_seek(t * duration)`; el core vuelve a clampar contra la
  duración. Volumen: `wn_core_media_set_volume(t)` (0..1). Mute:
  `wn_core_media_set_muted(!muted)`. No se escribe ningún campo del blob.
- Clicar fuera de la barra (incluido el frame) sigue el camino DOM normal y no
  mueve la posición. En `ERROR`/no listo la barra se traga el clic pero no
  ejecuta acciones.
- **Foco y teclado**: un press dentro del nodo (barra o frame) da el foco de
  media interno a ese vídeo; otro press interactivo lo libera. Con ese foco,
  **Space** alterna play/pause si la sesión está lista. Un input de texto
  enfocado gana siempre: Space inserta un espacio. No hay foco por Tab, ni
  flechas, ni atajos específicos de host en esta ola.
- El foco y el drag viven en el registro de media del nodo, así que cerrar,
  reemplazar el documento o eliminar el nodo los limpia con la sesión.

#### 4.7.5 Límites de esta ola

- Sin fullscreen, PiP, velocidad de reproducción, menú de subtítulos/audio ni
  selección de pista desde la barra.
- Sin auto-hide ni barra flotante al hover: siempre visible mientras el flag
  `controls` esté puesto y la caja tenga tamaño suficiente.
- Sin iconos vectoriales externos: play, pausa, altavoz y mute son geometría del
  motor; el tiempo es texto del atlas.
- La barra no es un nodo del DOM: no participa en `z-index`, selección de texto
  ni accesibilidad más allá del propio nodo `video`.
- Evidencia: `media_controls_test` + `verify_media_controls.py` (layout 960 y
  160 px, regiones, drag con clamp, teclado, estados y PNGs 1280×720 / 160×90).

---

## 5. Audio

> **Estado:** **E5b implementado** (2026-11-30). El árbol ya tiene sink WASAPI
> shared, resampler, reloj de audio, política de drift, eventos de dispositivo
> y el fallback silencioso. La ABI pública (v8, provider 1) y el blob no
> cambiaron; sólo se añadieron dos flags de apertura documentados en §5.5.
> Evidencia reproducible en §5.6 y en `docs/media-roadmap.md` §5.

### 5.1 Cadena

```
audio packet → decode (proveedor) → resample/remix (runtime)
             → write float32 (hilo de media) → ring 200 ms (sink)
             → render thread → WASAPI shared → dispositivo
```

Módulos (todos internos, sin ABI nueva):

| Unidad | Responsabilidad |
|---|---|
| `media/audio/audio_convert.c` | Resampler lineal y remezcla de canales, puro y determinista |
| `media/audio/audio_session.c` | Estado por sesión, apertura perezosa, reloj, eventos LOST/RESTORED, fallback |
| `media/audio/audio_wasapi.c` | Sink WASAPI shared event-driven, ring, render thread, `IMMNotificationClient` |
| `media/mf/audio.c` | Segundo stream del `SourceReader`, salida float32/PCM16, `receive_audio` |

- **Formato del dispositivo:** se consulta `GetMixFormat` al abrir y se acepta
  F32 o PCM16; el runtime convierte siempre a **float32 intercalado** a la
  frecuencia y canales del mix. En la máquina de referencia: 48 000 Hz, 2
  canales, F32, latencia 22 000 µs.
- **Resampler:** interpolación lineal entre las dos muestras fuente vecinas.
  La posición de salida `n` es `n * src_rate / dst_rate` en aritmética
  entera, así que un stream de 60 s no acumula error de redondeo; el estado
  (una muestra de historia) se conserva entre llamadas. Remezcla: mono se
  duplica, cualquier formato a mono promedia, 5.1 (FL FR FC LFE BL BR) se
  pliega a estéreo a −3 dB (LFE descartado), el resto copia canales comunes y
  repite el último para los extra. Coste medido: un frame AAC de 1024 muestras
  se convierte en microsegundos; no hay dependencia externa.
- **Sink:** WASAPI **shared** con `AUDCLNT_STREAMFLAGS_EVENTCALLBACK` y el
  periodo por defecto del motor (~10 ms). `write()` copia al ring de 200 ms
  y bloquea al hilo de media si está lleno (nunca al de UI). Un hilo de render
  espera el evento, copia al buffer del dispositivo, aplica la ganancia
  vigente y rellena con silencio si falta audio (contado como underrun).
- **Apertura:** el sink se crea y abre perezosamente con el **primer frame de
  audio**; si no hay stream, no hay backend, no hay dispositivo o falla el
  `open`, la sesión sigue reproduciendo vídeo en silencio (§5.4).
- **Hilos:** todas las llamadas COM (open/write/flush/close) viven en el hilo
  de media y en el hilo de render del sink. El hilo de UI sólo usa valores
  atómicos (`state`, gain, pausa, flush) y una copia cacheada del reloj; nunca
  llama a `GetPosition` ni libera interfaces. Esto es obligatorio porque el
  host puede inicializar su hilo como STA.
- **Cola:** 200 ms en el sink. El worker adelanta el audio como máximo 150 ms
  sobre el reloj (el vídeo conserva su lead de 500 ms) para que el mismo hilo
  no se quede bloqueado en un ring lleno y el vídeo no baje a ~10 fps.

### 5.2 El sink de audio es el reloj maestro

```
position_us = anchor_pts_us + (GetPosition() - anchor_pos) * 1e6 / GetFrequency()
```

- `anchor_pts_us` es el PTS del primer frame escrito tras abrir, `flush` o
  `seek`; `anchor_pos` es `GetPosition()` en ese instante.
- **No se asume que `GetPosition` esté en frames.** En la máquina de
  referencia `GetFrequency() = 384 000` (bytes por segundo para 48 kHz
  estéreo F32); dividir por el sample rate hacía que el reloj corriera cuatro
  veces rápido. Se usa siempre `GetFrequency()`.
- El hilo de render publica el reloj audible en un atómico; el hilo de UI lee
  esa copia (como máximo un periodo de ~10 ms de antigüedad) y nunca hace una
  llamada COM cruzada.
- La latencia (`GetStreamLatency`) **no** se suma: ya está dentro de
  `GetPosition`. Se publica en `wn_media_audio_info.latency_us` y en el
  detalle de `RESTORED`.
- **Maestro = audio** cuando hay stream, el sink está abierto, no está en
  pausa y su estado es `WN_AUDIO_SINK_OK`. En el resto (sin backend,
  dispositivo perdido, pausa, error) manda el reloj virtual de §3.7, sin
  salto: al perder el maestro se re-ancla en la última posición audible.
- **Underrun:** el render rellena con silencio y el reloj sigue avanzando con
  la posición real del dispositivo; no se congela el vídeo ni se salta hacia
  delante. Los underruns se cuentan en `wn_media_audio_info.underruns`.
- **Drift y drop:** con audio maestro, un frame de vídeo con `pts < clock −
  40 ms` se descarta (antes de presentar); si la cola está vacía, el último
  frame presentado se queda en pantalla (no se pinta negro) y el estado pasa a
  `BUFFERING` hasta tener dos frames. Si `|pts − audio_clock| > 40 ms` de
  forma sostenida durante 500 ms se cuenta un `resync` (diagnóstico). El audio
  nunca se toca. Sin audio, la ventana histórica de dos frames no cambia, así
  que las suites E4 conservan su contabilidad exacta.
- `seek`: `flush` del sink (Stop/Reset/Start en el render thread), se vacía el
  ring y el siguiente frame re-ancla el reloj con su PTS. Mientras el seek no
  ha asentado se descartan los frames de audio anteriores al destino (el
  proveedor puede seguir leyendo la posición vieja) y el resampler se
  reconstruye con el primer frame posterior al flush: el audio no se queda
  mudo ni vuelve a anclar el reloj en la posición anterior. Al asentar el seek
  el sink se rearma con `resume_playing`, para que reanudar no quede mudo.
  `pause`: se para el
  dispositivo y el reloj audible se congela; `play` lo reanuda.

### 5.3 Cambio de dispositivo

- Un `IMMNotificationClient` registrado por el sink marca `lost` ante
  `OnDefaultDeviceChanged(eRender)`, `OnDeviceStateChanged` no activo u
  `OnDeviceRemoved`; el bucle de render también convierte
  `AUDCLNT_E_DEVICE_INVALIDATED` en `DEVICE_LOST`.
- Secuencia en la sesión: el hilo de UI detecta el estado lost y emite
  `WN_MEDIA_EVENT_AUDIO_DEVICE_LOST`; el hilo de media cierra el sink e
  intenta `create + open` hasta **3 veces**. Si acierta emite
  `AUDIO_DEVICE_RESTORED` (con formato y latencia en `detail`), vacía el ring
  y re-ancla el reloj. Si falla, el vídeo sigue con reloj virtual y el audio
  queda `FAILED` para esa sesión; una nueva apertura del nodo lo reintenta.
- El estado inicial sin dispositivo **no es un error de sesión**: se emite un
  `AUDIO_DEVICE_LOST` con `detail = "no audio device (open failed); playing
  silently"` (el único canal host-visible sin ABI nueva) y el vídeo continúa.
  Sin stream de audio no se emite nada; el detalle de `OPENED` dice
  "; no audio".

### 5.4 `muted`, solo vídeo y solo audio

| Caso | Decode de audio | Sink | Reloj |
|---|---|---|---|
| audio normal | sí | abierto, ganancia = volumen | audio |
| `muted` desde el inicio | sí | abierto, ganancia 0 | audio |
| `muted` en runtime | sí | abierto, ganancia 0 en el siguiente buffer | audio |
| `unmute` | sí | ganancia restaurada, sin reabrir | audio |
| sin backend / `AUDIO_OFF` | no | no | virtual |
| sin stream de audio | no | no | virtual |
| dispositivo perdido/FAILED | sí (se descarta) | no | virtual |
| solo audio | **no soportado aún** | — | — |

**Desviación deliberada respecto al borrador anterior:** `muted` mantiene el
decode y el dispositivo abierto con ganancia 0, en lugar de cerrar el sink. Así
`set_muted`/volumen surten efecto en el siguiente buffer (requisito de E5b) y
el desmutear no re-ancla el reloj ni provoca un salto. El camino "sin decode"
sigue existiendo como `WN_MEDIA_OPEN_AUDIO_OFF`, que es el que se usa cuando
no hay backend instalado. **Solo audio** sigue bloqueado por el proveedor MF,
que exige un stream de vídeo en `probe/open`; el sink y el reloj ya lo
soportarían.

### 5.5 Flags de apertura

```c
#define WN_MEDIA_OPEN_AUDIO_AUTO  0x00u  /* decode + sink si hay dispositivo */
#define WN_MEDIA_OPEN_AUDIO_OFF   0x02u  /* silencio: sin decode ni sink */
#define WN_MEDIA_OPEN_AUDIO_MUTED 0x08u  /* decode + sink con ganancia 0 */
```

La sesión elige: `MUTED` si el nodo arranca muteado, `OFF` si no hay backend
instalado (o `WN_MEDIA_AUDIO=off`), `AUTO` en el resto. Son bits aditivos en
`wn_media_open_desc.flags`; ningún struct ni versión cambia. Un proveedor que
no implemente audio ignora los bits y sigue sirviendo vídeo.

### 5.6 Evidencia

| Prueba | Resultado |
|---|---|
| `media_audio_test` (51 checks, sin dispositivo) | Tono 440 Hz S16 mono 44.1k → F32 estéreo 48k: 48 000 frames, RMS 0.354 ±0.01, frecuencia 440 ±2; split calls sin discontinuidad; remezcla 2→1 y 5.1→2. Flags AUTO/MUTED/OFF, formato del sink, ganancia/mute en el siguiente buffer, reloj maestro, LOST/RESTORED, fallback FAILED y 60 s simulados a 60 fps con deriva máxima **16.666 ms** y sin resync |
| `media_audio_device_test` (11 checks) | Dispositivo real por defecto: mix 48 000 Hz/2/F32, latencia 22 000 µs, 20 bloques de 20 ms aceptados, reloj audible avanzó 800 ms (incluye el lead del dispositivo) |
| `media_audio_av_test` (7 checks, 60 s reales) | `av-60s.mp4` (H.264 640×360/30 + AAC 48k estéreo) con worker + WASAPI: 1 770 frames presentados en 62 s, offset por frame máx **16.292 ms** (p99 15.604 ms), **deriva acumulada 3.646 ms** en 60 s, 0 underruns, 0 resyncs |
| `media_mf_smoke` | 25 checks (AAC de `test-h264-aac.mp4` decodificado y escrito al dispositivo) |

La deriva acumulada se mide como `(último_pts_vídeo − primer_pts) −
(último_reloj_audio − primer_reloj)`; es la magnitud que crece si los dos
timelines se separan. El offset por frame incluye la cuantización de un frame
(33 ms a 30 fps) y se queda por debajo de un frame en la medición real.

## 6. Subtítulos

Los subtítulos **no** son parte del decodificador de vídeo ni del core de
pintado: son una capa de presentación con su propio timing.

| Formato | Ruta | Módulo |
|---|---|---|
| SRT / WebVTT simple | parser a cues en el runtime; se pintan como **texto del motor** (misma vtable `wn_text_ops`, atlas y `line-height`) | `media/subtitles/` |
| ASS/SSA | render con **libass** a un overlay RGBA | `media_subass.c`, `WN_MEDIA_LIBASS=ON` |
| PGS / VobSub | el proveedor decodifica el bitmap y entrega un `wn_video_frame` con `flags=WN_FRAME_OVERLAY` | proveedor + sink |
| Texto en MKV (SRT embebido) | mismo parser que SRT, cues desde el stream `TEXT` | `media/subtitles/` |
| Imagen en MKV (PGS) | mismo camino que PGS | proveedor |

- Pistas (E7b): **las añade el host en runtime**, no un `<track>` del
  documento. La app ya indexa sus sidecars y un `<track>` obligaría a un
  cambio de blob reservado para otra ola. Se registran con
  `wn_node_media_add_subtitle(node, ruta, lang, label, is_default)`, se
  seleccionan con `wn_node_media_select_subtitle(node, index)` (`-1` apaga) y
  se listan con `wn_node_media_subtitle_count`/`subtitle_selected`. Máximo
  16 pistas por nodo; el parser es el de E7a y el fichero se carga una vez.
- Timing: los cues están en µs del timeline. Antes de cada build de la
  display list el runtime pide la posición con el **mismo reloj maestro** que
  el presentador (posición audible si el sink es máster, ancla virtual si no)
  y resuelve el conjunto activo. `subtitle_delay_ms` se aplica en la
  búsqueda (`position - delay`), no reescribiendo los cues.
- En `seek`, el índice de cues se re-posiciona por búsqueda binaria; no se
  recorre desde el principio.
- SRT/VTT en el motor de texto: una caja centrada en la parte baja de la caja
  de contenido del vídeo, con fondo `0xCC000000`, familia/tamaño/peso y
  `line-height` de la página (misma vtable `wn_text_ops` y atlas). El texto
  se ajusta al ancho de la caja; una única línea que no puede partir usa el
  mismo ellipsis que `text-overflow`. La caja no es un nodo: no entra en el
  hit test y el vídeo conserva el puntero. Sin `::cue`, sin
  `line`/`align`/`size`/region de WebVTT y sin fuentes embebidas.
- Cambio de cue: ABI v8 no tiene slot `cuechange` en `wn_media_event_type`
  y esta ola no añade structs públicos; el cambio se reporta por el hook
  interno `wn_view_on_subtitle_change()` (no instalado, documentado en
  `docs/media-roadmap.md`, E7b).
- ASS vía libass: el overlay se sube como textura RGBA y se pinta con
  `WN_VIDEO_BATCH_OVERLAY` encima del frame. libass necesita
  HarfBuzz/FreeType, ya perennes.
- PGS/VobSub: bitmap ya posicionado por el contenedor; se compone tal cual
  (sin OCR, sin escalado).
- Fuera de v1: estilos completos, karaoke, `\pos` arbitrario, RTL/bidi,
  subtítulos 3D.

---

## 7. Proveedores y licencias

### 7.1 `media_null` (siempre)

- `name = "null"`, `caps` vacías, `probe` y `open` devuelven
  `WN_MEDIA_UNSUPPORTED_CONTAINER`.
- Se registra en toda build, incluida la de release más mínima. No se puede
  quitar ni sustituir.
- Existe para que la cadena nunca esté vacía, para que "no hay códec" sea un
  camino normal con error tipado y para que los tests de contrato no dependan
  de un build con códec.

### 7.2 Baseline libre (opcional, `WN_MEDIA_BASELINE=ON`)

| Componente | Licencia | Uso |
|---|---|---|
| libvpx (VP8/VP9) | BSD-3 | decode |
| dav1d (AV1) | BSD-2 | decode |
| libopus | BSD-3 | decode de audio |
| demuxer Matroska/WebM/OGG | en el repo (`demux_mkv.c`) | EBML mínimo, sin dependencias |

- Es una build **sin patentes de pool** para el caso VP8/VP9/AV1 + Opus, y
  cubre el 90 % de un catálogo "descargado de la web" moderno.
- No incluye H.264/H.265/AAC: eso es FFmpeg LGPL o Media Foundation.
- El demuxer in-tree es la única pieza con mantenimiento propio; se limita a
  WebM/Matroska y OGG, que es lo que el baseline necesita.

### 7.3 FFmpeg LGPL como plugin opcional

- Se construye como **DLL separada** `wn_media_ffmpeg.dll`, enlazada
  dinámicamente a un FFmpeg compartido configurado
  `--disable-gpl --disable-nonfree --enable-shared`.
- **Nunca** se enlaza estáticamente dentro de `webnative.dll`. El core no
  incluye cabeceras de FFmpeg.
- Al cargar, el plugin verifica `avutil_configuration()`: si contiene
  `--enable-gpl` o `--enable-nonfree`, se niega a registrarse y escribe el
  motivo en `wn_last_error()`.
- H.264/H.265/AAC/MP4 entran por decodificadores nativos de FFmpeg (LGPL).
  Nada de `libx264`/`libx265` (GPL).
- Nota de patentes: las licencias de H.264/H.265/AAC (pools MPEG-LA/Via LA/
  Access Advance) son responsabilidad de quien distribuye el binario y el
  contenido. El motor no empaqueta códecs ni sublicencia nada. AV1/VP9
  declaran royalty-free (AOMedia/Google), pero esto no es asesoría legal.
- Distribución: el instalador declara el componente, su versión y su licencia
  en `THIRD_PARTY_NOTICES.md`; el DLL vive fuera de `webnative.dll`.

### 7.4 Media Foundation (opcional, Windows) — implementado en E5a/E5c

- Proveedor `media_mf` que usa el decodificador del sistema: H.264/HEVC y AAC
  (E5b: el stream de audio se decodifica y se entrega al sink).
- **Salida NV12/P010 primero (E5c):** el reader se crea con
  `MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING` (fallback a
  `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING`) y se negocia `MFVideoFormat_NV12`;
  si el perfil nativo es 10-bit (`MF_MT_MPEG2_PROFILE`: H.264 High10/422/444 o
  HEVC Main10) y el sink acepta P010, se intenta `MFVideoFormat_P010`. Si el
  video processor rechaza ambos, cae a `RGB32`/`ARGB32` (BGRA8). Así el
  `ReadSample` deja de convertir cada frame a RGB32 en CPU.
- **D3D11VA con import (E5c):** si el sink expone `device()` y
  `native_kind = WN_NATIVE_D3D11`, el proveedor crea
  `IMFDXGIDeviceManager` sobre ese device y activa
  `MF_SOURCE_READER_D3D_MANAGER`. Cuando `ReadSample` entrega un buffer
  `IMFDXGIBuffer`, `decode` conserva el `IMFSample` como lease y expone la
  textura/slice en `wn_video_frame`; el sink la importa con el video processor
  (§4.4). Si no hay D3D manager, si el device no soporta vídeo o si el primer
  sample es de sistema, el proveedor lo reporta como software (`hw=0`,
  `fallbacks++`) y sigue con NV12 de sistema. `WN_MEDIA_MF_SOFTWARE=1` fuerza
  software para A/B.
- **Frames software:** un pool por sesión, hasta 12 buffers, con refcount;
  `receive_video` alquila uno y `release` lo devuelve. El layout NV12/P010 se
  empaqueta a `width`/`width*2` por fila (3 bytes/píxel), no a BGRA 4
  bytes/píxel. El plano UV se localiza con `MF_MT_DEFAULT_STRIDE` y la altura
  alineada; el recorte visible se hace en la copia. Un lease liberado después
  de `close` no toca memoria liberada (el pool sobrevive al último frame).
- **Metadatos de color y rotación:** `MF_MT_YUV_MATRIX`,
  `MF_MT_VIDEO_NOMINAL_RANGE`, `MF_MT_VIDEO_PRIMARIES`,
  `MF_MT_TRANSFER_FUNCTION` y `MF_MT_VIDEO_ROTATION` se leen del tipo
  nativo. Si faltan, BT.709 limited (HD) / BT.601 limited (SD) y rotación 0.
- **Límites reales:** MP4/MOV/M4V con H.264 es el camino soportado. MKV/WebM y
  HEVC dependen de la edición de Windows y del códec instalado; HEVC Main10
  (10-bit) requiere la extensión HEVC, que **no está en la máquina de
  referencia** (`MF_E_TOPO_CODEC_NOT_FOUND`). `probe`/`open` devuelven
  `WN_MEDIA_UNSUPPORTED_*` y la cadena termina en `media_null` con un
  `ERROR` tipado, nunca un crash. AV1/VP9 no se anuncian. Audio no se abre.
- El source MP4 de este Windows devuelve `MF_MT_VIDEO_ROTATION = 0` para un
  fixture con `rotate=90`; el código lee el atributo cuando existe y la
  rotación está cubierta por el test sintético. No se inventa un parser de
  `tkhd` en el proveedor.
- **Por qué no es el único**: depende de la edición de Windows (N sin Media
  Feature Pack), de la extensión HEVC (de pago), de la versión (VP9/AV1
  irregulares), no cubre MKV/WebM con fiabilidad y es COM/async. Como
  contrato base sería frágil y no portable.
- Se ofrece como conveniencia en Windows, con prioridad por debajo de un
  proveedor explícito del host. Es un built-in (`WN_MEDIA_MF=1`, por defecto en
  Windows), no una DLL aparte; sin él, `media_null` sigue siendo el fallback.

### 7.5 Orden de la cadena recomendado

```
registro explícito del host (1000)
  → plugin cargado por allowlist (500)
    → FFmpeg LGPL compilado/plugin (100..400)
      → Media Foundation (100, Windows)   ← built-in E5a
        → baseline libre (25)
          → media_null (0, nunca acierta)
```

El orden es configurable, pero `media_null` siempre es el último y no se puede
mover.

### 7.6 Reglas de licencia del repo

1. Nada GPL en el core ni en la DLL principal: ni `--enable-gpl`, ni
   `libx264`/`libx265`, ni `libmpv`/mpv (GPL por defecto).
2. Toda dependencia nueva entra en `third_party/` o como plugin separado, con
   su licencia en `THIRD_PARTY_NOTICES.md`.
3. Los plugins se cargan en runtime; el core compila sin ellos
   (`WN_MEDIA_BASELINE=OFF`, `WN_MEDIA_FFMPEG=OFF`) y `media_null` sigue
   presente. El elemento `video`, el registro y `media_null` **no** son
   opcionales: son parte del contrato del documento.
4. Un build "free baseline" debe poder distribuirse sin abogados: VP8/VP9/AV1
   + Opus + WebM/OGG, todo BSD.

---

## 8. Testing

### 8.1 Tests de contrato (sin códec)

Por la regla 7 de `docs/conventions.md`, los contratos se prueban contra la
vtable o un backend falso, y el backend real queda como smoke.

| Test | Qué fija |
|---|---|
| `tests/media/null_test.c` (cubierto por `media_abi_test.c`) | `media_null` siempre presente; `open` devuelve `UNSUPPORTED_CONTAINER`; el nodo pinta póster/fondo; no hay fugas ni sesiones huérfanas |
| `tests/media/media_test_provider_test.c` | proveedor `media_test`: PTS monótono, duración, determinismo pixel a pixel, seek, release/lease |
| `tests/media/media_session_test.c` | máquina de estados completa, preload/autoplay, idempotencia, seek/clamp, loop, ENDED→restart, nodo sin fuente, evento ERROR, sin fugas de buffer (modo inline) |
| `tests/media/media_thread_test.c` | **E5a**: worker por sesión — OPENING→OPENED, play/pause, seek con serial sin frame viejo, seek en reproducción, loop, ENDED, close bloqueado <500 ms y detach contado |
| `tests/media/media_mf_smoke.c` + `verify_mf_frames.py` | **E5a**: MP4 H.264 real → 30+ frames, PTS creciente, seek 3 s, PNG no vacío y distinto; MKV best-effort con error tipado |
| `tests/media/media_perf_test.c` + `verify_media_bgra.py` | **E5a1**: ring de 4 texturas reutilizadas (92 subidas, 4 creadas), ruta BGRA, cola 6/6, backpressure/drop-oldest, SEEKING hasta el primer frame presentado, `seek_ms`, y BUFFERING con un decoder más lento que tiempo real |
| `tests/media/media_color_test.c` + `verify_media_color.py` | **E5c**: barras sintéticas NV12 y P010 — BT.709 limited/full, BT.601 limited, BT.2020 limited, rotación 90/180/270, 4 slots de dos planos reutilizados, 100 sondas RGB contra la fuente con tolerancia 3–5 códigos |
| `tests/media/media_bench.c` | **E5a1/E5c**: banco real 1080p/720p — FPS, decode/upload/import peor, formato, `native_imports`, CPU del proceso, cola/dropped, seek 0→5 s y 5→2 s, forward seek, peor frame de UI, pool de buffers MF; `WN_MEDIA_MF_SOFTWARE=1` para la ruta NV12 software |
| `tests/media/media_snapshot_test.c` + `verify_media_snapshot.py` | **E5a.2**: snapshot one-shot sin sesión — 0/2/5 s, cajas 320×180/640×∞/sin upscale, aspecto, PTS, frames distintos, 320×180 contra referencia box, errores tipados, 24 leases 24 releases, latencia 1080p/720p |
| `tests/media/media_frame_test.c` + `verify_media_frames.py` | póster→primer frame→seek→pausa en PNG offscreen; batches de vídeo con textura real; `object-fit` fill/contain/cover; **E7b**: caja de cue, texto compuesto, wrap, dos cues solapados, off/on idéntico al vídeo solo y puntero en el vídeo (54 sondas) |
| `tests/media/subtitles_test.c` | **E7a/E7b**: parser SRT/WebVTT, offsets y seek; set de pistas del host, selección default/off, delay en ambos signos, ventana y firma del conjunto activo, tope de pistas y carga con motivo tipado (211 checks) |
| `tests/media/media_abi_test.c` | handshake, orden de la cadena, eventos y símbolos públicos (v8); **E7b**: add/count/select/delay/clear, rechazos por nodo y reemplazo de documento (71 checks) |
| `tests/media/media_blob_test.c` | blob v7: `src = 0` aceptado; src vacío/con esquema, flags, reserved, preload y asociación rechazados |
| `tests/media/media_layout_test.c` | layout `object-fit` + `300×150` default + póster; ningún batch con `texture == 0` |
| `tests/media/media_controls_test.c` + `verify_media_controls.py` | **E8**: barra nativa — layout a 960 y 160 px, regiones play/mute/seek/volumen, play/pause real, seek con click/drag y clamp, volumen/mute, Space con foco, sin fall-through al DOM, estados IDLE/ERROR y PNGs 1280×720 + 160×90 |
| `tests/media/media_audio_test.c` | **E5b**: resampler determinista (440 Hz, longitud, RMS, split), flags AUTO/MUTED/OFF, formato del sink, gain/mute en el siguiente buffer, reloj maestro, LOST/RESTORED, fallback FAILED y 60 s simulados con deriva < 20 ms |
| `tests/media/media_audio_av_test.c` | **E5b**: 60 s reales por MF + WASAPI; deriva acumulada y offset por frame |
| `tests/media/media_audio_device_test.c` | **E5b**: smoke del dispositivo por defecto (formato, latencia, reloj) con SKIP tipado |
| `tests/media/drop_test.c` | **pendiente (E5)**: 23.976/24/25/29.97/60 con reloj falso |
| `tests/media/upload_test.c` | **pendiente (E5)**: NV12/P010/RGBA con readback |

### 8.2 Matriz de fixtures (smoke con códecs reales)

Suite etiquetada `media-smoke`: se salta si el proveedor no está instalado, y
nunca es gate del core.

| Eje | Valores |
|---|---|
| profundidad / color | SDR 8-bit 4:2:0, SDR 10-bit P010, HDR10 (PQ/BT.2020) |
| fps | 23.976, 24, 25, 29.97, 30, 50, 60 |
| variabilidad | CFR, VFR (mezcla 24/30), all-keyframe, long-GOP |
| rotación | 0, 90, 180, 270 (matrix de contenedor) |
| audio | sin audio, mono, estéreo, 5.1, Opus, AAC, 44.1/48 kHz |
| daño | truncado a mitad de GOP, índice corrupto, `moov` al final, 0 frames |
| duración | 1 frame, 10 s, 2 h (solo probe), 0 bytes |
| subtítulos | SRT embebido, ASS, PGS, ninguno |

Cada celda registra: ¿abre?, `pts` del primer frame, `duration_us`, frames
presentados/descartados, error de barras de color (ΔE o MAE), precisión de
seek (target vs `pts` real), deriva A/V a 60 s.

E5a solo cubre la celda MP4/H.264 SDR del fixture local; el resto se irá
añadiendo con E5c (NV12/P010, rotación) y E6 (matriz MKV/HEVC/AV1 con FFmpeg).
El smoke de MF imprime `SKIP` con motivo si el sistema no tiene el códec; no es
un gate del core y no finge reproducción.

### 8.3 Determinismo y headless

- **Sin reloj de pared en tests**: el runtime toma el tiempo de un
  `wn_media_clock_ops { int64_t (*now_us)(void*); }` inyectable. El test
  avanza el reloj a mano.
- **`WN_MEDIA_THREADS=0`** (suites directas) ejecuta el bucle de media inline en
  `tick`: los tests son monohilo y byte-reproducibles. El build de producto usa
  `WN_MEDIA_THREADS=1` y `media_thread_test.c` ejerce el worker con reloj
  inyectado y esperas acotadas; no hay `thread_stress` aparte.
- **Headless**: `wn_view_create_offscreen` + `wn_view_readback` ya existen; el
  `media_test` provider es determinista, así que un PNG de vídeo puede ser
  golden. No se usan archivos de códec reales en CI.
- **Sin dependencia de códec en el core**: `ctest` compila y pasa sin ningún
  proveedor real (`WN_MEDIA_BASELINE=OFF`, `WN_MEDIA_FFMPEG=OFF`) sobre
  `media_null`.

---

## 9. Fases de implementación

### Fase A — contrato + `media_null` + nodo/blob v7 + póster

Entregables:

1. Este documento y las actualizaciones de `docs/wnui-format.md`,
   `docs/abi.md`, `docs/subset-v1.md` y `docs/support.md` (en el mismo PR).
2. `include/webnative_media.h` con la ABI de proveedor.
3. `WN_BLOB_VERSION 7`, sección 7, `WnBlobMediaRecord`, validación del loader,
   `kind=6` en el runtime y en el frontend Rust, `wnui-dump` (`kind=video` y
   línea `media`).
4. `media_null` + registro + cadena + `wn_last_error()` legible.
5. Nodo `video` en layout/paint: caja, `object-fit`, fondo, póster, `opacity`,
   `border-radius`, clip.
6. ABI v8: `wn_node_media_open/play/pause/seek/set_source/get_state`,
   `wn_app_on_media_event`; `set_source` y error tipado.
7. `preload` = `none`/`metadata` (+ `auto` aceptado como `metadata`).

Gate A: el documento canónico no cambia salvo la versión; un `<video>` con
póster se pinta idéntico en D3D11 y wgpu; `open` sin proveedor real produce
`WN_MEDIA_EVENT_ERROR` sin crash; todos los blobs re-pinneados; dump golden
actualizado.

### Fase B — proveedor software + sinks + sincronía básica

1. **[E4] `media_test`** (sintético, solo tests). `demux_mkv` + decoders del
   baseline libre quedan **pendientes (E5)**.
2. **[E4] `video_sink` software**: upload **RGBA8** a textura D3D11, un id
   opaco por frame, `object-fit` y cuadro de vídeo en la display list. NV12/P010,
   shaders YUV, rotación de contenido e import nativo quedan pendientes.
3. `audio_sink` WASAPI shared + resampler lineal: **pendiente (E5)**.
4. **[E4] `media_session`**: máquina de estados, colas de 3 frames, reloj
   virtual inyectable, buffering, frame drop, `seek`, `loop`, eventos y
   auto-open por `preload`/`autoplay`. **Inline** y sin locks; el hilo por
   sesión es E4b.
5. Controles nativos en el core (E8, §4.7): la barra la pinta y enruta el
   motor; el host ya no necesita un overlay propio.

Gate B: los tests de §8.1 en verde en D3D11 (el sink wgpu es E4b); `ctest`
pasa sin proveedor real; el frame sintético se ve en un PNG offscreen y no hay
fuga de `wn_frame_lease`. La deriva A/V de 60 s se mide en E5b (§5.6).

### Fase C — D3D11VA zero-copy

1. `device()` + `import_native` en el sink D3D11.
2. `media_ffmpeg` con `AV_PIX_FMT_D3D11` + `AVD3D11VADeviceContext`.
3. Fallback software automático y contador `imports`.
4. `media_mf` opcional (misma ruta de import).

Gate C: 4K H.264 reproduce con < 5 % de CPU de decode en copia cero; import
fallido cae a software en un frame; wgpu sigue en software sin fingir HW.

### Fase D — subtítulos, HDR y wgpu

1. `media/subtitles/` (SRT/VTT), `media_subass.c` (libass), overlay PGS.
2. HDR: swapchain 10-bit, tonemap, `WN_MEDIA_CAP_HDR`.
3. Import nativo en wgpu (D3D12/Vulkan external memory) o decisión explícita
   de no hacerlo.

Gate D: subtítulos sincronizados tras seek (error < 1 frame); HDR contra
referencia; paridad D3D11/wgpu en el fixture de color.

### 9.5 Layout de archivos

```
include/
  webnative.h                  ABI C 8 (funciones de media, aditivas)
  webnative_media.h            ABI pública de proveedor (WN_MEDIA_ABI_VERSION 1)
src/runtime/
  wn_media.h                   interno: registry, prioridades y media_null
  wn_media_session.h           registros de sesión compartidos con el core
  media/
    media_registry.c           cadena de proveedores y prioridades
    media_null.c               proveedor nulo (siempre)
    media_test.c               proveedor sintético (solo tests)
    media_core.c               API media del core y transporte
    media_controls.h           contrato interno de la barra
    controls/                  layout, paint, state, input de la barra
    session/                   session, worker, clock, node_media
    mf/                        provider, decoder, formats, snapshot, audio
    audio/                     session, convert, wasapi, ring, notify
    subtitles/                 parse, index, io, pool, api, tracks
  view/media.c                 glue de proveedores y eventos de la vista
  view/subtitles.c             sidecars y overlay de la vista
  renderer/d3d11/video.c       sink RGBA/NV12/P010 + upload
  renderer/d3d11/video_import.c  D3D11VA y color space
src/runtime/tests/media/       §8.1
```

El mapa archivo por archivo y los grupos del manifiesto están en
[`modules.md`](modules.md).

CMake:

```
# El elemento, el registro y media_null no se apagan: son contrato.
option(WN_MEDIA_BASELINE "VP8/VP9/AV1/Opus + MKV" OFF)
option(WN_MEDIA_THREADS "media thread per session (production)" ON)  # ON en Windows
option(WN_MEDIA_MF "Media Foundation provider (Windows)" ON)        # built-in, no DLL
option(WN_MEDIA_LIBASS "ASS/SSA subtitles" OFF)
option(WN_MEDIA_FFMPEG "build the LGPL plugin" OFF)
target wn_media_ffmpeg SHARED ...   # nunca enlazado a webnative
```

Con `WN_MEDIA_MF=ON` se añade el grupo `media_mf` de `tools/sources.json`
(`media/mf/*.c`) a `wn_runtime_obj` y `webnative`, se define `WN_MEDIA_MF=1` y
se enlazan `mfplat`, `mfreadwrite` y `mfuuid`. Las suites directas de
`tools/wn_cli/suites.py` compilan sin la macro (solo `media_null`), compilan el
grupo `media_mf` aparte para el smoke y activan
el worker con el hook interno.

### 9.6 Qué se serializa con otros trabajos de blob

El bump a v7 toca un contrato compartido. Debe ir en **un solo PR** y no
solaparse con otra lane que toque el blob:

- `src/runtime/document/wn_blob.h` (versión, sección, registro)
- `src/runtime/document/wn_blob.c` (validación)
- `src/frontend/src/emit/blob.rs` y `emit/ui_tree.rs` (`KIND_VIDEO`,
  `BLOB_NODE` sin cambios de tamaño, escritura de la sección 7)
- `src/frontend/src/cli/subset.rs` (`<video>` aceptado con diagnóstico de
  atributos no soportados)
- `tools/wn_cli/suites.py` (`PINNED_BLOBS`, 18 hashes)
- `src/runtime/tools/wn_dump.c` + `tests/dump/canonical.txt`
- `generated/builtin_blob.h` (regenerado)
- `docs/wnui-format.md`, `docs/architecture.md`, `docs/abi.md`,
  `docs/subset-v1.md`, `docs/support.md`

Regla operativa: mientras esa lane esté abierta, **nadie más** cambia
`WN_BLOB_VERSION`, el registro de nodo ni las secciones. Un conflicto aquí se
resuelve regenerando, nunca a mano.

---

### 9.7 Estado de implementación (E3a)

**Implementado**

- `WN_BLOB_VERSION 7`, `kind = 6` (`video`) y la sección opcional 7
  (`WnBlobMediaRecord`, 16 bytes) con validación completa del loader. Un solo
  lector; v6 se rechaza con "bad magic or version".
- Frontend: `<video>` con `src` (opcional desde E4: sin él emite `src = 0`),
  `poster`, `width`, `height`, `controls`, `autoplay`, `muted`, `loop` y
  `preload`; `src`/`poster` se resuelven como los de `img`; el nodo nunca
  hornea `image_src`/`image_width`/`image_height`.
- Layout/paint: caja reemplazada, `object-fit`, tamaño por defecto **300 × 150**,
  póster por la ruta de imagen existente y placeholder neutro
  (`#232A36`) cuando no hay póster. Hit-test y accesibilidad se comportan como
  cualquier hoja reemplazada.
- ABI v8: `include/webnative_media.h` (`WN_MEDIA_ABI_VERSION 1`), registro de
  proveedores por app/vista con orden determinista, `media_null` siempre
  presente y nunca acierta, `wn_app/wn_view_register_media_provider`,
  unregister/load, la familia `wn_media_event` y las funciones
  `wn_node_media_*` con sus lecturas y errores tipados.
- Tests: `src/runtime/tests/media/` (blob, layout/paint, media_null/ABI y
  píxeles) y el suite `media` de `wn-cli`.

**Diferido en E3a y cerrado por E4**

- `open` ya crea sesión, llama `probe`/`open` reales y recorre la cadena
  determinista; con solo `media_null` termina en
  `WN_MEDIA_EVENT_ERROR`/`WN_MEDIA_UNSUPPORTED_CONTAINER`, nunca en
  `WN_MEDIA_INTERNAL`.
- Hay `wn_video_frame`, textura de vídeo, estado `OPENING…ENDED/ERROR`, seek,
  `loop`, `autoplay`, `preload`, `buffering` y `frame drop`.
- En E4 seguía sin decodificador real, sink de audio, reloj A/V con audio,
  subtítulos, `media_ffmpeg`, `media_mf`, `demux_mkv` ni plugins (cerrado por
  §9.9 en lo que respecta a `media_mf` y al hilo por sesión). El tamaño
  intrínseco del **póster** sigue siendo 300 × 150; el del frame decodificado
  sí se publica y relayouta.

### 9.8 Estado de implementación (E4, primera mitad de la Fase B)

**Implementado**

- **Driver de sesión** en `src/runtime/media/` (`media_core.c` y, tras el
  refactor M3b, `media/session/`): una sesión por nodo
  `video` vivo, máquina de estados completa, reloj virtual anclado,
  PROGRESS a 4 Hz, eventos `OPENED/FIRST_FRAME/STATE/PROGRESS/ENDED/ERROR`,
  `loop` en EOF, `play()` desde ENDED a 0, seek con flush+serial+filtro de
  frames viejos y `close` a IDLE. Todo **inline** desde `tick` con reloj
  inyectable (`wn_core_set_media_clock` / `wn_view_set_media_clock`).
- **Ciclo de vida**: `wn_view_render` bombea tick+present antes de construir la
  display list; `wn_view_tick` bombea el estado. Documento reemplazado y core
  destruido cierran cada sesión y liberan texturas antes de destruir el
  renderer.
- **`media_test`**: 10 s, 30 fps, 320 × 180 RGBA8, barras + índice de frame en
  bits + marcador móvil, PTS monótono, seek al frame ≤ target y *lease* por
  `malloc`/`free`. Registrado **solo** por los tests; el CMake de producto no
  lo compila.
- **Sink RGBA D3D11** (E4): `wn_video_sink_ops` en `wn_renderer.h`,
  implementación en `renderer/d3d11/video.c`, id opaco por frame,
  `release_texture`, `wn_video_batch` en la display list y dibujo del cuadro
  con `object-fit` `fill/cover/contain`. wgpu devuelve `video_sink = NULL`:
  el nodo sigue pintando póster/placeholder (declarado E4b, sin fingir).
- **Nodo sin fuente**: `src = 0` aceptado en el blob v7, con el registro
  `media` obligatorio; `open` devuelve `WN_ERR_STATE` y emite ERROR tipado;
  `set_source` recupera y habilita `open`.
- Póster → primer frame → seek → pausa verificados en PNGs offscreen
  (`frame_poster/first/seek/paused.png`).

**Pendiente en E4 y cerrado por E5a (ver §9.9)**

- Demuxer/decoders reales (`demux_mkv`, libvpx/dav1d, FFmpeg LGPL, MF).
- NV12/P010 y shaders YUV; rotación de contenido; superficie HW.
- Sink de audio (WASAPI), resampler, reloj maestro de audio, underrun y
  deriva A/V.
- Subtítulos (SRT/VTT, libass, PGS) y UI de reproducción del host.
- wgpu: upload RGBA (E4b) o import nativo (fase D).
- Hilo de media por sesión (`WN_MEDIA_THREADS`), ring SPSC real y
  `thread_stress`.

### 9.9 Estado de implementación (E5a, vídeo real)

**Implementado**

- **Hilo de media por sesión** en `media/session/worker.c`:
  `WN_MEDIA_THREADS=1` es el default de producto y
  `wn_core_set_media_threads()` permite al test activarlo. El worker hace
  `probe`/`open`/`read`/`decode`/`receive_video`/`seek`/`flush`/`close`; la UI no
  llama al proveedor. Anillos acotados: vídeo 6 (descarta el más viejo), eventos
  16 en el core y 64 en el worker (descartan el más viejo), un paquete en curso
  con *pace* de 500 ms sobre el reloj para que un decoder rápido no corra hasta
  EOF.
- **Serial por seek/flush:** la UI incrementa `serial`, limpia la cola y publica
  el comando; el worker hace `flush`+`seek`, descarta frames `< target`, y el
  present descarta cualquier slot con serial viejo. No hay frame obsoleto tras
  un seek.
- **Cierre acotado:** `close` señala cancelación y espera 500 ms; si el
  proveedor sigue bloqueado, la sesión se desasocia y se cuenta en
  `wn_media_thread_leaks` en lugar de colgar la UI.
- **`media_mf`** (`media/mf/*.c` y `media_mf.h`): `MFStartup`/COM en el hilo de media,
  `MFCreateSourceReaderFromURL` con `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING`,
  `MF_SOURCE_READER_DISABLE_DXVA`, solo `FIRST_VIDEO_STREAM`, salida
  **RGB32/ARGB32** convertida a RGBA8 (BGRA→RGBA, stride con signo, recorte de
  padding). `probe` calcula duración/tamaño/códec; `read`/`decode`/`receive`
  entregan frames con *lease*; `seek` usa `SetCurrentPosition`; audio ignorado.
  Registrado por `wn_media_registry_create()` con `WN_MEDIA_MF=1` y prioridad
  `COMPILED`; sin la macro, `media_null` sigue siendo el fallback.
- **Evidencia real:** MP4 H.264/AAC 6 s 640×360 → 36+ frames, PTS 0.13→…,
  seek 3 s → PTS 3.03 s, PNGs `mf_first/mid/seek.png`, peor frame de UI
  ≈4.1 ms. MKV: MF lo abre en este Windows y entrega el primer frame; si no,
  produce error tipado. El PNG de `media_test` sigue siendo el golden
  determinista.
- **ABI/blob:** sin cambios. `WN_ABI_VERSION 8` y `WN_MEDIA_ABI_VERSION 1`
  intactos; el blob no cambió con E5a (entonces v7, hoy v10); `media_mf` es un
  built-in opcional, no una DLL
  ni un símbolo público nuevo.

**Pendiente (2026-11-30)**

- E5b (audio) y E5c (NV12/P010, shaders YUV, D3D11VA) están **implementados**;
  el estado real está en §4.3, §5 y §6.
- E7b (pistas del host y overlay de texto) está **implementado**.
- Fuera del motor: fullscreen, PiP, velocidad, menús de pista, audio-only,
  HDR/tonemap, ASS/PGS y el sink de vídeo de wgpu. La lista cerrada está en
  [`limitations.md`](limitations.md).

## 10. Preguntas abiertas (decisión del owner)

1. **¿Proveedor libre dentro de la caja o solo externo?**
   - (a) `WN_MEDIA_BASELINE=ON` por defecto en el instalador (VP8/VP9/AV1 +
     Opus + WebM/OGG): mejor primera impresión, más binario y más superficie
     de mantenimiento (demuxer in-tree).
   - (b) Solo `media_null` en la caja y todo lo demás como plugin descargable:
     core mínimo, pero "no reproduce nada" de fábrica.
   Recomendación: (a) para el piloto, con el demuxer MKV acotado.

2. **¿Es aceptable el plugin FFmpeg LGPL?**
   Condiciona H.264/H.265/AAC/MP4. Requiere DLL separada, FFmpeg compartido
   `--disable-gpl`, verificación en carga y nota de patentes. Si el owner dice
   no, el catálogo realista se queda en WebM/AV1 + Media Foundation.

3. **¿Prioridad de hardware decode?**
   - (a) `auto`: intentar HW y caer a software (más rápido, más caminos que
     probar, más riesgo de driver).
   - (b) `off` por defecto, opt-in por variable de entorno hasta la fase C
     cerrada.
   Recomendación: (b) en fase B, (a) en fase C con métricas por proveedor.

4. **¿Controles dentro del motor o overlay del host? — RESUELTO (E8): motor.**
   La opción (a) (overlay del host) era la recomendación de la fase A/B, pero
   duplicaba estado, permitía controles falsos y no tenía hit regions ni foco
   comunes. E8 implementa (b): `media/controls/` dibuja y enruta la barra
   nativa desde la sesión, sin overlay, sin ABI pública nueva y sin copy/i18n en
   el core. El coste es el documentado en §4.7; el host puede seguir sin usar el
   flag `controls` y superponer su propia UI.

5. **¿Cuándo recompila el host su documento para añadir `<video>`?**
   Ver §11. Es una decisión de producto del host, no una razón para simularlo.

6. **¿`autoplay` sin `muted`?**
   En escritorio no hay política de gesto; se propone honrarlo. Si el owner
   quiere paridad web, `autoplay && !muted` se degrada a `paused`.

7. **¿`muted` sin dispositivo de audio?**
   Se propone que `muted` no abra sink (reloj virtual) y que `unmute`
   re-ancle. Alternativa: mantener el sink a ganancia 0 para no cambiar de
   reloj. La primera gasta menos CPU; la segunda es más estable al alternar.

8. **¿Techo de resolución y presupuesto de memoria?**
   Propuesta: 4K por defecto, 8K solo con `WN_MEDIA_MAX_HEIGHT`, y rechazo
   (`WN_MEDIA_UNSUPPORTED_CODEC` con `detail`) por encima del techo, sin
   downscale silencioso. Falta decidir el presupuesto de texturas por sesión.

---

## 11. Integración con el documento del host

`<video>` es un nodo del documento. Un host que ya tenga un `.wnui` sin nodos
`video` no cambia de comportamiento: el loader lo abre igual y el motor no
reserva sesiones.

Para **usar** `<video>` el host necesita, en este orden:

1. compilar su HTML/CSS con el frontend actual (nodo `kind == 6`, sección
   `media`) y regenerar el documento;
2. un proveedor instalado (Media Foundation en Windows, o `media_null` si no
   hay ninguno);
3. decidir si usa la barra nativa (`controls`) o superpone la suya por ABI.

El estado de reproducción nunca se escribe en el documento: vive en el core y
desaparece al reemplazar el documento o eliminar el nodo. El motor no simula
reproducción:

- no se pone un `img` con la ruta del `.mp4`;
- no se llama `wn_node_set_image` sobre un nodo `video`;
- no se abre un reproductor externo desde el motor (eso es del host);
- no se mete estado de reproducción en el documento.

El bloqueante es de **producto y de contrato de documento**, no técnico: el
runtime ya reproduce; el host decide cuándo recompila su documento.
