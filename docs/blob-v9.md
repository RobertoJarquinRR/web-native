# Blob v9: restricciones min/max por nodo

> **Histórico.** Un lector v10 rechaza un blob v9 con
> `WN_BLOB_ERROR_VERSION_V9`; el formato vigente es
> [`blob-v10.md`](blob-v10.md).
>
> **Estado: ola 1 de layout.** El frontend ya parseaba y resolvía
> `min-width`, `min-height`, `max-width` y `max-height`; v9 los escribe en el
> registro de nodo y el runtime los aplica en layout. El resto del formato es
> v8 sin cambios: las secciones `CLASSES`, `RULES` y `TOKENS`, la máscara de
> clases y la semántica de cascada descritas en [`blob-v8.md`](blob-v8.md)
> siguen vigentes.

## Regla de versión

- `WN_BLOB_VERSION` es **9**. El lector v9 sólo acepta `version == 9`.
- Un blob **v8** se rechaza con el error tipado
  `WN_BLOB_ERROR_VERSION_V8` (mensaje "recompile the document"), igual que un
  v7 con `WN_BLOB_ERROR_VERSION_V7`. No hay lector dual.
- Cualquier otra versión se rechaza con `WN_BLOB_ERROR_VERSION`.
- No cambia ningún número de ABI: `include/webnative.h` no se toca.

## Registro de nodo

`WnBlobNode` crece **308 -> 372 bytes**. Los 64 bytes nuevos van al final,
después de `class_mask`, de modo que todos los offsets v8 (incluido
`NODE_BACKGROUND_OFFSET = 72`) y la máscara de clases no se mueven:

| Campo | Bytes | Orden |
|---|---:|---|
| `min_width` | 16 | 1 |
| `max_width` | 16 | 2 |
| `min_height` | 16 | 3 |
| `max_height` | 16 | 4 |

Cada caja es `WnBlobBoxLength` (16 bytes, alineada a 4, sin punteros):

```c
typedef struct {
    float value;      /* px resuelto en compilación (carril de reserva) */
    float pct;        /* número de porcentaje 0..100; 0 = sin porcentaje */
    float rel_value;  /* valor numérico en la unidad relativa */
    uint8_t rel_unit; /* 0 none, 1 em, 2 rem, 3 vh, 4 vw */
    uint8_t flags;    /* bit 0 = declarada; bits 1..7 reservados (0) */
    uint16_t reserved;/* 0 */
} WnBlobBoxLength;
```

- `flags == 0` es la caja no declarada: los demás campos deben ser cero. Es el
  valor inicial de CSS para `min-*` (`auto`) y `max-*` (`none`).
- Una caja declarada usa **un solo carril**:
  - `rel_unit != 0`: `rel_value` es el número declarado y `value` el px que
    resolvió la cascada (reserva para bases no disponibles).
  - `rel_unit == 0 && pct != 0`: porcentaje; `value` queda a 0.
  - ni relativo ni porcentaje: `value` es el px declarado.
- `pct` y `rel_unit` no pueden coexistir. `value`, `pct` y `rel_value` deben
  ser finitos y no negativos.
- El compilador no hornea `%`, `em`, `rem`, `vh` ni `vw` en el carril
  relativo: el runtime los resuelve con las mismas bases que la cascada.

### Validación del loader

Para cada nodo, el lector v9 rechaza el documento (sin construir el core) si:

- `flags` tiene bits fuera de `0x01` o `reserved != 0`;
- una caja no declarada lleva `value`, `pct`, `rel_value` o `rel_unit`
  distintos de cero;
- `rel_unit > 4`;
- `pct` y `rel_unit` están ambos activos;
- `value`, `pct` o `rel_value` es NaN/infinito o negativo.

El error de una caja corrupta es de mensaje (`wn_set_error`); el de una versión
v8 es tipado (`WN_BLOB_ERROR_VERSION_V8`). La prueba de contrato vive en
`src/runtime/tests/blob/blob_test.c`.

## Layout

- `min-*` gana cuando `min > max` (se aplica `max` y después `min`).
- `%` se resuelve contra el **content box** del bloque contenedor. Un
  porcentaje de altura con contenedor de altura indefinida es inerte.
- `em` usa el font-size del nodo, `rem` el del nodo raíz y `vh`/`vw` el
  viewport, igual que la cascada.
- Las cajas son *border-box* cuando `box-sizing: border-box` (el modelo del
  motor): `min/max` se suman con `WN_DECL_W/H` como `width`/`height`.
- El clamp se aplica al tamaño usado del nodo, nunca al bloque contenedor:
  un hijo con `min-width` mayor que su padre desborda; el padre conserva su
  tamaño.
- En flex, el *flex base size* se mide sin clamp; el tamaño hipotético se
  clampea y, si viola el mínimo/máximo, se congela y el espacio libre restante
  se reparte entre los demás ítems (Flexbox §9.7). El estiramiento de cross se
  clampea igualmente.
- En block, el clamp se aplica al ancho/alto usados; `min-height` actúa de
  suelo del alto automático.
- En absolutos, el ancho usado se clampea antes de resolver un anclaje
  `right`/`bottom`, y el alto automático antes de colocarlo.

## Coste

Cada nodo añade 64 bytes fijos. En el documento canónico de 1.693 nodos eso son
108.352 B más de sección `NODES` respecto a v8; el resto de secciones no
cambia. La decisión es la misma que la máscara de clases: tamaño fijo por nodo,
sin listas dispersas ni punteros.
