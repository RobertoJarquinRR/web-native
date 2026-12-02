/*
 * wn_core.h - platform/GPU independent R2 engine core.
 *
 * Retains the compiled document (it may outlive the caller's reference),
 * owns runtime layout, per-node hover/press/selected state, hit testing and
 * the display list. It knows nothing about Win32, D3D11 or the standalone or
 * embedded mode.
 *
 * One core instance per UI thread. The document tables are immutable and
 * shared; all mutable state lives in wn_core.
 */
#ifndef WN_CORE_H
#define WN_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "webnative.h"
#include "wn_media.h"
#include "wn_ime.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Shape kinds carried in wn_vertex.mode. A square quad stays on the plain
 * solid pipeline; the two SDF kinds are drawn by the rounded-shape pipeline,
 * which evaluates the distance field per pixel instead of tessellating the
 * corners. The two gradient kinds share the same vertex and SDF edge, and are
 * drawn by the gradient pixel shader (a per-quad constant buffer carries the
 * stops); the free `half_width` slot then holds the gradient table index. */
#define WN_SHAPE_QUAD 0.0f
#define WN_SHAPE_FILL 1.0f
#define WN_SHAPE_RING 2.0f
#define WN_SHAPE_GRADIENT_LINEAR 3.0f
#define WN_SHAPE_GRADIENT_RADIAL 4.0f

/* Blob v10 caps one gradient at eight stops. The display list keeps a flat
 * table of GPU-ready gradient descriptors (one per gradient quad); the render
 * backends upload each one when they draw its six vertices. */
#define WN_GRADIENT_MAX_STOPS 8
#define WN_GRADIENT_LINEAR 1
#define WN_GRADIENT_RADIAL 2

/* Interpolation space: straight sRGB with premultiplied alpha, which is the
 * CSS default (`linear-gradient()` and friends interpolate in sRGB unless
 * `in oklab` is written). Colours are stored straight (r, g, b, a in 0..1)
 * and the shader premultiplies before the lerp, so a transparent stop cannot
 * produce a dark fringe. */
typedef struct {
    int kind;       /* WN_GRADIENT_LINEAR / WN_GRADIENT_RADIAL */
    int stop_count; /* 2..WN_GRADIENT_MAX_STOPS */
    int repeating;  /* repeating-* flag: wrap t in [0, 1) */
    /* Linear: (sin(angle) * box_w / L, -cos(angle) * box_h / L, 0, 0), i.e.
     * t = 0.5 + dot(uv - 0.5, axis.xy) with uv the box fraction.
     * Radial: (centre_x, centre_y, rx/box_w, ry/box_h) as box fractions, so
     * t = length((uv - centre) / radius) in pixel terms. */
    float axis[4];
    float stop_pos[WN_GRADIENT_MAX_STOPS];
    float stop_rgba[WN_GRADIENT_MAX_STOPS][4];
} wn_gradient;

/* Solid vertex: vec2 clip position + unorm8x4 color + optional rounded-shape
 * parameters (44 bytes).
 *
 * A plain quad leaves the shape block zero (WN_SHAPE_QUAD); the solid
 * pipeline ignores it. For WN_SHAPE_FILL/WN_SHAPE_RING the pixel shader
 * evaluates sdRoundedBox over `rect` in view pixels:
 *   rect        - x0, y0, x1, y1 of the outer box, after the item transform
 *   radius      - corner radius in pixels
 *   half_width  - ring band half width (0 for a filled box)
 *   aa          - antialias width in pixels (0 keeps a hard edge)
 *   mode        - WN_SHAPE_* as a float so both GPU backends share one
 *                 four-float attribute block.
 * The struct stays 4-byte aligned with no padding; the renderers assert the
 * offsets they bind. */
typedef struct {
    float x, y;
    uint8_t r, g, b, a;
    float rect[4];
    float radius;
    float half_width;
    float aa;
    float mode;
} wn_vertex;

/* Textured glyph vertex: vec2 clip position + vec2 uv + unorm8x4 (20 bytes). */
typedef struct {
    float x, y, u, v;
    uint8_t r, g, b, a;
} wn_glyph_vertex;

/* Image vertex: vec2 clip position + vec2 uv + float alpha (20 bytes). The
 * shader multiplies the sampled texture alpha by it, so a leaf image with
 * `opacity < 1` fades without an offscreen layer. */
typedef struct {
    float x, y, u, v;
    float a;
} wn_image_vertex;

/* One scissored draw range into the solid/glyph vertex arrays. `clip` is the
 * pixel-space clip rect; a full-viewport rect means "no scissor". */
typedef struct {
    int first;
    int count;
    float clip_x, clip_y, clip_w, clip_h;
} wn_draw_batch;

/* One image draw: 6 vertices (two triangles) for a single texture + clip. */
typedef struct {
    int first;
    int count;
    float clip_x, clip_y, clip_w, clip_h;
    const char *src;
} wn_image_batch;

/* One `<video>` frame draw. The vertex range indexes the shared image vertex
 * array (same pos/uv/alpha layout as an image); the texture id is opaque and
 * owned by the renderer's video sink. `texture == 0` batches are never emitted:
 * without a frame the node paints its poster or the neutral placeholder. */
typedef struct {
    int first;
    int count;
    float clip_x, clip_y, clip_w, clip_h;
    uint64_t texture;
    uint32_t format;   /* wn_pixel_format (WN_PIXEL_NATIVE for imported) */
    uint32_t color;    /* WN_MEDIA_COLOR(...) */
    uint32_t rotation_deg; /* container rotation applied by the shader */
    uint32_t flags;    /* WN_VIDEO_BATCH_* */
} wn_video_batch;

/* The rotation is already resolved in the UVs; OVERLAY only marks a batch that
 * composites on top of the video frame (bitmap subtitle). */
#define WN_VIDEO_BATCH_OVERLAY 0x01u

/* ----------------------------------------------------- group layers (v3) */
/* Stacking contexts are represented as paint layers. Two kinds exist:
 *
 *   - `needs_texture == 1`: a CS3 group (`opacity < 1`). The core renders its
 *     item and subtree into an offscreen layer and composites it once with
 *     `opacity`. Leaves are groups too; a leaf may paint several passes
 *     (border + fill, shadow + fill, input decorations, background + text or
 *     image) that must fade as one flattened result.
 *   - `needs_texture == 0`: an ordering-only context (`position: relative |
 *     absolute` with `z-index != auto`, and the root). It owns no texture: the
 *     renderer replays its items inline, which is enough because a stacking
 *     context only needs its block to stay contiguous inside the parent.
 *
 * `layers[0]` is the root layer. Layer ids are assigned in paint order;
 * `parent` is the enclosing layer/context. `commands` replay the nesting in
 * paint order: DRAW(item), BEGIN_LAYER(layer), END_LAYER(layer). */
#define WN_MAX_PAINT_LAYERS 65536
/* Nesting depth bound: matches the document tree depth limit, so a layer per
 * ancestor is always representable. Renderer target pools are per depth. */
#define WN_MAX_PAINT_LAYER_DEPTH 512

enum {
    WN_PAINT_CMD_DRAW = 1,
    WN_PAINT_CMD_BEGIN_LAYER = 2,
    WN_PAINT_CMD_END_LAYER = 3
};

typedef struct {
    int first;
    int count;
    wn_rect clip;
} wn_paint_range;

/* Per-item geometry ranges. Each pass (background, decorations, scrollbars,
 * images, text, input text) is contiguous both in the vertex arrays and in
 * item order, so a draw is a set of ranges. `clip` is the scissor the pass
 * used, which is not always the item clip (input content). */
typedef struct {
    int node;
    int layer;
    wn_paint_range solid;
    wn_paint_range decoration;
    wn_paint_range input_body;
    wn_paint_range scrollbar;
    wn_paint_range image;
    const char *image_src;
    wn_paint_range video;
    uint64_t video_texture;
    /* Native <video controls> overlay: solid quads (bar, tracks, icons) and the
     * time text. Both replay after the frame and before normal text, so the bar
     * is never hidden by the frame and is clipped to the item. */
    wn_paint_range control;
    wn_paint_range control_glyph;
    wn_paint_range glyph;
    wn_paint_range input_glyph;
} wn_paint_draw;

typedef struct {
    int id;
    int parent;   /* -1 for the root layer */
    int node;     /* context-root node; -1 for the root layer */
    float opacity;
    wn_rect clip;
    /* 1: render into an offscreen target and composite (opacity group).
     * 0: ordering-only stacking context (z-index); replay inline. */
    int needs_texture;
} wn_paint_layer;

typedef struct {
    int kind;   /* WN_PAINT_CMD_* */
    int item;   /* DRAW: item index, -1 otherwise */
    int layer;  /* BEGIN/END: layer id, -1 otherwise */
} wn_paint_command;

/* Immutable atlas description attached to a document. */
typedef struct {
    const unsigned char *pixels;   /* R8 coverage */
    int width;
    int height;
    int size;                      /* width * height */
    unsigned int serial;           /* bumps whenever the pixels change in place */
} wn_atlas_view;

/* A display list is rebuilt by the core whenever layout or state changes.
 * The pointers are owned by the core and remain valid until the next
 * wn_core_build_display_list() call. */
typedef struct {
    const wn_vertex *vertices;
    int vertex_count;
    const wn_draw_batch *solid_batches;
    int solid_batch_count;
    const wn_glyph_vertex *glyph_vertices;
    int glyph_vertex_count;
    const wn_draw_batch *glyph_batches;
    int glyph_batch_count;
    const wn_image_vertex *image_vertices;
    int image_vertex_count;
    const wn_image_batch *image_batches;
    int image_batch_count;
    /* ABI v8 media: `<video>` frame batches. They reuse the image vertex array
     * and are drawn with the frame texture id; empty when no frame exists. */
    const wn_video_batch *video_batches;
    int video_batch_count;
    /* Native <video controls> solid quads (bar, tracks, icons). They share the
     * solid vertex array and are drawn after video frames so the bar sits on
     * top of the picture. Empty when no video declares controls. */
    const wn_draw_batch *overlay_batches;
    int overlay_batch_count;
    /* Blob v10 gradient descriptors (one per gradient quad in the solid
     * vertex array). The vertices carry the table index in `half_width`; the
     * renderers upload one descriptor per draw, so a page with gradients pays
     * one constant-buffer update per quad and a page without pays nothing. */
    const wn_gradient *gradients;
    int gradient_count;
    /* Group layers (blob v3 `opacity`). `layers[0]` is the root; the renderer
     * keeps its historical single-pass path while layer_count <= 1. `draws`
     * are per paint item and `commands` replay the nesting exactly. */
    const wn_paint_layer *layers;
    int layer_count;
    const wn_paint_command *commands;
    int command_count;
    const wn_paint_draw *draws;
    int draw_count;
    wn_atlas_view atlas;
    float clear_color[4];
    int width, height;
} wn_display_list;

/* Opaque compiled document. v0 ships exactly one: the built-in R2 fixture as
 * an embedded .wnui blob parsed at first use. The document tables stay
 * immutable; wn_core owns a mutable copy of the node table plus a dynamic
 * arena for cloned nodes. */
typedef struct wn_document wn_document;

const wn_document *wn_document_builtin(void);
/* Identity check against the cached builtin pointer. Allocation-free: unlike
 * wn_document_builtin() it never triggers the lazy parse. */
int wn_document_is_builtin(const wn_document *document);
/* Test/diagnostic hook: 1 once the embedded builtin has been parsed. Never
 * triggers a parse. */
int wn_document_builtin_parsed(void);
int wn_document_node_count(const wn_document *document);

typedef struct wn_core wn_core;

wn_core *wn_core_create(const wn_document *document);
void wn_core_destroy(wn_core *core);

/* node_count is the arena high-water mark (compiled nodes + slots ever used).
 * live_node_count excludes removed slots and is what the ABI reports. The
 * capacity starts at max(compiled_count, 512) and grows on demand. */
int wn_core_node_count(const wn_core *core);
int wn_core_live_node_count(const wn_core *core);
const char *wn_core_node_name(const wn_core *core, int node);
const char *wn_core_node_text(const wn_core *core, int node);
const char *wn_core_node_image_src(const wn_core *core, int node);
int wn_core_node_is_text(const wn_core *core, int node);
int wn_core_node_is_alive(const wn_core *core, int node);
int wn_core_node_is_visible(const wn_core *core, int node);
int wn_core_node_is_dynamic(const wn_core *core, int node);
int wn_core_node_parent(const wn_core *core, int node);
int wn_core_node_first_child(const wn_core *core, int node);
int wn_core_node_next_sibling(const wn_core *core, int node);
int wn_core_node_action(const wn_core *core, int node);

/* Number of full hierarchy rebuilds since creation. Structural mutations link
 * and unlink in O(1), so this only grows on wn_core_create(); a growing value
 * during cloning/removal means an O(n) rebuild crept back in. */
int wn_core_hierarchy_rebuilds(const wn_core *core);

/* Per-slot generation, bumped every time the slot is allocated. 0 for an
 * invalid or dead node. The ABI layer packs it into wn_node_id so a handle kept
 * across a removal cannot address the slot's next tenant. */
uint32_t wn_core_node_generation(const wn_core *core, int node);

/* Resolve an ABI id. Exact node names win. A bare last path component is
 * accepted only when it is unambiguous. Returns -1 when not found. */
int wn_core_find_node(const wn_core *core, const char *id);

void wn_core_resize(wn_core *core, int width, int height);
void wn_core_relayout(wn_core *core);
void wn_core_build_display_list(wn_core *core);
const wn_display_list *wn_core_display_list(const wn_core *core);
const wn_rect *wn_core_rects(const wn_core *core, int *count);

/* Hit testing in view coordinates. Returns an interactive node or -1. */
int wn_core_hit_test(const wn_core *core, float x, float y);

/* Topmost node whose clipped box contains the point (any node, -1 none).
 * Used by the wheel router and diagnostics. */
int wn_core_node_at(const wn_core *core, float x, float y);

/* Wheel/trackpad scroll: finds the nearest ancestor scroll container under the
 * pointer and applies (delta_x, delta_y in px; positive scrolls content right/
 * down). Both axes go through one internal clamp, but layout computes only the
 * vertical bound today, so horizontal delta_x is a no-op (ABI v6 keeps the
 * vertical behaviour). Re-runs layout and clamps to the axis max.
 * Returns the scroll container node when an offset changed, -1 otherwise. */
int wn_core_wheel(wn_core *core, float x, float y, float delta_x, float delta_y);

/* Scroll diagnostics (vertical offset/bound; the x pair is internal). Return
 * -1 for an invalid/non-scrollable node. */
float wn_core_scroll_offset(const wn_core *core, int node);
float wn_core_scroll_max(const wn_core *core, int node);

/* Effective paint clip for a node (viewport ∩ overflow ancestors). Returns 0
 * on success, -1 for an invalid node. Diagnostic/testing hook. */
int wn_core_node_clip(const wn_core *core, int node, wn_rect *out);

/* Pointer state machine. All return the hit node (or -1). pointer_up applies
 * the v0 click rule: press and release on the same ACTION_SELECT node selects
 * it. */
int wn_core_pointer_move(wn_core *core, float x, float y);
int wn_core_pointer_down(wn_core *core, float x, float y);
int wn_core_pointer_up(wn_core *core, float x, float y);
void wn_core_pointer_leave(wn_core *core);

int wn_core_hover(const wn_core *core);
int wn_core_press(const wn_core *core);
int wn_core_selected(const wn_core *core);

/* Per-node state bits (WN_STATE_*). wn_core_set_state applies one bit;
 * wn_core_node_state reports the live mask (0 for a dead node). */
unsigned wn_core_node_state(const wn_core *core, int node);

/* 1 when `node` or any ancestor carries WN_STATE_DISABLED. */
int wn_core_node_disabled(const wn_core *core, int node);

/* Effective paint colors after CSS state styles and data-* sugar. The text
 * helper uses the parent's state mask for generated text runs. Diagnostic/
 * test hooks; paint uses the same functions. */
unsigned int wn_core_node_background(const wn_core *core, int node);
unsigned int wn_core_node_text_color(const wn_core *core, int node);
unsigned int wn_core_node_border_color(const wn_core *core, int node);
/* Effective font weight after the state styles (same priority as the colors).
 * Layout, shaping, atlas and paint all use it; diagnostic/test hook too. */
int wn_core_node_font_weight(const wn_core *core, int node);
/* ABI v7: effective family/size after the runtime override layer. The override
 * inherits from the nearest self-or-ancestor node that carries the field; the
 * compiled UiNode value is the fallback. Layout, shaping and paint use these
 * helpers instead of reading the node fields directly. */
const char *wn_core_node_font_family(const wn_core *core, int node);
float wn_core_node_font_size(const wn_core *core, int node);
/* Effective state mask a node paints with (a generated text run follows its
 * owning element). Diagnostic/test hook. */
unsigned char wn_core_effective_state(const wn_core *core, int node);

/* Laid-out border box, forcing layout first when the tree is dirty. */
int wn_core_node_rect(wn_core *core, int node, wn_rect *out);

/* Scrolls the nearest scrollable ancestor until `node` is visible. Returns 0
 * on success or when already visible; -1 for an invalid node. */
int wn_core_scroll_node_into_view(wn_core *core, int node, float margin);

/* Programmatic input focus with the caret at the end and no selection. Emits
 * no events (the ABI blur wrapper is idempotent). */
int wn_core_focus_input_at_end(wn_core *core, int node);

/* Runtime text override.
 * Returns 0 on success, 1 when the text contains control characters other
 * than tab (WN_ERR_UNSUPPORTED at the ABI layer), -1 for an invalid
 * node/argument. Glyphs missing from the document atlas are shaped and packed
 * into the runtime atlas on demand. */
int wn_core_set_text(wn_core *core, int node, const char *text);
int wn_core_text_override_supported(const wn_core *core, int node,
                                    const char *text);

/* Legacy class toggles. "hover", "press" and "selected" drive the per-node
 * state bits (and therefore the compiled R2 state colors). Other class names
 * are remembered per node but do not recompute styles. Blob v8 class rules use
 * wn_core_set_class_id() below. */
int wn_core_set_class(wn_core *core, int node, const char *class_name, int enabled);

/* Blob v8 class cascade (ABI 8, additive). The compiled mask is the base; this
 * layer starts empty and only a host toggle materialises a class rule.
 * class_id is 1..wn_document_class_count(); 0 or an out-of-range id returns -1
 * and changes nothing. Returns 0 on success, -2 when a dynamic node's one-time
 * base snapshot cannot be allocated. */
int wn_core_set_class_id(wn_core *core, int node, uint32_t class_id, int enabled);
int wn_core_clear_classes(wn_core *core, int node);
/* Runtime-enabled class bits; word 0..13. 0 for a dead node or bad word. */
uint32_t wn_core_class_mask_word(const wn_core *core, int node, int word);
/* Name -> class id in the core's document (0 = unknown/absent). */
uint32_t wn_core_class_id(const wn_core *core, const char *name);

/* The compiled document this core was created from. Never NULL for a live
 * core; the API layer uses it to resolve document-bound ids (classes, tokens)
 * even when the view was built around a borrowed core. */
const wn_document *wn_core_document(const wn_core *core);

/* Blob v10 runtime custom properties (token overrides).
 *
 * token_id is 1..wn_document_token_count(); a NULL value resets the token to
 * the value compiled into the document. A non-NULL value is parsed against
 * the contract of every declaration that references the token; if any one of
 * them rejects it, nothing changes. On success only the nodes whose compiled
 * or runtime class mask carries an affected class are re-merged, and the class
 * cascade's layout projection decides paint-only vs relayout.
 *
 * Returns 0 on success, -1 for a bad id/value (nothing changed), -2 when a
 * referencing property cannot be re-resolved from a single value (composite
 * records such as the box-shadow pair) and -3 on allocation failure. */
int wn_core_set_token(wn_core *core, uint32_t token_id, const char *value);

/* ------------------------------------------------------ dynamic UI (v0) */
/*
 * Mutable tree operations used by the ABI layer. All int node ids are core
 * indices; the ABI packs (generation, index) into wn_node_id. Mutations mark
 * the core dirty; call wn_core_relayout() before painting (wn_view_render does
 * it automatically on the next frame). The arena grows on demand.
 */

/* 0 ok, -1 invalid argument/state. */
int wn_core_set_visible(wn_core *core, int node, int visible);

/* 0 ok, 1 unsupported (node is not NODE_IMAGE), -1 invalid argument,
 * -2 out of memory. */
int wn_core_set_image(wn_core *core, int node, const char *path);

/* ABI v6: intrinsic size override for an image (0,0 = unknown). 0 ok,
 * 1 unsupported (not an image), -1 invalid argument. Marks layout dirty. */
int wn_core_set_image_size(wn_core *core, int node, float width, float height);

/* ------------------------------------------------------- media (ABI v8) */
/*
 * The compiled document carries media intent only (kind 6 + section 7).
 * The live core owns the session, state, volume, mute and loop. The session
 * driver is inline (WN_MEDIA_THREADS=0): every provider call happens from
 * `wn_core_media_tick`, on the UI thread, deterministically. A video is a
 * replaced leaf: with no provider the typed media_null error is queued as
 * WN_MEDIA_EVENT_ERROR. Calls return 0 on success, -2 for the documented
 * state cases and -1 for invalid arguments/out of memory.
 */
int wn_core_node_is_video(const wn_core *core, int node);
const char *wn_core_node_media_src(const wn_core *core, int node);
const char *wn_core_node_media_poster(const wn_core *core, int node);

/* Worker mode default. CMake sets WN_MEDIA_THREADS=1 for the product build;
 * the direct suite compiles leave it undefined, so the deterministic inline
 * loop stays the test gate (docs/media-v1.md §3.6, §8.3). Tests can still opt
 * into the worker at runtime with wn_core_set_media_threads(). */
#ifndef WN_MEDIA_THREADS
#define WN_MEDIA_THREADS 0
#endif

/* Selects the loop mode for sessions opened afterwards. 1 is only honoured on
 * Win32; elsewhere it stays inline and returns 0. */
int wn_core_set_media_threads(wn_core *core, int enabled);
int wn_core_media_threads(const wn_core *core);

/* Display period measured by the view; the media presenter uses it as the
 * lead between the audio clock and the frame it shows. 0 keeps 60 Hz. */
void wn_core_set_display_period(wn_core *core, int64_t period_us);
int64_t wn_core_display_period(const wn_core *core);

/* 1 when both axes are declared (px, %, calc), so the node's box does not
 * depend on its intrinsic size and a media intrinsic change needs no
 * relayout. */
int wn_core_node_size_declared(const wn_core *core, int node);
/* Workers detached after the close budget (never freed to avoid a UAF). */
int wn_core_media_thread_leaks(const wn_core *core);

int wn_core_media_open(wn_core *core, int node);
int wn_core_media_play(wn_core *core, int node);
int wn_core_media_pause(wn_core *core, int node);
int wn_core_media_seek(wn_core *core, int node, int64_t position_us);
int wn_core_media_set_volume(wn_core *core, int node, float gain);
int wn_core_media_set_muted(wn_core *core, int node, int muted);
int wn_core_media_set_loop(wn_core *core, int node, int loop);
int wn_core_media_set_source(wn_core *core, int node, const char *path);
int wn_core_media_get_state(const wn_core *core, int node,
                            wn_media_state_info *out);

/* Session driver (internal, UI thread). `tick` advances the state machine and
 * decodes into the per-node queue; `present` picks the due frame and uploads it
 * through the installed video sink (at most one upload per node per call).
 * `close` destroys one session and returns the node to IDLE; `shutdown` closes
 * every session (document replacement/core destruction). */
void wn_core_media_tick(wn_core *core);
int wn_core_media_present(wn_core *core);
void wn_core_media_close(wn_core *core, int node);
void wn_core_media_shutdown(wn_core *core);
/* 1 while some session is PLAYING/BUFFERING/SEEKING or waiting to auto-open. */
int wn_core_media_active(const wn_core *core);
/* Media position of a node at the injected clock (0 when idle). */
int64_t wn_core_media_position_us(const wn_core *core, int node);

/* E7b overlay snapshot. The view owns the parsed sidecars and resolves the
 * active cues on the UI thread; it stores the composed UTF-8 block here before
 * the display list is built. The pointer is borrowed (valid until the next
 * store) and paint only reads it. active == 0 clears the snapshot. */
void wn_core_media_set_subtitle_text(wn_core *core, int node, const char *text,
                                     uint32_t length, int active);
/* 1 when a block is active; writes the borrowed pointer/length. */
int wn_core_media_subtitle_text(const wn_core *core, int node,
                                const char **text, uint32_t *length);

/* ABI v8 native <video controls>: keyboard routing for the node that owns the
 * internal media focus. Space toggles play/pause while the session is ready.
 * Input focus wins when a text field is focused; the caller checks that first.
 * Returns the target video node, or -1 when the key is not a media key. */
int wn_core_media_key(wn_core *core, int key, uint32_t modifiers, int *changed);

/* Renderer seam. The view installs the backend's video sink once the renderer
 * exists and clears it before destroying the renderer. `now_us` is injectable
 * so tests advance the media clock by hand (docs/media-v1.md §8.3). */
void wn_core_set_media_sink(wn_core *core, const wn_video_sink_ops *ops,
                            void *context);
void wn_core_set_media_clock(wn_core *core,
                             int64_t (*now_us)(void *context), void *context);
int64_t wn_core_media_now_us(const wn_core *core);

/* Provider seam. A registry belongs to one core (one view/app). */
int wn_core_register_media_provider(wn_core *core,
                                    const wn_media_provider_ops *ops,
                                    void *context, int32_t priority);
int wn_core_unregister_media_provider(wn_core *core,
                                      const wn_media_provider_ops *ops,
                                      void *context);
int wn_core_load_media_provider(wn_core *core, const char *dll_path);
int wn_core_media_provider_count(const wn_core *core);
const wn_media_provider_ops *wn_core_media_provider_at(
    const wn_core *core, int index, void **context, int32_t *priority);
int wn_core_media_provider_is_null(const wn_core *core, int index);

/* Moves the provider registry across a document replacement without destroying
 * the provider contexts. The detached pointer is owned by the caller until it
 * is attached to the replacement core (or explicitly destroyed). */
struct wn_media_registry *wn_core_detach_media_registry(wn_core *core);
void wn_core_attach_media_registry(wn_core *core,
                                   struct wn_media_registry *registry);

/* Pops one queued media event for the view's UI-thread callback. The `detail`
 * pointer is owned by the core and stays valid until that ring slot is reused.
 * Returns 1 when an event was returned, 0 when the queue is empty. */
int wn_core_media_take_event(wn_core *core, int *node_index, int *type,
                             int *state, int *error, int64_t *position_us,
                             int64_t *duration_us, const char **detail);

/* ABI v7: runtime geometry overrides. 0 ok, -1 invalid argument. A negative
 * size (including WN_AUTO) restores the compiled axis; a position requires a
 * non-static node and WN_AUTO restores the compiled inset pair of that axis.
 * Both mark layout dirty.
 *
 * ABI v8 additive: wn_core_set_size_pct() takes percentages instead of px.
 * Layout resolves them against the same containing-block content box a compiled
 * `width: %` uses; WN_AUTO restores the compiled pair, other negatives and
 * non-finite values are rejected, and 0 is a legal zero-sized axis (stored as
 * 0 px because the layout uses pct == 0 as "no percentage"). */
int wn_core_set_size(wn_core *core, int node, float width, float height);
int wn_core_set_size_pct(wn_core *core, int node, float width_pct,
                         float height_pct);
int wn_core_set_position(wn_core *core, int node, float x, float y);

/* ABI v7: runtime style overrides. 0 ok, -1 invalid argument, -2 out of memory.
 * Colors are 0xAARRGGBB; text color and font fields inherit down the subtree,
 * background does not. wn_core_set_font_size() accepts WN_AUTO to clear the
 * field; wn_core_set_font_weight() uses 0. wn_core_set_font_family(NULL)
 * clears it. Font changes mark layout and paint dirty; colors mark paint only.
 * Reset_style clears the selected WN_STYLE_* fields on one node.
 * wn_core_set_font_family_tree() is the app-wide typography layer: a non-NULL
 * family is copied to the node and, when recursive, every live descendant;
 * NULL clears those per-node family overrides. */
int wn_core_set_color(wn_core *core, int node, uint32_t argb);
int wn_core_set_background(wn_core *core, int node, uint32_t argb);
int wn_core_set_font_family(wn_core *core, int node, const char *family);
int wn_core_set_font_size(wn_core *core, int node, float size);
int wn_core_set_font_weight(wn_core *core, int node, int weight);
int wn_core_reset_style(wn_core *core, int node, unsigned int fields);
int wn_core_set_font_family_tree(wn_core *core, int node, const char *family,
                                 int recursive);

/* Deep clone. Returns the new node index or -1 (invalid) / -2 (out of memory or
 * beyond WN_NODE_MAX_CAPACITY). */
int wn_core_clone(wn_core *core, int template_node, int parent);
int wn_core_remove(wn_core *core, int node);
int wn_core_clear_children(wn_core *core, int node);
int wn_core_append(wn_core *core, int parent, int child);

int wn_core_dirty(const wn_core *core);
int wn_core_needs_layout(const wn_core *core);
void wn_core_clear_dirty(wn_core *core);

/* Layout passes run by the display-list builder and the hit-test ensure path
 * since core creation. A paint-only class toggle leaves this unchanged. */
int wn_core_layout_passes(const wn_core *core);
/* Display-list builds since core creation. A video frame that only swaps its
 * texture id retargets the batch in place and leaves this unchanged. */
int wn_core_display_builds(const wn_core *core);

/* Virtual key codes used by the text-input editor (Win32 VK values; the ABI
 * documents `wn_event.key` as a virtual key). */
enum {
    WN_KEY_BACKSPACE = 8,
    WN_KEY_TAB = 9,
    WN_KEY_ENTER = 13,
    WN_KEY_ESCAPE = 27,
    WN_KEY_SPACE = 32,
    WN_KEY_END = 35,
    WN_KEY_HOME = 36,
    WN_KEY_LEFT = 37,
    WN_KEY_UP = 38,
    WN_KEY_RIGHT = 39,
    WN_KEY_DOWN = 40,
    WN_KEY_DELETE = 46,
    WN_KEY_A = 65,
    WN_KEY_C = 67,
    WN_KEY_V = 86,
    WN_KEY_X = 88
};

/* Shift bit inside wn_event.modifiers (mirrors WN_MOD_SHIFT). */
#define WN_KEY_MOD_SHIFT 0x01u

/* Snapshot of one editable input for diagnostics/tests. `value`, `caret_x`,
 * `selection_x0` and `selection_x1` are valid until the next core call. */
typedef struct {
    const char *value;        /* UTF-8 buffer, engine owned */
    int cursor;               /* codepoint index 0..len */
    int anchor;               /* selection anchor (codepoint index), -1 none */
    int focused;
    int max_length;           /* 0 unlimited (hard cap 255) */
    float scroll;             /* horizontal text offset, px */
    float baseline;           /* ascender from the content box top */
    float line_height;
    float caret_x;            /* view px: text origin + caret - scroll */
    float selection_x0;       /* view px, == caret_x when empty */
    float selection_x1;
    wn_rect rect;             /* border box */
    wn_rect content;          /* content box (padding removed) */
} wn_input_state;

/* ------------------------------------------------------ text input (v5) */
/*
 * Single-line UTF-8 editor embedded in the core. The value buffer stays UTF-8
 * and cursor/anchor are codepoint indices. Hosts read the value through the
 * ABI (wn_node_get_value) or the helpers below. All editing entry points return
 * the affected node (or -1 when the key/char was not consumed) and report
 * whether the value or only the visual state changed.
 */
int wn_core_node_is_input(const wn_core *core, int node);
int wn_core_input_focused(const wn_core *core);
int wn_core_focus_input(wn_core *core, int node, float pointer_x);
int wn_core_blur_input(wn_core *core);

int wn_core_input_char(wn_core *core, uint32_t codepoint,
                       int *value_changed, int *visual_changed);
int wn_core_input_key(wn_core *core, int key, uint32_t modifiers,
                      int *value_changed, int *visual_changed);
int wn_core_input_select_all(wn_core *core, int *visual_changed);
/* Copy/cut the selection into a caller buffer (NUL terminated). Returns the
 * number of bytes copied, 0 when there is no selection, -1 when no input is
 * focused. */
int wn_core_input_copy(wn_core *core, char *out, int capacity);
int wn_core_input_cut(wn_core *core, char *out, int capacity,
                      int *value_changed, int *visual_changed);
/* Insert printable ASCII, truncating at max_length. */
int wn_core_input_paste(wn_core *core, const char *text,
                        int *value_changed, int *visual_changed);

/* 0 ok, 1 non-ASCII, 2 too long, -1 invalid node/argument (WN_ERR_* mapping
 * lives in the ABI layer). */
int wn_core_set_input_value(wn_core *core, int node, const char *text);
const char *wn_core_input_value(const wn_core *core, int node);
int wn_core_input_state(const wn_core *core, int node, wn_input_state *out);

/* ------------------------------------------------------ IME (ABI v7) */
/*
 * Platform IME boundary. The core stores the backend and forwards focus/blur
 * and caret movement; the composition itself (UTF-8 text + codepoint caret) is
 * kept here and painted at the caret. `wn_core_input_ime` receives the generic
 * WN_EVENT_IME_* types (pass the event type directly) and returns the focused
 * node, or -1 when nothing editable owns the focus / the input is disabled.
 * Only a commit changes the value, exactly once; the core swallows a matching
 * final WN_EVENT_CHAR that repeats the commit text.
 */
void wn_core_set_ime(wn_core *core, const wn_ime_ops *ops, void *context);
int wn_core_input_ime(wn_core *core, int event_type, const char *text_utf8,
                      int caret, int *value_changed, int *visual_changed);
/* 1 while a composition is active; `*text` is the engine-owned UTF-8 buffer and
 * `*caret` the codepoint index inside it. Test/diagnostic hook. */
int wn_core_input_composition(const wn_core *core, const char **text, int *caret);
/* Recompute the platform caret/candidate rects from the current layout. The
 * view calls it on every frame while an input is focused, so resize, scroll and
 * reflow keep the composition window on the caret. */
void wn_core_ime_sync(wn_core *core);
/* Cancel the composition and release the platform IME without destroying the
 * core (document replacement, disabled subtree, removal). */
void wn_core_ime_abort(wn_core *core);

/* Test/debug hooks: force a state without going through the pointer machine.
 * `state` is one WN_STATE_* bit. `wn_core_force_state_mask` ORs a whole mask
 * and skips the single-hover/press rule (offscreen pixel fixtures).
 * `wn_core_set_state` refuses HOVER/PRESS/FOCUSED on a node that is disabled
 * (itself or an ancestor); enabling DISABLED clears those bits across the whole
 * subtree and blurs an input focused inside it. */
void wn_core_set_state(wn_core *core, int node, int state, int enabled);
void wn_core_force_state_mask(wn_core *core, int node, unsigned int mask);

/* Marks the core dirty and asks layout/paint to run on the next frame
 * (wn_view_tick). */
void wn_core_mark_dirty(wn_core *core);

double wn_core_last_layout_ms(const wn_core *core);

#if defined(__cplusplus)
}
#endif

#endif /* WN_CORE_H */
