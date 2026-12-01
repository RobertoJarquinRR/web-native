# Blob v8: modelo de clases

> **v10 sustituye la cabecera de versión.** El formato de clases de este
> documento sigue vigente, pero un lector v10 rechaza un v8 con
> `WN_BLOB_ERROR_VERSION_V8`. v9 añadió las cajas `min/max` (308 -> 372) y
> v10 el relleno, `aspect-ratio` y `calc()` (372 -> 404): ver
> [`blob-v9.md`](blob-v9.md) y [`blob-v10.md`](blob-v10.md).
>
> **Estado: paso 2 (cascada aplicada).** El compilador emite las tres secciones,
> el runtime las valida y las guarda, y ahora **aplica las reglas cuando el host
> alterna una clase**. La capa de runtime arranca vacía: un documento que no
> alterna ninguna clase renderiza exactamente el estilo compilado. Siguen fuera
> los tokens en runtime, los selectores de descendiente/`:has` y el estado
> `data-*` (ver "Lo que el paso 2 no hace").

Este documento describe el formato de la versión 8 del `.wnui` y la regla de
versión del lector. El contrato del subset sigue en
[`subset-v1.md`](subset-v1.md) y la proyección de debug en
[`wnui-format.md`](wnui-format.md).

## Regla de versión

- `WN_BLOB_VERSION` es **8**. El lector v8 sólo acepta `version == 8`.
- Un blob **v7** se rechaza con un error tipado
  (`WN_BLOB_ERROR_VERSION_V7`, mensaje "recompile the document"). No hay lector
  dual ni shims.
- Cualquier otra versión se rechaza con `WN_BLOB_ERROR_VERSION`.
- El emisor v8 escribe siempre las tres secciones nuevas, aunque estén vacías.
  El lector acepta su ausencia (documento sin clases) para los blobs mínimos de
  los tests, pero valida por completo cualquiera que esté presente.

Los errores tipados del loader viven en `src/runtime/document/wn_blob.h`
(`WnBlobError`) y los expone `wn_blob_last_error()` (interno, para tests);
`wn_last_error()` conserva el mensaje detallado. Los caminos de error
anteriores a v8 mantienen su contrato de sólo mensaje y dejan
`WN_BLOB_ERROR_NONE`.

## Secciones nuevas

Cabecera de 32 bytes y tabla de secciones sin cambios. Se añaden tres ids:

| id | Sección | Contenido |
|---|---|---|
| 8 | `CLASSES` | `name_offset -> class_id`, ordenada por nombre |
| 9 | `RULES` | cabecera de 16 bytes + reglas + declaraciones interpretadas |
| 10 | `TOKENS` | `name_offset -> value_offset` de custom properties globales |

Todos los registros son de tamaño fijo, alineados a 4 bytes y sin punteros.
Las cadenas son offsets al pool de strings existente (sección 3).

### Cap del documento

`WN_BLOB_MAX_CLASSES` = **448**. El bitset por nodo necesita 448 bits = 14
palabras de 32 bits. Si un documento declara más clases:

- el compilador falla con un error ("blob v8 carries at most 448"), y
- el loader rechaza el blob con `WN_BLOB_ERROR_CLASSES`.

No se trunca ni se aproxima.

### `CLASSES` (id 8)

```c
typedef struct {          /* 8 bytes */
    uint32_t name;        /* offset al pool; no vacío, NUL-terminado */
    uint32_t class_id;    /* 1..N */
} WnBlobClass;
```

- Ordenada por nombre con `strcmp` (bytes), estrictamente creciente.
- `class_id` = `índice + 1`. El id **0 significa "no existe"** y nunca se
  asigna.
- Incluye todas las clases usadas por los nodos del DOM y todas las que son
  sujeto de una regla `.clase`.

### `RULES` (id 9)

```c
typedef struct {           /* 16 bytes */
    uint32_t rule_count;
    uint32_t decl_count;
    uint32_t reserved[2];  /* 0 */
} WnBlobRulesHeader;

typedef struct {           /* 12 bytes */
    uint32_t class_id;     /* 1..N */
    uint32_t decl_offset;  /* índice en el array de declaraciones */
    uint16_t decl_count;   /* >= 1 */
    uint16_t specificity;  /* (ids<<8)|(clases<<4)|(tipos), nibble <= 15 */
} WnBlobRule;

typedef struct {           /* 12 bytes */
    uint16_t property;     /* WN_BLOB_PROP_* */
    uint16_t flags;        /* unidad / auto / normal / current / important */
    uint32_t value_a;
    uint32_t value_b;
} WnBlobRuleDecl;
```

Layout: `header`, `rules[rule_count]`, `decls[decl_count]`; el tamaño debe
ser exactamente `16 + 12*rule_count + 12*decl_count`. Las reglas van en
`class_id` creciente y, dentro de una clase, en orden de aparición; el runtime
puede aplicarlas secuencialmente. v8 sólo emite selectores cuyo sujeto entero
es una clase (`.nombre`), así que `specificity` vale `0x010`; el campo queda
para formas futuras.

#### Declaraciones interpretadas

El compilador no guarda texto CSS: interpreta el valor con la misma gramática
que la cascada.

- **color**: ARGB en `value_a`. `background`/`color` usan la gramática v1
  (alfa descartado, transparente = 0); los colores de borde y de sombra usan la
  gramática con alfa. `border-*-color` y `box-shadow` sin color emiten
  `WN_BLOB_DECL_CURRENT_COLOR`; el runtime lo resuelve contra el color
  computado del nodo.
- **longitud**: `value_a` es un `f32` (bits); `flags & 0x7` es la unidad:
  px 0, em 1, rem 2, vh 3, vw 4, % 5, número 6. `em/rem/vh/vw/%` **no** se
  hornean: el runtime los resuelve con el font-size/raíz/viewport del nodo.
- **`auto`**: `WN_BLOB_DECL_AUTO`; el valor es 0. Aplica a márgenes, width/
  height, flex-basis, insets, z-index y grid-auto-rows.
- **número**: opacity, flex-grow/shrink y line-height sin unidad usan
  `WN_BLOB_DECL_UNIT_NUMBER`. opacity se emite ya recortada a 0..1.
- **entero**: font-weight (100..900) y z-index (`INT32_MIN` reservado para
  auto).
- **string**: font-family guarda un offset al pool en `value_a`, validado por
  el loader.
- **box-shadow**: el primer shadow no-`inset` viaja en tres registros:
  `SHADOW_OFFSET` (x, y), `SHADOW_SHAPE` (blur, spread) y `SHADOW_COLOR`.
  Sólo se emite si todas sus longitudes son px absolutos.
- **border-radius**: sólo se emite si los cuatro radios son iguales (el blob
  sólo tiene un radio uniforme).
- **grid**: `grid-template-columns` sólo soporta `repeat(auto-fill, px)`;
  `grid-auto-rows` es px o `auto`.

Ids de propiedad y bits de flags: `src/runtime/document/wn_blob.h`
(`WN_BLOB_PROP_*`, `WN_BLOB_DECL_*`). Son un contrato de formato: se añaden,
nunca se renumera.

#### Lo que v8 no exporta

Se queda fuera de `RULES` (documentado, no silencioso):

- selectores que no son exactamente una clase (`.a .b`, `#id`, `div.a`,
  `.a.b`, estados): la cascada ya los resolvió por nodo;
- reglas de estado (`:hover` etc.): siguen viajando en la sección 5;
- `min/max-width/height` en `RULES` (v8 no las tenía en el nodo; v9 las
  lleva como campos fijos del registro, no como declaraciones de clase);
- sombras con unidades relativas o múltiples sombras no-inset (sólo la
  primera);
- radios por esquina distintos;
- tokens declarados fuera de `:root` (v8 sólo resuelve tokens globales).

### `TOKENS` (id 10)

```c
typedef struct {          /* 8 bytes */
    uint32_t name;        /* offset; empieza por "--" */
    uint32_t value;       /* offset; ya sustituido var() */
} WnBlobToken;
```

- Custom properties declaradas en `:root`, resueltas con
  `resolve_custom_properties` (misma semántica que la cascada).
- Ordenada por nombre, estrictamente creciente. Máximo 1024 tokens.
- El paso 2 las valida y las guarda pero no las aplica al renderizado; el paso 3
  las expondrá y decidirá si un cambio de token recalcula la cascada.

### Máscara de clases por nodo

`WnBlobNode` crece **252 -> 308 bytes**: al final lleva

```c
uint32_t class_mask[14];  /* bit c-1 = clase c; palabra w = clases 32w+1.. */
```

- 14 palabras = 448 bits, sin padding implícito.
- El compilador la calcula desde los `class` del DOM; los nodos de texto
  generados llevan máscara cero.
- El loader valida que ningún bit a partir de `class_count` esté puesto y que
  una máscara no-cero sin `CLASSES` sea imposible; en caso contrario falla con
  `WN_BLOB_ERROR_NODE_MASK`.
- En memoria, `UiNode.class_mask[14]` (`uint32_t`) se copia tal cual. La
  cascada de runtime no la usa como capa activa: la máscara compilada es parte
  de la base y los toggles del host viven en una máscara aparte por nodo.

## API de lectura (ABI 8, aditiva)

```c
uint32_t wn_document_class_id(const wn_document *doc, const char *name);   /* 0 = no existe */
const char *wn_document_class_name(const wn_document *doc, uint32_t class_id);
uint32_t wn_document_class_count(const wn_document *doc);
```

- `wn_document_class_id` busca por nombre (bisección sobre `CLASSES`); un
  nombre NULL/vacío/desconocido devuelve 0.
- `wn_document_class_name` devuelve NULL para id 0 o fuera de rango.
- Los ids son válidos mientras el documento esté cargado; se invalidan al
  liberarlo o al reemplazar el documento de una vista.

## Cascada aplicada (paso 2)

### API

```c
wn_status wn_node_set_class(wn_app *app, wn_node_id node, uint32_t class_id, int enabled);
wn_status wn_node_set_class_name(wn_app *app, wn_node_id node, const char *name, int enabled);
wn_status wn_node_clear_classes(wn_app *app, wn_node_id node);
uint64_t  wn_node_class_mask(wn_app *app, wn_node_id node, int word);
```

- `class_id == 0`, un nodo muerto o un id mayor que `class_count` devuelven
  `WN_ERR_INVALID_ARGUMENT` y no cambian nada. Un fallo de memoria al tomar la
  instantánea base de un nodo dinámico devuelve `WN_ERR_OUT_OF_MEMORY`.
- `wn_node_class_mask` devuelve la máscara **de runtime** (palabra 0 = ids
  1..32, bit 0 = id 1), no la compilada. Palabra fuera de 0..13 o nodo muerto
  devuelve 0.
- Los ids están ligados al documento cargado. Tras
  `wn_view_replace_document` hay que resolver los nombres contra el documento
  nuevo: un id numéricamente válido del documento anterior no se puede detectar
  como obsoleto. El camino de fallo es un id fuera del rango del documento
  nuevo (o un nombre desconocido).

### Modelo

El estilo compilado del nodo es la base. La máscara compilada no se reaplica:
la cascada de compilación ya resolvió id/tag/descendiente y una regla de clase
que perdió contra un selector más específico no debe resucitar al arrancar. La
capa de runtime empieza vacía; `set_class` materializa las reglas de la clase
en los campos mutables del nodo y `clear_classes` reconstruye la base.

Precedencia por propiedad, de menor a mayor:

1. estilo compilado del nodo;
2. estilos de estado compilados (`:hover`, `:press`, `:focus`,
   `:focus-visible`, `:focus-within`, `:disabled`), con la prioridad de
   siempre;
3. reglas de las clases activas;
4. overrides inline del host (`wn_node_set_color/background/font_*` y las
   geometrías `wn_node_set_size/position`).

Orden de las clases: `(specificity, índice en RULES)`. `RULES` está ordenada
por `class_id` creciente (orden estable), así que dentro de una clase se
respeta el orden de aparición y, entre clases con la misma especificidad, decide
el orden del array (que es el orden alfabético de los nombres, porque el
compilador asigna los ids por nombre). El formato no guarda el orden global del
stylesheet; esta es la única fuente de orden que v8 conserva. `!important` se
evalúa por propiedad: gana a cualquier declaración normal de esa propiedad y,
entre dos `!important`, la que aparece después.

### Resolución de valores

- `em` se resuelve contra el font-size del nodo (en `font-size`, contra el del
  padre), `rem` contra el font-size del nodo raíz, `vh`/`vw` contra el
  viewport.
- `%` de `width`/`height` usa el carril de porcentaje del motor
  (`width_pct`/`height_pct`, resuelto por layout contra el bloque
  contenedor). El resto de `%` (márgenes, padding, gaps, insets, radios,
  flex-basis, font-size) se resuelve a px contra el content box del padre; un
  nodo `absolute`/`fixed` usa el ancestro posicionado o el viewport.
- `auto`: márgenes activan el bit `margin_auto`; `width`/`height` y
  `flex-basis` pasan a `-1`; los insets limpian el lado; `z-index` pasa a
  `INT32_MIN`; `grid-auto-rows` a `-1`. `normal` (`line-height`) pasa a 0.
- `currentColor` usa el color de texto efectivo del nodo (inline > clase >
  estado > base). Un `line-height` sin unidad se multiplica por el font-size.
- El nodo tiene un único borde y un único radio (modelo del blob): las cuatro
  caras se combinan al máximo ancho visible y el primer color visible; un
  `border-style: solid` sin ancho usa 3 px, como la cascada.
- Un text run generado hereda del dueño color, font-size, font-family,
  font-weight, line-height y text-align; `text-overflow: ellipsis` se
  propaga al run sólo si el dueño queda con `overflow: hidden`, como en el
  compilador. Los descendientes elemento **no** heredan una clase de runtime.
- Valores de enum desconocidos o fuera de rango ya los rechaza el loader
  (`WN_BLOB_ERROR_RULES`); el runtime nunca aplica un valor fuera de contrato.

### Clasificación de dirty

- **Sólo pintura** (sin `needs_layout`): `background`, `color`, colores de
  borde y sombra, `border-radius`, offset/blur/spread de sombra,
  `object-fit`, `text-align` y `text-overflow`.
- **Relayout**: `width`/`height`, márgenes, padding, anchos/estilos de borde,
  `gap`/`row-gap`/`column-gap`, `display`, propiedades flex,
  `overflow`, `line-height`, `box-sizing`, `flex-grow/shrink/basis`,
  `font-size`/`font-weight`/`font-family`, `z-index`, insets, grid y
  `opacity` (los grupos se construyen en el pase de layout).
- La decisión compara una proyección de los campos que afectan a layout antes y
  después del merge: alternar una clase de color con otra de tamaño activa no
  relayouta, y apagar la clase de tamaño sí.
- `wn_core_layout_passes()` cuenta los pases que ejecutan el constructor de la
  display list y el `ensure_layout_for_hit`; es el contador que usa el test.

### Coste medido

En el fixture de 3 nodos del test (D3D11, Release, esta máquina):

| Medida | Valor |
|---|---|
| 10.000 alternancias de una clase de color (mediana) | 0,40 µs |
| 10.000 alternancias (peor caso observado) | 3,5–8,0 µs (ruido de planificación) |
| Un layout tras activar una clase de tamaño | 0,003–0,006 ms |

No hay asignación por alternancia: el scratch de orden de reglas vive en el
core y sólo la primera clase de un nodo dinámico toma una instantánea base.

### Lo que el paso 2 no hace

- **Tokens en runtime**: `TOKENS` se valida y se guarda, pero no se expone ni
  se usa para resolver valores (el compilador ya sustituyó `var()`).
- Selectores de descendiente, `:has`, multi-clase, id o tag en runtime: v8
  sólo emite sujetos `.clase`; los demás ya los resolvió la cascada de
  compilación y no se re-evalúan.
- Estado `data-*`: sigue siendo azúcar de compilación, no una capa de runtime.
- `display: none | inline`: el loader los acepta (son valores CSS válidos),
  pero el nodo no existe en el DOM compilado o no tiene representación en el
  modelo de nodo; no se aplican en runtime.
- Herencia de una clase de runtime hacia descendientes elemento, re-resolución
  de `em`/`rem` en nodos ya materializados cuando cambia el font-size del
  dueño o de la raíz, sombras con unidades relativas y radios por esquina.

## Qué necesita el paso 3 (tokens en runtime)

1. Exponer `TOKENS` (nombre -> valor ya sustituido) en la API de lectura.
2. Resolver `var(--x)` en runtime para las declaraciones que lleguen como
   token, o documentar que el formato siempre las sustituye en compilación.
3. Decidir si un cambio de token recalcula los nodos con clases activas y cómo
   se marca el dirty (misma clasificación que este paso).
4. Tests de contrato para tokens ausentes/duplicados y de aplicación.

## Medición (documento real de 1.693 nodos)

| Medida | v7 | v8 | Delta |
|---|---|---|---|
| Blob total | 677.072 B | 817.424 B | +140.352 B (+20,7 %) |
| `NODES` | 426.636 B | 521.444 B | +94.808 B (56 B/nodo) |
| `STRINGS` | 235.291 B | 239.725 B | +4.434 B (nombres de clase) |
| `CLASSES` | - | 3.392 B | +3.392 B |
| `RULES` | - | 37.672 B | +37.672 B |
| tabla de secciones | 144 B | 192 B | +48 B |

El coste dominante es la máscara fija por nodo (56 B). El criterio de diseño
era < 20 %; el documento queda en 20,7 %. Una lista dispersa por nodo lo
bajaría, pero el paso 1 exige máscara fija por nodo.
