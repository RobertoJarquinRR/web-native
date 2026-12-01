# Blob v10: rellenos con gradiente, tokens, aspect-ratio y gaps

> **Estado: formato y comportamiento cerrados.** El blob v10 transporta y valida
> cuatro features y las cuatro se aplican: gradientes (shader, PSO y muestreo de
> stops), tokens en runtime (`wn_app_set_token` más la API de lectura),
> `aspect-ratio` en layout (block, flex y posicionamiento absoluto) y gaps por
> eje. Quedan fuera del motor la migración de los scrims en la app, la
> comparación de gradientes contra Chromium y los tokens dentro de registros
> compuestos. El resto del formato es v9 sin cambios: las secciones `CLASSES`,
> `RULES` y `TOKENS`, la máscara de clases, las cajas `min/max` y la semántica
> de cascada descritas en [`blob-v8.md`](blob-v8.md) y
> [`blob-v9.md`](blob-v9.md) siguen vigentes.
> `min/max` y la semántica de cascada descritas en
> [`blob-v8.md`](blob-v8.md) y [`blob-v9.md`](blob-v9.md) siguen vigentes.

## Regla de versión

- `WN_BLOB_VERSION` es **10**. El lector v10 sólo acepta `version == 10`.
- Un blob **v9** se rechaza con el error tipado
  `WN_BLOB_ERROR_VERSION_V9` (mensaje "recompile the document"), igual que un
  v8 con `WN_BLOB_ERROR_VERSION_V8` o un v7 con
  `WN_BLOB_ERROR_VERSION_V7`. No hay lector dual.
- Cualquier otra versión se rechaza con `WN_BLOB_ERROR_VERSION`.
- No cambia ningún número de ABI: `include/webnative.h` sólo actualiza el
  valor del macro `WN_BLOB_VERSION`; `WN_ABI_VERSION` sigue en 8.

## 1. Gradientes: descriptor de relleno + sección `STOPS`

El nodo gana un descriptor de relleno fijo de **24 bytes** al final del
registro. Un fondo sólido sigue usando el campo histórico `background` (ARGB)
y escribe el descriptor todo a cero; un gradiente deja `background` a cero
salvo que además se haya declarado `background-color`.

```c
typedef struct {
    uint8_t  kind;         /* 0 solid, 1 linear, 2 radial */
    uint8_t  stop_count;   /* 0 solid, 2..8 gradiente */
    uint8_t  flags;        /* bit 0 repeating-*, bit 1 circle; bits 2..7 = 0 */
    uint8_t  reserved;     /* 0 */
    float    p0, p1, p2, p3;
    uint32_t stop_offset;  /* índice del primer WnBlobStop en STOPS */
} WnBlobFill;
```

Parámetros por tipo:

| Tipo | `p0` | `p1` | `p2` | `p3` |
|---|---|---|---|---|
| linear | ángulo CSS en grados (0 = hacia arriba, 90 = hacia la derecha) | 0 | 0 | 0 |
| radial | centro x, fracción 0..1 | centro y, fracción 0..1 | radio como fracción (0 = *farthest corner*) | 0 |

El compilador normaliza el ángulo a `[0, 360)` y admite `deg`, `turn`,
`grad`, `rad` y `to <lado>`. Los ángulos de esquina (`to top right`, …) se
guardan como las diagonales de 45°, una simplificación independiente del
tamaño de la caja; la ola de shader puede recalcularlos con el aspecto real.
`radial-gradient` acepta `circle | ellipse`, `at <posición>` y un radio en
porcentaje; los tamaños absolutos o las palabras clave de tamaño
(`closest-side`, …) se guardan como radio automático (0).

La sección **`STOPS` (id 11)** es optional y contiene registros fijos de 8
bytes, en orden de nodo (los `stop_offset` son índices consecutivos):

```c
typedef struct {
    float    pos;   /* 0..1, no decreciente */
    uint32_t argb;
} WnBlobStop;
```

**Límite: 8 stops por gradiente** (`WN_BLOB_MAX_STOPS`). El compilador
normaliza las posiciones implícitas (primera = 0, última = 1, interpolación
lineal entre vecinas), recorta a `[0, 1]` y exige orden no decreciente. Un
valor con menos de dos stops, más de ocho, posiciones en longitudes absolutas,
varios fondos o un color inválido hace inválida la declaración completa; no se
emite relleno y la página conserva su `background-color`.

## 2. Tokens: referencia por declaración

`WnBlobRuleDecl` crece **12 -> 16 bytes** con un `uint32_t token_id`
(0 = ninguno; 1..N = fila de `TOKENS`, ordenada por nombre) y un bit nuevo en
`flags`:

```c
#define WN_BLOB_DECL_TOKEN 0x0080u

typedef struct {
    uint16_t property;
    uint16_t flags;      /* bit 7 = tiene token_id */
    uint32_t value_a;    /* valor ya resuelto en compilación */
    uint32_t value_b;
    uint32_t token_id;   /* 0 = ninguno */
} WnBlobRuleDecl;
```

Reglas:

- `token_id != 0` y el bit `WN_BLOB_DECL_TOKEN` van siempre juntos.
- `token_id <= TOKENS count`. Un id fuera de la tabla rechaza el documento con
  `WN_BLOB_ERROR_DECL_TOKEN`.
- El valor (`value_a`/`value_b`) sigue siendo la resolución de compilación
  contra las custom properties globales de `:root`; sin overrides el render es
  exactamente el compilado. `wn_app_set_token` re-resuelve sólo las
  declaraciones con ese id (ver 2.1).
- Una declaración con varios `var()` guarda la referencia al **primero**; el
  resto ya están horneados en el valor.

### 2.1 Uso en tiempo de ejecución

- **Lectura**: `wn_document_token_count/id/name/value` resuelven la tabla
  compilada (ids desde 1, nombres con `--`). `value` devuelve el valor
  horneado, no un override.
- **Cambio**: `wn_app_set_token(app, token_id, value)` (aditivo, ABI 8).
  `NULL` es el reset documentado al valor compilado; la cadena vacía es un
  valor inválido, no un reset.
- **Índice al cargar**: `wn_core_create` agrupa las declaraciones con
  `token_id != 0` por token (dos pasadas lineales sobre `RULES`). Memoria:
  `(tokens + 1) * 4` bytes de offsets + 8 bytes por declaración con token
  (índice de declaración + regla). Un documento sin tokens no reserva nada.
- **Aplicación**: al cambiar un token se parsea el texto contra el contrato de
  **cada** declaración que lo referencia; si todas aceptan, se parchea una copia
  perezosa de la tabla de declaraciones (16 B por declaración + una cadena
  propia por `font-family`) y se re-mergean **sólo** los nodos cuya máscara
  compilada o runtime contiene alguna de esas clases. No se recorre el resto de
  la cascada.
- **Dirty**: la re-merge usa la misma proyección `WnClassLayoutKey` que la ola
  de clases. Un token de color sólo marca pintura; tamaño, márgenes, padding,
  gap o métricas de fuente piden un pase de layout. Los nodos de texto
  generados siguen a su dueño.
- **Valores**: color (`#rgb/#rgba/#rrggbb/#rrggbbaa`, `rgb()/rgba()`, los 147
  nombres CSS3, `transparent` y `currentColor` donde el property lo admite),
  longitud (`px/em/rem/vh/vw/%`, `auto`, `normal` y `thin/medium/thick`),
  número, `font-weight`, `z-index` y `font-family`. Un valor inválido devuelve
  `WN_ERR_INVALID_ARGUMENT` y no cambia nada. Los registros compuestos
  (`grid-template-columns` y el par de `box-shadow`) no guardan el shorthand,
  así que un token usado dentro de ellos devuelve `WN_ERR_UNSUPPORTED` y no
  cambia nada.
- **Invalidación**: los overrides viven en el `wn_core`; un reemplazo de
  documento construye un core nuevo y arranca con los valores compilados.

## 3. `aspect-ratio`

El nodo gana 8 bytes al final: `float aspect_ratio` (ancho / alto),
`uint8_t aspect_flags` (bit 0 = declarado) y 3 bytes reservados a cero.

```c
#define WN_BLOB_ASPECT_DECLARED 0x01u
```

El frontend acepta `<ratio>` y `<ratio> / <ratio>` (números positivos
finitos); `auto`, cero, negativos o basura dejan el campo sin declarar. La
regla se aplica a la **border box** (como en Taffy) y el layout la combina con
`min/max` (v9) y flex:

- un eje definido y el otro `auto`: el eje automático se deriva del ratio;
- ambos `auto`: el ancho sale del contenido o del relleno de bloque y el alto
  del ratio (el caso simétrico de un alto definido transfiere al ancho en flex
  y en posicionamiento absoluto);
- el resultado se recorta con `min/max` antes de repartir el content box;
- en flex, un tamaño principal definido por el ratio alimenta el *flex base
  size* (CSS Flexbox 9.2), y `align-items: stretch` sigue ganando en el eje
  transversal;
- en absoluto, el ratio gana a un alto derivado de `top`+`bottom` cuando el
  ancho ya es definido; si el ancho es `auto` sin `left`+`right`, un alto
  definido (o un `min-height`) transfiere al ancho.

## 4. `row-gap` / `column-gap` en modo compacto

En v9 el blob compacto (`detailed == false`, schema histórico `/1`) escribía
`gap` en los dos campos por eje. v10 escribe siempre los valores resueltos
`row_gap` y `column_gap` (el longhand gana al shorthand, como en la cascada).
No hay bytes nuevos: los dos `float` ya existían. El layout ya los leía, así
que la página compacta deja de perder el longhand; es el caso
`gap_row_gap_align_items_end` del corpus de conformidad, que pasa de
174/180 a 175/180 con este cambio de emisión (no se toca `core/layout`).

## Registro de nodo

`WnBlobNode` crece **372 -> 404 bytes**. Los 32 bytes nuevos van al final,
después de las cajas `min/max`, de modo que todos los offsets v9 (incluido
`NODE_BACKGROUND_OFFSET = 72`) no se mueven:

| Campo | Bytes | Offset v10 |
|---|---:|---:|
| `fill` (`WnBlobFill`) | 24 | 372 |
| `aspect_ratio` | 4 | 396 |
| `aspect_flags` | 1 | 400 |
| `aspect_reserved[3]` | 3 | 401 |

## Validación del loader

Antes de construir el documento, el lector v10 rechaza el blob si:

- la sección `STOPS` no es múltiplo de 8 bytes o cae fuera del archivo;
- una posición de stop no es finita, no está en `0..1` o es menor que la
  anterior;
- `fill.kind > 2`, `fill.flags` tiene bits fuera de `0x03`, o `reserved != 0`;
- un parámetro del relleno no es finito, o no respeta su rango (ángulo
  `0..360`, centro `0..1`, radio `>= 0`, `p3 == 0`);
- un nodo sólido lleva `stop_count`, `stop_offset` o parámetros distintos de
  cero;
- un gradiente tiene menos de 2 o más de 8 stops, o su rango
  `stop_offset + stop_count` se sale de `STOPS`;
- `aspect_flags` tiene bits fuera de `0x01`, los reservados no son cero, el
  ratio declarado no es finito o no es `> 0`, o hay un ratio sin el bit
  declarado;
- un `token_id` no está en `TOKENS` o no coincide con
  `WN_BLOB_DECL_TOKEN`.

Todos los errores son tipados (`WN_BLOB_ERROR_STOPS`,
`WN_BLOB_ERROR_NODE_FILL`, `WN_BLOB_ERROR_NODE_RATIO`,
`WN_BLOB_ERROR_DECL_TOKEN`) además del mensaje de `wn_set_error`.

## Coste

- Nodo: +32 bytes fijos (24 de relleno + 8 de aspect-ratio). En el documento
  canónico de 1.693 nodos son 54.176 B más de `NODES`.
- Declaración de clase: +4 bytes por declaración en `RULES`.
- Stops: sólo cuando hay gradientes, 8 B por stop (máximo 8 por gradiente).

## Lo que queda para las olas de comportamiento


1. **Gradientes**: hecho en el runtime (shader, PSO y muestreo de stops; ver
   [`gradients.md`](gradients.md)). Queda la migración de los scrims en la app
   y la comparación contra Chromium.
2. **Tokens**: hecho para valores simples (color, longitud, keyword, número,
   `font-weight`, `z-index`, `font-family`). Quedan los registros compuestos
   (`grid-template-columns`, `box-shadow`), que necesitan el texto del shorthand
   o una resolución por sub-campo.
3. **aspect-ratio**: hecho en block, flex y posicionamiento absoluto, con
   `min/max` (v9). Grid solo consulta el ratio para la altura automática de su
   item.
4. **gaps**: no queda trabajo de formato; el longhand ya llega y
   `gap_row_gap_align_items_end` pasa. Falta auditar los gaps de grid y las
   páginas no compactas en la ola de layout.
