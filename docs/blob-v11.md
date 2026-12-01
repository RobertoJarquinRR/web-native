# Blob v11: identidad dentro del blob (tren de formato)

> **Estado: tren abierto.** Este commit abre el tren de formato que aterrizará
> como blob v11. `main` sigue en 10 hasta el merge; la rama `format/v11`
> declara ya `WN_BLOB_VERSION 11`. Las features de formato del tren (grid,
> `@media`, …) pueden cambiar el layout y, por tanto, el `schema_id`, sin
> volver a mover la versión pública.

## Regla de versión

- `WN_BLOB_VERSION` es **11** en la rama del tren. `main` permanece en 10
  hasta que el tren cierre; el merge sube la versión pública una sola vez.
- El lector v11 sólo acepta `version == 11`. Un v10 se rechaza con
  `WN_BLOB_ERROR_VERSION_V10` ("recompile the document"), igual que un v9 con
  `WN_BLOB_ERROR_VERSION_V9`, un v8 con `WN_BLOB_ERROR_VERSION_V8` o un v7 con
  `WN_BLOB_ERROR_VERSION_V7`. No hay lector dual.
- Cualquier otra versión se rechaza con `WN_BLOB_ERROR_VERSION`.
- No cambia ningún número de ABI: `include/webnative.h` sólo actualiza
  `WN_BLOB_VERSION`; `WN_ABI_VERSION` sigue en 8.

## Cabecera de 52 bytes

Little-endian; los siete primeros escalares conservan sus offsets v10.

| Offset | Campo | Tipo | Notas |
|---:|---|---|---|
| 0 | `magic` | `u32` | `0x49554E57` (`WNUI`) |
| 4 | `version` | `u32` | 11 |
| 8 | `section_count` | `u32` | secciones en la tabla |
| 12 | `file_size` | `u32` | tamaño total; el loader lo exige exacto |
| 16 | `node_count` | `u32` | nodos del árbol (máx. 65536) |
| 20 | `viewport_width` | `u32` | px de referencia |
| 24 | `viewport_height` | `u32` | px de referencia |
| 28 | `schema_id` | `u8[16]` | hash canónico del formato |
| 44 | `build_id` | `u32` | commit corto del compilador; 0 = desconocido |
| 48 | `reserved` | `u32` | 0 |

La tabla de secciones empieza en 52; las secciones siguen alineadas a 8 bytes.
El registro de nodo sigue midiendo 404 bytes: este bump **no** cambia el layout
v10, sólo añade identidad a la cabecera.

## `schema_id`: hash de una descripción canónica

El id **no** se calcula del archivo que se está escribiendo. Se calcula de una
descripción textual canónica del formato:

- versión, tamaño de cabecera y layout de cada campo de la cabecera;
- tamaño y layout de campo de cada registro on-disk (`node`, `box`, `fill`,
  `stop`, `input`, `state_record`, `state_style`, `text_extras`, `media`,
  `class`, `rule`, `rule_decl`, `rules_header`, `token`, `section_entry`);
- ids, nombres y **orden** de las secciones.

La descripción vive una sola vez en el compilador,
`src/frontend/src/emit/format.rs`: el escritor lee de ahí los tamaños, los ids y
el orden de secciones, y el cálculo del id recorre las mismas tablas. El
runtime deriva su copia de los `sizeof`/`offsetof` de sus structs en
`src/runtime/document/wn_blob_format.c`; si las dos derivaciones no coinciden,
el suite `blob` falla al cargar un documento recién emitido.

El hash son dos carriles FNV-1a 64 (base distinta) concatenados en
little-endian: 16 bytes. Es una etiqueta de identidad, no una primitiva de
seguridad.

Propiedades que fijan los tests:

- dos compilaciones del mismo árbol producen el mismo `schema_id` (y el mismo
  blob, porque `build_id` es 0 por defecto);
- dos documentos distintos del mismo build comparten `schema_id`: describe el
  formato, no el contenido;
- cambiar el tamaño de un registro, un campo, un id de sección o el orden de
  secciones cambia el `schema_id`.

## `build_id`: commit del compilador

`build_id` son los primeros 32 bits (8 dígitos hex) de `WN_BUILD_COMMIT`, la
variable que fija el empaquetado de release. Sin la variable el compilador
escribe 0 ("desconocido"), de modo que los blobs canónicos y sus hashes
fijados son reproducibles en cualquier checkout. El runtime **no** valida
`build_id`: dos builds del mismo formato se aceptan aunque el commit difiera.

## Error de schema

Con la versión correcta pero un `schema_id` distinto, el lector rechaza el
documento con `WN_BLOB_ERROR_SCHEMA` y este mensaje (ids en hex, 32
caracteres):

```
wn_document_load_blob: <origen>: blob schema <id-del-documento> (build <build_id>) does not match this build's schema <id-del-lector>; the document was compiled with a different build of the same format (blob version 11)
```

La cabecera corrupta o truncada sigue fallando como antes (`too small`,
`inconsistent header`, `bad magic`, versión tipada). El dump cambia su cadena a
`format=wnui/11`; su texto sigue sin ser contrato.

## Qué debe hacer una feature del tren (grid, `@media`, …)

- **Añadir, no reordenar.** Una sección nueva usa el siguiente id libre (12,
  13, …) y se **añade al final** de `SECTIONS` en `format.rs` y en
  `wn_blob_format.c`. No se renumeran ni se reutilizan ids existentes.
- **No tocar los registros ajenos.** Los campos nuevos de un nodo se añaden al
  final del registro; las secciones nuevas no reescriben el layout de
  `node`, `rules` ni `tokens`. Así el diff de la descripción canónica es
  aditivo y se revisa de un vistazo.
- **Actualizar las dos tablas en el mismo commit.** `format.rs` y
  `wn_blob_format.c` describen el mismo layout; el suite `blob` es el gate.
- **Esperar un `schema_id` nuevo.** Cualquier sección o campo nuevo cambia el
  hash completo una vez. Los blobs emitidos antes de esa feature (misma
  versión 11) se rechazan con el error de schema, que es exactamente el
  comportamiento buscado durante el tren: distinguir builds sin mover la
  versión pública.
- **No subir la versión.** `WN_BLOB_VERSION` sólo se mueve al cerrar el tren.
  Los hashes fijados, el golden del dump y la documentación se actualizan con
  cada cambio de layout, no con cada feature.
