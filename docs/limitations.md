# Límites conocidos

Lista **cerrada a 2026-11-30** (base `558024f`, blob v10, ABI 8). Cada línea es
un límite real del árbol actual, no una promesa ni un plan. Si algo deja de
ser cierto, se borra la línea; no se añaden intenciones.

## CSS

- `@media`, `@supports` y `@font-face`: se diagnostican como at-rule no
  soportada y el parser descarta el bloque.
- `min()`, `max()` y `clamp()` como funciones CSS: no se interpretan; se
  diagnostican. (`min-width`/`max-width` sí existen desde blob v9.)
- `transform` 2D/3D: no se parsea, no viaja en el blob y no se aplica.
- `transition`, `animation` y `@keyframes`: no existen.
- `:has()` solo se evalúa en compilación; un cambio de estado o de clase en
  runtime no lo recalcula.
- `::before`, `::after` y cualquier pseudo-elemento: se diagnostican y no se
  generan.
- `object-position`: no se soporta; `object-fit` solo acepta
  `fill|cover|contain`.
- `letter-spacing`, `word-spacing`, `text-transform` y `white-space`: no se
  soportan.
- `background-image: url(...)` y recursos externos: se diagnostican; el fondo
  es un color o un gradiente y las imágenes entran por `<img>`.
- Gradientes: el motor los pinta (v10), pero el checker del subset todavía los
  marca fuera de v1; `--strict-subset` los rechaza.
- SVG: no hay render de vectores ni de `<svg>`; los elementos SVG no son
  gráficos.
- `float`, `columns`, `filter` y `clip-path`: fuera del subset.
- `border-*-width`/`border-*-color` no se pintan por lado: el nodo guarda un
  solo borde y gana el lado más ancho.
- `border-radius` es uniforme; no hay radios por esquina.
- `box-shadow`: solo la primera sombra no-`inset`, con blur aproximado; sin
  sombras internas ni listas.
- `display: inline`/`inline-block` no crean caja propia: el texto se pinta
  como runs generados del nodo dueño.
- `overflow` solo desplaza en vertical; el eje X está reservado y la barra no
  se puede arrastrar.
- `position: sticky` solo se ancla a un ancestro con `overflow: scroll` (no
  `auto`/`hidden`) y usa el content box como scrollport.

## HTML

- `<a>`: se diagnostica fuera de v1 y se compila como texto en línea; no hay
  `href`, navegación ni historial.
- `<details>`/`<summary>`: se diagnostican fuera de v1; no hay plegado ni toggle.
- `<track>` no existe en el documento: los subtítulos los añade el host por
  ABI, nunca desde el HTML.
- `<form>`, `<select>`, `<table>`, `<canvas>`, `<audio>`, `<svg>`,
  `<template>`, `<slot>`, `<object>`, `<embed>`, `<script>` e `<iframe>`:
  fuera del subset.
- `input` solo de una línea; sin checkbox, radio, textarea ni validación de
  formulario.

## Media

- Archivos de solo audio: el proveedor Media Foundation exige un stream de
  vídeo en `probe/open`; el sink y el reloj lo soportarían, el proveedor no.
- Fullscreen, picture-in-picture y velocidad de reproducción: no existen en la
  API ni en la barra nativa.
- Menús de pista de subtítulos/audio en la barra: no hay; la pista se elige
  por ABI (`wn_node_media_select_subtitle`).
- Eventos tipo `volumechange`, `timeupdate`, `readyState` y `buffered`: no se
  exponen. La familia es `OPENED`, `FIRST_FRAME`, `STATE`, `PROGRESS`,
  `ENDED`, `ERROR` y `AUDIO_DEVICE_LOST/RESTORED`.
- `close` público: no hay `wn_node_media_close`; la sesión se cierra al
  eliminar el nodo o reemplazar el documento.
- `cuechange`: no existe como evento de media.
- `<track>`, `::cue`, `line`/`align`/`size`/`region` de WebVTT y fuentes
  embebidas en subtítulos: fuera.
- ASS/SSA, PGS/VobSub y HDR/tonemap: fuera; el overlay de texto cubre SRT y
  WebVTT simple.
- La barra nativa es siempre visible: sin auto-hide ni barra flotante al hover.
- La barra no es un nodo: no participa en `z-index`, selección de texto ni
  accesibilidad.
- Reproducción real solo en Windows (Media Foundation + WASAPI); en otras
  plataformas la cadena termina en `media_null`.
- wgpu no tiene sink de vídeo: pinta póster o placeholder, nunca un frame
  decodificado.

## Plataforma y motor

- Windows 10/11 x64 es la única plataforma de producto; no hay build ARM64,
  x86, macOS ni Linux.
- Una instancia por hilo de UI, sin locks internos; el host no puede llamar a
  la ABI desde dos hilos.
- Sin motor JS, sin parser HTML/CSS en runtime, sin red, sin iframes y sin
  devtools.
- Sin UIA/ARIA ni árbol de accesibilidad; el hit test y los eventos son la
  única interfaz.
- Sin virtualización ni culling: el layout y el paint recorren el árbol vivo.
- Sin multiventana, diálogos, tray ni notificaciones.
- DPI básico; sin escalado per-monitor completo.
- Direccionalidad: `dir` se ignora y solo hay LTR; sin bidi.
- Texto: sin fallback de fuentes; CJK necesita una familia instalada y emoji no
  se renderiza.
- IME: una composición IMM32 por input; sin TSF, segmentos ni multilínea, y el
  smoke manual con un IME real sigue pendiente.
- wgpu-native está parkeado: `renderer_wgpu.c` es la única deuda por encima
  del cap duro (2.483 líneas, techo 2.483) y los gradientes solo están
  conectados en D3D11.
- Medición: la paridad visual contra Chromium no tiene runner (el orquestador
  está archivado) y el snapshot de paridad de frontends es histórico, sin
  runner. Sus números no son gate.
- Métricas: el baseline de `docs/metrics.md` se midió en un árbol anterior;
  no se ha re-medido para blob v10 y se trata como referencia, no como gate.
- Gate: la última pasada completa (2026-11-30, bajo carga) falló en
  `media_bench` (1080p <29 fps y frame de UI >16 ms); es un umbral de
  rendimiento sensible a la máquina, no un fallo de layout o de formato.
