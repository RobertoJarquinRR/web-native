# Blob v8: modelo de clases

> **Estado: paso 1 (formato).** El compilador emite las tres secciones nuevas y
> el runtime las valida, las guarda y las expone en modo lectura. **Nada de
> esto se aplica todavía al renderizado**: el estilo de cada nodo sigue siendo
> exactamente el que compiló la cascada. No hay `set_class` ni setters inertes.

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
- `min/max-width/height` (el blob de nodo no las tiene);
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
- v8 todavía no las aplica al renderizado (fase 2/4 del plan).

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
- En memoria, `UiNode.class_mask[14]` (`uint32_t`) se copia tal cual. Nada la
  lee todavía.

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
- **No hay `set_class`**: un setter inerte es exactamente el defecto que esta
  ola elimina.

## Qué necesita el paso 2 (aplicar la cascada)

1. Un punto de entrada `wn_node_set_class` que actualice la máscara del nodo
   (core) y marque `dirty`.
2. Reunir las reglas de las clases activas desde `document->class_rules` /
   `class_decls`, ordenarlas por `(specificity, orden)` y aplicar sólo las
   propiedades afectadas (delta).
3. Resolver en runtime las unidades relativas con el font-size del nodo, el
   font-size de `html` y el viewport; `currentColor` contra el color del nodo;
   `auto`/`normal` según la propiedad.
4. Decidir `needs_layout` por propiedad (color no invalida layout; tamaño,
   gap, borde y peso sí) y respetar los overrides inline del host.
5. Un test de contrato para ids/errores/invalidación y otro de estilo aplicado.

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
