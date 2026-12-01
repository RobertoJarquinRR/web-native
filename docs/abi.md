# ABI C v8

Referencia de la superficie pública. El contrato compilable y comentado está
en `include/webnative.h` y `include/webnative_media.h`; este documento explica
uso y límites.

## Principios

1. **C ABI pura**: `extern "C"`, sin name mangling, sin tipos de C++/Rust/.NET.
2. **Handles opacos**: `wn_app*`, `wn_view*`, `wn_node_id`; el host no ve structs internos.
3. **Sin GPU en la ABI**: no se expone D3D11, wgpu, D3D12, Vulkan ni Metal.
4. **UTF-8** en todas las strings.
5. **Single-threaded UI**: todas las llamadas y callbacks en el hilo de UI.
6. **Strings copiadas** por el engine; el caller conserva ownership.
7. **Sin excepciones**: todo devuelve `wn_status`; error legible en `wn_last_error`.
8. **Versionado**: `WN_ABI_VERSION` + `wn_version()`; breaking bump de major.
   v2 (wheel), v3 (UI dinámica), v4 (text input), v5 (identidad de nodos),
   v6 (estado, lecturas, eventos, timer, ownership), v7 (bits de foco y
   deshabilitado, eventos de composición IME, overrides de layout y de estilo
   en runtime) y **v8** (`<video>`, registro de proveedores de media y familia
   de eventos de media) son aditivas. v8 no cambia el tamaño ni el layout de
   ningún struct de v7; añade `include/webnative_media.h`
   (`WN_MEDIA_ABI_VERSION 1`).

## Superficie v8

### Común

| Función | Uso |
|---|---|
| `wn_version()` | versión legible |
| `wn_abi_version()` | `WN_ABI_VERSION` (8) |
| `wn_last_error()` | último error del hilo |

### Documentos

| Función | Uso |
|---|---|
| `wn_document_load_blob(path)` | carga un `.wnui`; `NULL` si falla |
| `wn_document_destroy(doc)` | suelta el mapeo del documento |
| `wn_app_load_document(app, path)` | carga el blob en una app viva |

El documento mapea el archivo en solo lectura y vive hasta `destroy`. La app
libera el core anterior, conserva el renderer y devuelve `WN_ERR_IO` si el
blob falta o está corrupto.

### Standalone (`wn_app_*`)

| Función | Uso |
|---|---|
| `wn_app_create(config)` | crea la app (ventana + loop propios) |
| `wn_app_load(html, base_url, css)` | copia HTML/CSS; renderiza el árbol compilado (sin parser runtime) |
| `wn_app_set_text(id, text)` | cambia el texto de un nodo por nombre (legacy) |
| `wn_app_set_class(id, class, on)` | añade/quita una clase por nombre (legacy) |
| `wn_app_on_event(cb, userdata)` | registra callback |
| `wn_app_run()` | corre hasta cerrar; devuelve exit code |
| `wn_app_destroy()` | libera |

### Embedded (`wn_view_*`)

| Función | Uso |
|---|---|
| `wn_view_create(hwnd, w, h, flags)` | adjunta la vista a una ventana existente |
| `wn_view_load(html, base_url, css)` | carga el documento compilado |
| `wn_view_resize(w, h, dpi)` | cambia tamaño/DPI |
| `wn_view_event(event)` | reenvía un evento del host |
| `wn_view_render()` | renderiza y presenta un frame |
| `wn_view_on_event(cb, userdata)` | callback de eventos |
| `wn_view_destroy()` | libera |

### UI dinámica (v3)

`wn_node_id` es un `uint64_t` opaco; `WN_NODE_INVALID` es 0. Dentro lleva la
generación del slot y el índice (`(gen << 32) | (index + 1)`), así que un handle
guardado tras eliminar el nodo se rechaza en vez de apuntar al siguiente
inquilino del slot. No persists handles entre documentos ni tras
`wn_app_destroy`.

| Función | Uso |
|---|---|
| `wn_app_root(app)` | root del documento compilado |
| `wn_app_find(app, name)` | resuelve un nombre compilado (`body.root/div.card`) |
| `wn_app_node_count(app)` | nodos vivos (diagnóstico) |
| `wn_node_set_visible(app, node, visible)` | oculta/muestra el subárbol; fuera de layout, paint y hit test |
| `wn_node_set_image(app, node, path)` | reemplaza el `src` de una imagen; reutiliza la cache |
| `wn_node_set_text(app, node, utf8)` | cambia texto; se shapea y rasteriza en runtime |
| `wn_node_clone(app, template, parent)` | clona un subárbol y lo añade como último hijo |
| `wn_node_remove(app, node)` | elimina el nodo y su subárbol |
| `wn_node_clear_children(app, node)` | elimina todos los hijos |
| `wn_node_append(app, parent, child)` | reparenta un nodo como último hijo |

Toda mutación marca el core dirty: el siguiente frame re-layouta, recorta y
pinta. No hay `commit` separado.

### Layout en runtime (v7 aditivo)

| Función | Uso |
|---|---|
| `wn_node_set_size(app, node, width, height)` | fija el ancho/alto CSS del nodo en px; `WN_AUTO` restaura el valor compilado |
| `wn_node_set_size_pct(app, node, width_pct, height_pct)` | fija el ancho/alto en porcentaje (100 = toda la base); `WN_AUTO` por eje restaura el par compilado. Aditivo v8 |
| `wn_node_set_position(app, node, x, y)` | fija `left`/`top` en px de un nodo posicionado; `WN_AUTO` restaura el par compilado |

- `WN_AUTO` es `-1.0e6f`, fuera de cualquier coordenada real. En tamaño,
  cualquier valor negativo (incluido `WN_AUTO`) restaura el eje compilado,
  incluido un porcentaje compilado. Los tamaños explícitos deben ser finitos y
  `>= 0`; `0` es válido y colapsa la caja.
- El tamaño usa el mismo box que CSS: respeta `box-sizing`, padding y márgenes
  compilados. No cambia `position`, `display` ni el tipo de nodo.
- `set_size_pct` resuelve el porcentaje contra la misma base que un `width: %`
  compilado (el content box del containing block) y layout lo vuelve a resolver
  en cada pase, así que un resize no necesita llamada del host. `0` es legal y
  deja el eje a tamaño cero; los valores `> 100` también, porque CSS no recorta
  porcentajes. Un porcentaje negativo distinto de `WN_AUTO`, `NaN` o infinito
  devuelve `WN_ERR_INVALID_ARGUMENT` sin tocar la geometría, y `WN_AUTO` restaura
  solo ese eje (para soltar ambos, `wn_node_set_size(WN_AUTO, WN_AUTO)`).
- `set_position` exige un nodo posicionado (`relative`, `absolute`, `fixed` o
  `sticky`). `x`/`y` se resuelven contra el containing block que ya tenga el
  nodo; en cada eje el lado opuesto (`right`/`bottom`) se limpia, igual que una
  declaración CSS `left`/`top`. En `sticky` esos mismos campos conservan su
  significado CSS (el umbral de pin de ese eje). `WN_AUTO` por eje restaura el
  par izquierda/derecha o arriba/abajo compilado, incluidos sus bits de
  porcentaje. Un nodo `static` devuelve `WN_ERR_INVALID_ARGUMENT`.
- Ambas llamadas marcan layout y pintura sucios: el siguiente
  frame/`wn_view_render` re-layouta y reconstruye la display list. El `.wnui`
  en disco no se toca; el override vive en el core vivo y desaparece al cargar
  otro documento o al eliminar el nodo. Los clones guardan su propia geometría
  base, así que `WN_AUTO` restaura la del template clonado, no la del original.
- Handle muerto, app nula, nodo `static` para posición, `NaN`, infinito o
  tamaño explícito negativo devuelven `WN_ERR_INVALID_ARGUMENT` sin cambiar
  nada. No hay parser CSS: solo se transportan estos dos campos.

### Estilos en runtime (v7 aditivo)

| Función | Uso |
|---|---|
| `wn_node_set_color(app, node, argb)` | color de texto (0xAARRGGBB); hereda al subárbol |
| `wn_node_set_background(app, node, argb)` | fondo de la caja; no hereda |
| `wn_node_set_font_family(app, node, family)` | familia de fuente; `NULL` restaura la compilada |
| `wn_node_set_font_size(app, node, size)` | tamaño px (1..1024); `WN_AUTO` restaura |
| `wn_node_set_font_weight(app, node, weight)` | peso 100..900; `0` restaura |
| `wn_node_reset_style(app, node, fields)` | limpia los campos `WN_STYLE_*` del nodo |
| `wn_app_set_font_family(app, family, recursive)` | capa de tipografía de toda la app; `NULL` restaura |

Máscara de `wn_node_reset_style`: `WN_STYLE_TEXT_COLOR` 0x01,
`WN_STYLE_BACKGROUND` 0x02, `WN_STYLE_FONT_FAMILY` 0x04,
`WN_STYLE_FONT_SIZE` 0x08, `WN_STYLE_FONT_WEIGHT` 0x10; `WN_STYLE_ALL` 0x1F.

- Son overrides **de runtime**: no tocan el `.wnui`, no hay parser CSS y
  desaparecen al reemplazar el documento o eliminar el nodo. La prioridad es la
  de un estilo inline: ganan a la base compilada y a los estilos de estado
  (hover/press/focus/disabled) del nodo.
- `color` y las tres propiedades de fuente **heredan** por el subárbol: un nodo
  usa el override propio más cercano o el del ancestro más cercano; si no hay
  ninguno, usa el valor compilado. Así, pintar un contenedor de tabs/nav colorea
  también sus runs de texto generados. `background` es solo del nodo.
- `wn_node_set_font_size` acepta `WN_AUTO` y `wn_node_set_font_weight` acepta
  `0` como "restaura el compilado"; en familia, `NULL` es el equivalente. Un
  `wn_node_reset_style` limpia solo el nodo: un campo heredado vuelve al
  ancestro que aún lo defina, o al valor compilado si no queda ninguno.
- La familia se copia (UTF-8, no vacía, < 96 bytes, sin caracteres de control).
  Una familia no instalada sigue el fallback normal del backend de texto, igual
  que una pila compilada; no se valida contra las fuentes instaladas.
- Los cambios de fuente marcan layout y pintura sucios y re-miden/shapean en el
  siguiente frame; los colores solo marcan pintura. Los clones copian el
  override y su base compilada, así que `reset` en un clon restaura la
  geometría/métricas del template clonado.
- `wn_app_set_font_family` es la entrada del ajuste de tipografía del usuario.
  Con `recursive != 0` escribe la familia en el root y en todos los
  descendientes vivos (gana a overrides por nodo); con `recursive == 0` solo en
  el root y los descendientes la heredan salvo que tengan su propio override.
  `NULL` borra los overrides de familia (de todo el árbol si es recursivo) y
  restaura las familias compiladas. No cambia el tamaño ni el peso global.
- Handles muertos, app nula, familia vacía/demasiado larga/con controles, tamaño
  no finito o fuera de 1..1024, peso fuera de 100..900 y máscara de reset cero o
  con bits desconocidos devuelven `WN_ERR_INVALID_ARGUMENT` sin cambiar nada. Un
  color ARGB no tiene representación inválida: el rechazo es por app/handle.

### Media y `<video>` (v8)

`<video>` es un elemento de primera clase: `kind = 6` más la sección
`media` que nació en blob v7 (el documento va por v10 y la sección no cambió)
opcional 7. El documento declara intención (`src`, `poster`, `controls`,
`autoplay`, `loop`, `muted`, `preload`); el estado de reproducción vive en el
core, nunca en el `.wnui`.

| Función | Uso |
|---|---|
| `wn_app_register_media_provider(app, ops, context, priority)` | registra un proveedor en la vista/app |
| `wn_app_unregister_media_provider(app, ops, context)` | elimina un registro explícito; `media_null` no se puede quitar |
| `wn_app_load_media_provider(app, dll)` | carga un plugin `wn_media_provider_query` por allowlist de host |
| `wn_view_register_media_provider` / `wn_view_unregister_media_provider` / `wn_view_load_media_provider` | la misma superficie en una vista embedded |
| `wn_app_on_media_event(app, cb, userdata)` / `wn_view_on_media_event` | eventos de media en el hilo de UI |
| `wn_node_media_open/play/pause/seek` | control por nodo `kind == 6` |
| `wn_node_media_set_volume/set_muted/set_loop/set_source` | estado de runtime; no toca el blob |
| `wn_node_media_get_state(app, node, &info)` | lectura copiada, nunca bloquea |
| `wn_node_media_add_subtitle/clear_subtitles/subtitle_count/subtitle_selected` | **E7b** pistas SRT/WebVTT que añade el host en runtime (sin `<track>` ni blob); aditivo en ABI v8 |
| `wn_node_media_select_subtitle/set_subtitle_delay` | selección (`-1` apaga) y desplazamiento en la búsqueda; ya no devuelven `WN_ERR_UNSUPPORTED` |
| `wn_media_snapshot_file(path, us, w, h, &frame)` | **E5a.2** extrae un frame BGRA8 de un fichero local sin sesión ni worker; devuelve `wn_status` y el detalle tipado en `wn_last_error()` |

Cadena de proveedores:

- Orden descendente de `priority`; empate por orden de registro. `media_null`
  (prioridad 0) es siempre el último, no es removible y nunca acierta.
- El handshake de `include/webnative_media.h` exige `struct_size` que cubra
  `receive_audio`, `abi_version == WN_MEDIA_ABI_VERSION`, `name` no vacío y
  `caps`/`open`/`close`/`destroy` no nulos.
- Un build sin proveedor real es válido: `media_null` produce
  `WN_MEDIA_UNSUPPORTED_CONTAINER` y el nodo pinta póster o placeholder. No hay
  crash ni `NULL` sin explicación.

Eventos de media (familia separada de `wn_event`):

```c
typedef struct wn_media_event {
    uint32_t struct_size;
    uint32_t type;          // WN_MEDIA_EVENT_*
    wn_node_id node;
    int32_t state;          // WN_MEDIA_STATE_*
    int32_t error;          // wn_media_status
    int64_t position_us;
    int64_t duration_us;
    const char *detail;     // válido solo durante el callback
} wn_media_event;
```

Se entregan en el hilo de UI desde `wn_view_render`/`wn_view_tick`. `detail` es
propiedad del motor y solo vive durante el callback.

`wn_node_media_get_state` devuelve `wn_media_state_info` (tamaño 48): `state`,
`error`, `position_us`, `duration_us`, `stream_flags`, `volume`, `muted`,
`loop`. Sin proveedor real el estado es `IDLE` antes de `open` y `ERROR` con
`WN_MEDIA_UNSUPPORTED_CONTAINER` después; `open` devuelve `WN_OK` (la petición
se aceptó) y el fallo llega como `WN_MEDIA_EVENT_ERROR`; `play` sobre `ERROR`
devuelve `WN_ERR_STATE` y `set_source` vuelve a `IDLE`. Un nodo con `src = 0`
(host-bound player) devuelve `WN_ERR_STATE` en `open` hasta que el host llame
`set_source`.

**Snapshot E5a.2:** `wn_media_snapshot_file()` es aditivo en v8 y no cambia
ningún struct ni la vtable de proveedor (`WN_MEDIA_ABI_VERSION 1`). Es local
(sin `://`), no crea nodo, sesión, worker ni reloj, y puede llamarse desde un
hilo de fondo. Escala dentro de `max_width × max_height` conservando aspecto y
sin ampliar (`0` = sin límite en ese eje); devuelve un `wn_video_frame` BGRA8
con un lease que se libera exactamente una vez. Como el retorno es `wn_status`,
el error tipado del proveedor queda en `wn_last_error()` (por ejemplo
`WN_MEDIA_UNSUPPORTED_CONTAINER`, `WN_MEDIA_CORRUPT`). Sin Media Foundation el
símbolo existe y devuelve `WN_ERR_UNSUPPORTED`. Detalle y medidas en
`docs/media-thumbnails.md`.

**Fase actual (E5a.1 + E5a.2):** el elemento, el blob, el registro,
`media_null`, el driver de sesión inline y worker, los eventos, el proveedor
sintético de test, el sink D3D11 (RGBA/BGRA con anillo de texturas), el
proveedor real Media Foundation H.264 y el snapshot one-shot están
implementados. **No hay sink de audio, reloj A/V con audio, subtítulos,
NV12/P010, FFmpeg ni UI de reproducción**; las funciones de subtítulos siguen
devolviendo `WN_ERR_UNSUPPORTED`. La ABI sigue en v8 y
`WN_MEDIA_ABI_VERSION 1`. El detalle de fases está en `docs/media-v1.md`.

### Text input (v4)

| Función | Uso |
|---|---|
| `WN_EVENT_INPUT` | el valor del input cambió por una acción del usuario |
| `wn_node_set_value(app, node, utf8)` | valor programático; caret al final; **no** emite evento |
| `wn_node_get_value(app, node)` | string del engine, válido hasta la próxima llamada en el hilo |

- UTF-8 de una línea (cursor y selección por codepoint); caracteres de control
  fuera de rango devuelven
  `WN_ERR_UNSUPPORTED`.
- `max_length` compilado (o 255) se aplica a type/paste/set.
- El input debe ser un nodo `kind:"input"` compilado (o un clon).
- El evento se emite en typing, Backspace/Delete y paste/cut; no en mover el
  caret, foco/blur ni `set_value`.
- `get_value` es propiedad del engine; cópialo dentro del callback.

### Composición IME (v7)

| Evento | Payload |
|---|---|
| `WN_EVENT_IME_START` | sin texto; `node` = input enfocado |
| `WN_EVENT_IME_COMPOSITION` | `target_id` = composición UTF-8; `key` = cursor (codepoints) dentro de ella |
| `WN_EVENT_IME_COMMIT` | `target_id` = texto final; se inserta **una vez** |
| `WN_EVENT_IME_CANCEL` | sin texto; descarta la composición |

- `wn_event` **no cambia de layout**: para estos cuatro tipos `target_id` lleva
  el payload UTF-8 (válido solo durante el callback; el engine lo copia antes de
  devolver), `key` el cursor de la composición, `x/y/width/height` el rect del
  caret en píxeles de vista y `node` el handle del input enfocado.
- Mientras hay composición, el valor **no** cambia y las teclas normales se
  suprimen; Escape cancela la composición y conserva el foco. El caret, la
  selección y el scroll son los del editor de una línea.
- `COMMIT` sustituye la selección y inserta el texto una sola vez al soltar el
  IME. Si el host reenvía además el `WM_CHAR`/`WN_EVENT_CHAR` final con el mismo
  texto, el core lo descarta (no hay doble inserción). Un `COMMIT` vacío o uno
  que llega sin composición activa no inserta nada.
- Escape cancela la composición y avisa al backend con `wn_ime_ops.cancel`
  (`ImmNotifyIME(CPS_CANCEL)` en Win32); el foco se conserva.
- Un input `WN_STATE_DISABLED` (o dentro de un subárbol deshabilitado) rechaza
  `START`/`COMPOSITION`/`COMMIT` con `-1` aunque un foco se haya colado.
- El host de `wn_app` instala IMM32 y emite estos eventos desde
  `WM_IME_STARTCOMPOSITION/COMPOSITION/ENDCOMPOSITION` (más `WM_IME_CHAR`); un
  host embedded puede reenviarlos por `wn_view_event` y, si compila el runtime,
  instalar su propio backend con la superficie interna
  `wn_view_set_ime`/`wn_ime_ops`. El backend vive en el `wn_view`, así que
  `wn_view_replace_document`/`wn_app_load_document` lo reinstala en el core
  nuevo y conserva el foco por nombre. `runtime_r2.exe` no es esa ruta: tiene su
  propio `WndProc` sin IME; el smoke manual son `standalone`/`embedded` o
  `examples/input.c`. TSF y la composición multilínea/por segmentos quedan fuera
  de v7.
- CJK: el motor no tiene fallback de fuentes. Sin una familia CJK instalada
  (Segoe UI no la tiene) los glifos salen como glifo 0; declara
  `Yu Gothic UI`/`Microsoft YaHei`/`Malgun Gothic` en `font-family`.

### Identidad y navegación (v5)

- `wn_node_id` es opaco y empaqueta una **generación** por slot: un handle que
  sobrevive a `wn_node_remove` (o a la retirada de un ancestro) deja de resolver.
  Las llamadas `wn_node_*` lo rechazan, la navegación devuelve
  `WN_NODE_INVALID` y los eventos nunca lo reportan.
- `wn_event.node` lleva el handle estable del target, así que los clones son
  direccionables aunque no tengan nombre.
- `wn_node_parent`, `wn_node_first_child` y `wn_node_next_sibling` recorren el
  árbol vivo en O(1) por arista; `parent` de la raíz y `next_sibling` del último
  hijo devuelven `WN_NODE_INVALID`.
- La búsqueda por nombre solo resuelve nodos compilados; los clones se alcanzan
  por handle o por navegación.

### Estado por nodo (v6, bits v7)

| Función | Uso |
|---|---|
| `wn_node_set_state(app, node, mask, enabled)` | enciende/apaga `WN_STATE_HOVER/PRESS/SELECTED/FOCUSED/DISABLED/FOCUS_VISIBLE`; rechaza `FOCUS_WITHIN` (derivado, sólo lectura) |
| `wn_node_get_state(app, node)` | máscara activa (incluye `FOCUS_WITHIN` derivado); 0 si el handle está muerto |

- `selected` y `focused` son por nodo: el host puede marcar varios nodos.
  Hover y press siguen siendo exclusivos (un cursor).
- **v7:** `WN_STATE_FOCUSED` (0x08) y `WN_STATE_DISABLED` (0x10) son aditivos.
  `wn_app_focus_input`/`wn_app_blur_input` encienden/apagan el bit de foco en el
  input; el host puede marcar cualquier nodo con `set_state`.
- **v7 aditivo:** `WN_STATE_FOCUS_VISIBLE` (0x20) distingue foco de
  teclado/programático del foco por puntero. El host marca teclado pasando
  `FOCUSED | FOCUS_VISIBLE` (get_state devuelve 0x28); un click deja sólo
  `FOCUSED`. El foco programático de un input (`wn_app_focus_input`) enciende
  ambos; el click en un input limpia `FOCUS_VISIBLE`.
  `WN_STATE_FOCUS_WITHIN` (0x40) es **derivado y de sólo lectura para el host**:
  el core lo enciende en el nodo enfocado y todos sus ancestros y lo recalcula
  al cambiar el foco, deshabilitar un subárbol o quitar/reinsertar nodos.
  `wn_node_set_state`/`wn_view_set_state` rechazan una máscara que lo incluya
  con `WN_ERR_INVALID_ARGUMENT`; los fixtures usan el hook interno
  `wn_core_force_state_mask`. La prioridad de pintado por campo es
  `focus-visible > focus > focus-within` (con `disabled > press > hover` por
  encima y `base` debajo).
- Un nodo deshabilitado (o dentro de un subárbol deshabilitado) es **inerte** al
  puntero: no recibe hover, press ni selección, y no puede enfocarse. El blob
  v6 siembra el bit desde el atributo `disabled` de `button`/`input`; el host
  puede cambiarlo con `wn_node_set_state`. El
  hit-test de interacción lo omite; `wn_node_get_rect` y el hit-test de
  diagnóstico (`wn_core_node_at`) siguen viéndolo. Al habilitar `DISABLED` se
  limpian hover/press/focus del nodo **y de todo su subárbol**, y se hace blur
  del input enfocado dentro de él (caret, selección y edición se detienen); el
  path de tecla/char/paste también rechaza ediciones si el nodo o un ancestro
  está deshabilitado. Mientras un nodo está deshabilitado,
  `set_state(HOVER|PRESS|FOCUSED, enabled=1)` se rechaza (no-op); apagar bits
  siempre se permite.
- **Prioridad de color y peso** (por campo background/text/border/font-weight):
  `disabled > press > hover > focus-visible > focus > focus-within > base`.
  `selected` es el color base de la app: se ve si ningún estado superior define
  ese campo, así que `selected + hover` muestra hover. Los estilos CSS del blob
  v6 ganan a `data-hover`/`data-press`/`data-selected`; estos quedan como
  fallback. El `font-weight` de estado afecta layout/shaping/atlas, no sólo el
  color.
- El click de selección sigue reemplazando la selección para conservar el
  comportamiento y los píxeles de la v5.
- `wn_app_set_class` sigue siendo por nombre y solo para clases compiladas; no
  hay clases por handle. `"hover"`, `"press"`, `"selected"`, `"focus"` y
  `"disabled"` se interpretan como los bits de estado.

### Lecturas y navegación (v6)

| Función | Uso |
|---|---|
| `wn_node_get_text(app, node)` | texto efectivo (override o compilado); buffer del engine |
| `wn_node_get_rect(app, node, &rect)` | caja de borde en px de vista; fuerza layout si está sucio |
| `wn_node_scroll_into_view(app, node, margin)` | mueve el ancestro scrollable más cercano |
| `wn_app_focus_input(app, node)` | foco programático, caret al final, sin evento |
| `wn_app_blur_input(app)` | quita el foco; idempotente, sin evento |

- El buffer de `get_text` vale hasta la próxima llamada `webnative` en el hilo.
- `scroll_into_view` es vertical (el motor no tiene scroll horizontal), respeta
  el margen cuando cabe y no hace nada si el nodo ya es visible o no hay
  ancestro scrollable.
- `focus_input` solo acepta un `kind:"input"`; sincroniza el blink aunque se
  llame fuera de un evento.

### Timer (v6)

- `wn_app_set_tick_ms(app, ms)` arranca un timer Win32 que pide frame y marca el
  core sucio; `0` lo para. Convive con el timer interno del caret (ids
  distintos). El vídeo y las animaciones ya mantienen el bucle por sí mismos
  (`wants_frame`), así que el tick es un override del host, no un requisito.

### Imágenes (v6)

- `wn_node_set_image_size(app, node, w, h)` fija el tamaño intrínseco tras
  `set_image` (0,0 = desconocido); el layout y `object-fit` usan el nuevo ratio.
  Rechaza negativos, NaN e infinito.

### Documentos (v6)

- `wn_document_retain`/`wn_document_release`: refcount. `wn_document_destroy`
  suelta una referencia.
- `wn_core_create` retiene el documento y `wn_core_destroy` lo suelta; se puede
  destruir la referencia del caller justo después de crear el core sin UAF.
- `wn_view_replace_document` mantiene su propia referencia y suelta la anterior.

## Eventos

```c
typedef struct wn_event {
    wn_event_type type;
    const char *target_id;   // nombre del nodo o NULL; válido solo durante el callback
    float x, y;              // coordenadas de vista
    int32_t key;             // virtual key (Win32 VK en Windows)
    uint32_t codepoint;      // UTF-32 para WN_EVENT_CHAR
    int32_t width, height;   // resize
    uint32_t modifiers;      // WN_MOD_SHIFT/CTRL/ALT/META
    float delta_x, delta_y;  // wheel (v2); delta_x = rueda horizontal
    wn_node_id node;         // target estable (v5); WN_NODE_INVALID si no aplica
    uint8_t button;          // 0 ninguno, 1 izq, 2 der, 3 central (v6)
    uint8_t click_count;     // 1 normal, 2 doble clic (v6)
} wn_event;
```

- `target_id` solo es válido durante el callback.
- El host embedded decide cuándo llamar `wn_view_event` (su loop).
- El app standalone traduce Win32 → `wn_event` internamente.
- v2 añade `WN_EVENT_WHEEL`; el wheel-forward es `delta_y < 0`.
- v4 añade `WN_EVENT_INPUT = 11`.
- v5 añade `wn_event.node` (handle estable, también para clones).
- v6 añade `button` y `click_count`. El botón derecho/central reporta el nodo
  pero no pulsa ni selecciona; un `POINTER_UP` debe comprobar `button` (0 queda
  reservado para eventos que no son de puntero).
- v7 añade `WN_EVENT_IME_START/COMPOSITION/COMMIT/CANCEL = 12..15`. Reutilizan
  el struct: `target_id` lleva el texto de la composición/commit, `key` el cursor
  dentro de ella, `x/y/width/height` el rect del caret y `node` el input. `START`
  y `CANCEL` dejan `target_id` en `NULL`.
- No hay `WN_EVENT_CLICK`: un click es `POINTER_DOWN` + `POINTER_UP` sobre el
  mismo nodo.

## Ownership y threading

- El engine **copia** HTML/CSS/strings de entrada.
- `wn_last_error()` y `wn_node_get_value()` devuelven buffers internos; válidos
  hasta la próxima llamada en ese hilo.
- No hay locks internos: una instancia por hilo de UI.
- Destruir en el mismo hilo que creó.
- Los callbacks se invocan en el hilo de UI; no reentrar en `run`/`render`.

## Ejemplo C (standalone + dinámico + input)

```c
#include "webnative.h"
#include <string.h>

static void on_event(void *ud, const wn_event *ev) {
    wn_app *app = (wn_app *)ud;
    if (ev->type == WN_EVENT_INPUT && ev->target_id) {
        wn_node_id input = wn_app_find(app, ev->target_id);
        const char *q = wn_node_get_value(app, input);
        /* filtrar el catálogo con q */
    }
    if (ev->type == WN_EVENT_POINTER_UP && ev->target_id &&
        strcmp(ev->target_id, "card") == 0) {
        wn_node_id poster = wn_app_find(app, "poster");
        wn_node_set_image(app, poster, "posters/vid-002.png");
    }
}

int main(void) {
    wn_config cfg = { .title = "Demo", .width = 800, .height = 600 };
    wn_app *app = wn_app_create(&cfg);
    if (!app) return 1;
    if (wn_app_load(app, html, NULL, css) != WN_OK) return 2;
    wn_app_on_event(app, on_event, app);
    int rc = wn_app_run(app);
    wn_app_destroy(app);
    return rc;
}
```

## Binding C#

```csharp
[LibraryImport("webnative", StringMarshalling = StringMarshalling.Utf8)]
private static partial nint wn_app_create(in wn_config config);

[LibraryImport("webnative")]
private static partial ulong wn_app_find(nint app, string name);

[LibraryImport("webnative")]
private static partial wn_status wn_node_set_image(nint app, ulong node, string path);

[LibraryImport("webnative")]
private static partial nint wn_node_get_value(nint app, ulong node);
```

- `PublishAot=true` para host pequeño.
- Callbacks con `[UnmanagedCallersOnly]` (AOT) o
  `Marshal.GetFunctionPointerForDelegate` (JIT).
- Sin tipos de UI de .NET expuestos a la ABI.
- `wn_node_get_value` se convierte inmediatamente con `Marshal.PtrToStringUTF8`.

## Limitaciones de v8 (importante)

- `wn_app_load` / `wn_view_load` **copian** HTML/CSS por compatibilidad de
  host, pero el runtime renderiza el documento `.wnui` compilado. **No hay
  parser HTML/CSS en runtime**; cambiar la página requiere recompilar el blob
  (`frontend-rust --emit-blob`) o cargar otro `.wnui`.
- Los overrides de layout (`wn_node_set_size`/`wn_node_set_size_pct`/
  `wn_node_set_position`) solo mueven `width`/`height` y los insets `left`/`top`
  de un nodo ya posicionado; no cambian `position`, márgenes, padding, `display`
  ni el resto de propiedades CSS. No se persisten en el `.wnui`.
- `set_text` acepta cualquier UTF-8: el runtime shapea y rasteriza el texto. El
  documento solo lleva cadena, familia, tamaño, peso y `line-height`.
- `set_image` conserva el tamaño intrínseco compilado hasta que el host llame
  `wn_node_set_image_size`; no hay probe WIC automático.
- Input: una línea UTF-8 (shapeada en runtime), con IME IMM32 (composición,
  commit y cancel sobre el caret; sin TSF), sin bidi/emoji, sin multilínea, sin
  password, sin undo/redo; drag-select y caret blink incluidos. CJK funciona por
  el IME/dato UTF-8, pero el texto necesita una familia CJK instalada: no hay
  fallback de fuentes todavía.
- `selected` y `focused` ya son por nodo, pero las clases siguen siendo por
  nombre compilado (no hay `set_class` por handle).
- Los overrides de estilo (`set_color/background/font_*`) son una capa plana por
  nodo; no implementan cascada, selectores, herencia de `background` ni
  transiciones. La familia/tamaño/peso y el color de texto sí heredan al
  subárbol, como un inline style. No hay getters de estilo (el host conoce lo
  que escribió; los diagnósticos internos usan los helpers del core).
- Los estilos de estado (blob v6) cubren `background`, `color`, el color de
  borde uniforme y `font-weight` (aditivo en v6, sin cambiar el registro). No
  hay transiciones, `:checked` (no hay widget checkbox/radio), ni cambios de
  layout/opacidad por estado salvo el peso. `:focus-visible`, `:focus-within` y
  `:nth-child`/`:nth-of-type` (An+B estático) sí se compilan. Una regla de
  estado con otras propiedades, o con el estado en un compuesto ancestro
  (`.card:hover .label`), se diagnostica y no se compila.
- `scroll_into_view` es vertical y mueve solo el ancestro scrollable más cercano.
- `<video>` pinta póster/placeholder y, con Media Foundation, frames
  NV12/P010 o BGRA subidos al sink D3D11; expone la ABI de media, el audio
  WASAPI, los subtítulos del host y la barra nativa. `open` sin proveedor real
  acaba en `WN_MEDIA_EVENT_ERROR` (media_null) y un proveedor registrado decide
  el resultado con `probe`/`open`. Los límites están en
  [`limitations.md`](limitations.md).
- Sin virtualización, culling de sólidos, accesibilidad/UIA, DPI/multi-monitor
  ni cross-platform todavía.
- Sin path offscreen en la ABI (sigue en `runtime_r2.exe --render/--states`).
- Sin bindings WPF/WinForms; el host C# es consola/WinExe.
- `wn_app_run`/`wn_view_render` son single-thread; no reentrar.

## Fuera de v8

- Motor de texto en Linux (HarfBuzz/FreeType detrás de la misma vtable).
- TSF, candidatos por segmentos y composición multilínea (IMM32 de una línea ya
  soportado). Bidi, CJK y emoji siguen fuera del motor de texto.
- Virtualización de listas/grids y decode asíncrono de imágenes.
- Accesibilidad/UIA, DPI formal, multi-window, drag & drop, diálogos.
- Modelo de componentes/templates más allá de clone/append.
- Scripting/JS, red/HTTP, iframes, parser runtime.

## Archivo

El contrato compilable está en `include/webnative.h`.
