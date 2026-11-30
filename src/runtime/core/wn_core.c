/*
 * wn_core.c - builtin document, lifecycle, geometry/style overrides and
 * structural edits.
 *
 * The node model (slot arena, handles, names, dirty flags and interaction
 * state) lives in core/model/. Layout lives in core/layout.c, display-list
 * generation in core/paint.c, the text editor in core/input.c and the pointer
 * state machine in core/hit_test.c. The core owns every heap block; the other
 * modules only read and write it through the model or the public core API.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "builtin_blob.h"
#include "document/wn_blob.h"
#include "wn_core_internal.h"
#include "wn_internal.h"
#include "wn_media.h"
#include "core/model/model_internal.h"

/* The builtin page is an embedded .wnui blob parsed once by the same loader
 * the file path uses. Its strings point into kBuiltinBlob, which lives for the
 * whole process; the document itself is cached for the same lifetime. A failed
 * parse is cached too, including its diagnostic: the thread-local error is
 * cleared at the start of every public call, so the message is re-published on
 * each report instead of relying on the previous call leaving it behind. */
static wn_document *g_builtin_document;
static int g_builtin_failed;
static char g_builtin_error[WN_ERROR_CAP];

/* Re-publish the cached loader diagnostic for the failed builtin parse. */
static void builtin_report_failure(void)
{
    if (g_builtin_error[0] != '\0') {
        wn_set_error_raw(g_builtin_error);
    } else {
        wn_set_error("wn_document_builtin: the embedded blob could not be parsed");
    }
}

const wn_document *wn_document_builtin(void)
{
    if (g_builtin_failed) {
        builtin_report_failure();
        return NULL;
    }
    if (g_builtin_document == NULL) {
        wn_document *document = wn_document_load_blob_memory(
            kBuiltinBlob, (size_t)kBuiltinBlobSize);
        if (document == NULL) {
            /* wn_last_error() names the failing header/section; keep a copy so
             * later reports survive wn_clear_error(). */
            const char *message = wn_last_error();
            g_builtin_failed = 1;
            if (message != NULL) {
                size_t length = strlen(message);
                if (length >= sizeof(g_builtin_error)) {
                    length = sizeof(g_builtin_error) - 1;
                }
                memcpy(g_builtin_error, message, length);
                g_builtin_error[length] = '\0';
            }
            builtin_report_failure();
            return NULL;
        }
        document->refs = WN_DOCUMENT_STATIC_REFS;
        g_builtin_document = document;
    }
    return g_builtin_document;
}

int wn_document_is_builtin(const wn_document *document)
{
    /* Compares the cached pointer only: never parses, so callers like
     * retain/release cannot allocate the builtin as a side effect. */
    return document != NULL && document == g_builtin_document;
}

int wn_document_builtin_parsed(void)
{
    return g_builtin_document != NULL;
}

int wn_document_node_count(const wn_document *document)
{
    return document != NULL ? document->node_count : 0;
}

const wn_display_list *wn_core_display_list(const wn_core *core)
{
    return core != NULL ? &core->list : NULL;
}

const wn_rect *wn_core_rects(const wn_core *core, int *count)
{
    if (core == NULL) {
        if (count != NULL) {
            *count = 0;
        }
        return NULL;
    }
    if (count != NULL) {
        *count = core->node_count;
    }
    return core->rects;
}

double wn_core_last_layout_ms(const wn_core *core)
{
    return core != NULL ? core->last_layout_ms : 0.0;
}

/* -------------------------------------------------------------- lifecycle */

wn_core *wn_core_create(const wn_document *document)
{
    wn_core *c;
    int count;
    int capacity;
    int i;
    size_t bytes;
    if (document == NULL) {
        if (g_builtin_failed) {
            /* Report why the embedded builtin is missing rather than whatever
             * unrelated error happened to be pending. */
            builtin_report_failure();
            return NULL;
        }
        wn_set_error("wn_core_create: document is NULL");
        return NULL;
    }
    if (document->node_count <= 0) {
        wn_set_error("wn_core_create: document is empty");
        return NULL;
    }
    c = (wn_core *)calloc(1, sizeof(*c));
    if (c == NULL) {
        wn_set_error("wn_core_create: out of memory for the core");
        return NULL;
    }
    c->doc = document;
    wn_document_retain((wn_document *)document);
    count = document->node_count;
    capacity = count > WN_NODE_MIN_CAPACITY ? count : WN_NODE_MIN_CAPACITY;
    c->node_capacity = capacity;
    c->node_count = count;
    c->live_count = count;
    c->hover = c->press = -1;
    c->width = document->viewport_width;
    c->height = document->viewport_height;

    bytes = (size_t)capacity;
    c->nodes = (UiNode *)calloc(bytes, sizeof(UiNode));
    c->base = (WnNodeBase *)calloc(bytes, sizeof(WnNodeBase));
    c->style = (WnNodeStyle *)calloc(bytes, sizeof(WnNodeStyle));
    c->media = (WnMediaNode *)calloc(bytes, sizeof(WnMediaNode));
    c->names = (const char **)calloc(bytes, sizeof(char *));
    c->generation = (uint32_t *)calloc(bytes, sizeof(uint32_t));
    c->alive = (unsigned char *)calloc(bytes, sizeof(unsigned char));
    c->dynamic_node = (unsigned char *)calloc(bytes, sizeof(unsigned char));
    c->visible = (unsigned char *)calloc(bytes, sizeof(unsigned char));
    c->visible_eff = (unsigned char *)calloc(bytes, sizeof(unsigned char));
    c->state = (unsigned char *)calloc(bytes, sizeof(unsigned char));
    c->parent = (int *)calloc(bytes, sizeof(int));
    c->order_key = (int *)calloc(bytes, sizeof(int));
    c->free_list = (int *)calloc(bytes, sizeof(int));
    c->rects = (wn_rect *)calloc(bytes, sizeof(wn_rect));
    c->clips = (wn_rect *)calloc(bytes, sizeof(wn_rect));
    c->scroll_y = (float *)calloc(bytes, sizeof(float));
    c->scroll_max_y = (float *)calloc(bytes, sizeof(float));
    c->first_child = (int *)calloc(bytes, sizeof(int));
    c->next_sibling = (int *)calloc(bytes, sizeof(int));
    c->prev_sibling = (int *)calloc(bytes, sizeof(int));
    c->last_child = (int *)calloc(bytes, sizeof(int));
    c->paint_items = (WnPaintItem *)calloc(bytes, sizeof(WnPaintItem));
    c->paint_item_capacity = capacity;
    c->text_override = (char **)calloc(bytes, sizeof(char *));
    c->image_override = (char **)calloc(bytes, sizeof(char *));
    c->input_map = (int *)calloc(bytes, sizeof(int));
    c->input_value = (char **)calloc(bytes, sizeof(char *));
    c->input_cursor = (int *)calloc(bytes, sizeof(int));
    c->input_anchor = (int *)calloc(bytes, sizeof(int));
    c->input_scroll = (float *)calloc(bytes, sizeof(float));
    c->class_count = (unsigned char *)calloc(bytes, sizeof(unsigned char));
    c->classes = (char **)calloc(bytes * WN_MAX_CLASSES, sizeof(char *));
    /* Reserved horizontal pair: allocated after the hot layout arrays so the
     * vertical pair and the rest of the arena keep their historical layout. */
    c->scroll_x = (float *)calloc(bytes, sizeof(float));
    c->scroll_max_x = (float *)calloc(bytes, sizeof(float));
    c->vertex_capacity = count * 6;
    c->vertices = (wn_vertex *)calloc((size_t)c->vertex_capacity, sizeof(wn_vertex));
    c->solid_batch_capacity = count > 0 ? count : 1;
    c->solid_batches = (wn_draw_batch *)calloc(
        (size_t)c->solid_batch_capacity, sizeof(wn_draw_batch));
    c->glyph_vertex_capacity = count * 6;
    c->glyph_vertices = (wn_glyph_vertex *)calloc(
        (size_t)c->glyph_vertex_capacity, sizeof(wn_glyph_vertex));
    c->glyph_batch_capacity = count > 0 ? count : 1;
    c->glyph_batches = (wn_draw_batch *)calloc(
        (size_t)c->glyph_batch_capacity, sizeof(wn_draw_batch));
    c->image_vertex_capacity = count * 6;
    c->image_vertices = (wn_image_vertex *)calloc(
        (size_t)c->image_vertex_capacity, sizeof(wn_image_vertex));
    c->image_batch_capacity = count > 0 ? count : 1;
    c->image_batches = (wn_image_batch *)calloc(
        (size_t)c->image_batch_capacity, sizeof(wn_image_batch));
    c->overlay_batch_capacity = count > 0 ? count : 1;
    c->overlay_batches = (wn_draw_batch *)calloc(
        (size_t)c->overlay_batch_capacity, sizeof(wn_draw_batch));

    if (c->nodes == NULL || c->names == NULL || c->generation == NULL ||
        c->alive == NULL ||
        c->base == NULL || c->style == NULL || c->media == NULL ||
        c->dynamic_node == NULL || c->visible == NULL || c->visible_eff == NULL ||
        c->state == NULL ||
        c->parent == NULL || c->order_key == NULL ||
        c->free_list == NULL || c->rects == NULL || c->clips == NULL ||
        c->scroll_x == NULL || c->scroll_y == NULL ||
        c->scroll_max_x == NULL || c->scroll_max_y == NULL ||
        c->first_child == NULL ||
        c->next_sibling == NULL || c->prev_sibling == NULL ||
        c->last_child == NULL || c->paint_items == NULL ||
        c->text_override == NULL || c->image_override == NULL ||
        c->input_map == NULL || c->input_value == NULL || c->input_cursor == NULL ||
        c->input_anchor == NULL || c->input_scroll == NULL ||
        c->class_count == NULL || c->classes == NULL ||
    c->vertices == NULL || c->solid_batches == NULL ||
        c->glyph_vertices == NULL || c->glyph_batches == NULL ||
        c->image_vertices == NULL || c->image_batches == NULL ||
        c->overlay_batches == NULL) {
        wn_set_error("wn_core_create: out of memory for the node arena");
        wn_core_destroy(c);
        return NULL;
    }

    memcpy(c->nodes, document->nodes, (size_t)count * sizeof(UiNode));
    for (i = 0; i < count; ++i) {
        c->base[i].width = c->nodes[i].width;
        c->base[i].height = c->nodes[i].height;
        c->base[i].width_pct = c->nodes[i].width_pct;
        c->base[i].height_pct = c->nodes[i].height_pct;
        memcpy(c->base[i].inset, c->nodes[i].inset,
               sizeof(c->base[i].inset));
        c->base[i].inset_mask = c->nodes[i].inset_mask;
        c->names[i] = document->names[i];
        c->generation[i] = 1;
        c->alive[i] = 1;
        c->visible[i] = 1;
        c->visible_eff[i] = 1;
        /* Blob v6: `disabled` on button/input seeds WN_STATE_DISABLED. */
        c->state[i] = c->nodes[i].initial_state;
        c->parent[i] = c->nodes[i].parent;
        c->order_key[i] = i;
        c->first_child[i] = -1;
        c->next_sibling[i] = -1;
        c->prev_sibling[i] = -1;
        c->last_child[i] = -1;
        c->input_map[i] = -1;
        c->input_cursor[i] = 0;
        c->input_anchor[i] = -1;
        c->input_scroll[i] = 0.0f;
    }
    c->input_focus = -1;
    c->ime_node = -1;
    c->next_order = count;

    c->media_registry = wn_media_registry_create();
    if (c->media_registry == NULL) {
        wn_set_error("wn_core_create: out of memory for the media registry");
        wn_core_destroy(c);
        return NULL;
    }
    c->media_threads = WN_MEDIA_THREADS ? 1 : 0;
    c->media_thread_leaks = 0;
    for (i = 0; i < count; ++i) {
        if (c->nodes[i].kind == R2_NODE_VIDEO) {
            c->media[i].state = WN_MEDIA_STATE_IDLE;
            c->media[i].error = WN_MEDIA_OK;
            c->media[i].volume = 1.0f;
            c->media[i].muted =
                (c->nodes[i].media_flags & WN_MEDIA_FLAG_MUTED) != 0u ? 1u : 0u;
            c->media[i].loop =
                (c->nodes[i].media_flags & WN_MEDIA_FLAG_LOOP) != 0u ? 1u : 0u;
            /* preload>=metadata or autoplay opens on the first media tick;
             * a source-less host-bound node stays IDLE. */
            c->media[i].auto_open =
                (c->nodes[i].media_preload >= WN_MEDIA_PRELOAD_METADATA ||
                 (c->nodes[i].media_flags & WN_MEDIA_FLAG_AUTOPLAY) != 0u)
                    ? 1u
                    : 0u;
        } else {
            c->media[i].volume = 1.0f;
        }
    }

    build_hierarchy(c);
    c->text_atlas = wn_text_atlas_create(NULL, 0, 0);
    if (c->text_atlas == NULL) {
        wn_set_error("wn_core_create: out of memory for the text atlas");
        wn_core_destroy(c);
        return NULL;
    }
    if (build_input_state(c) != 0) {
        wn_set_error("wn_core_create: cannot build the input spec");
        wn_core_destroy(c);
        return NULL;
    }
    layout_page(c, (float)c->width, (float)c->height);
    wn_core_build_display_list(c);
    return c;
}

/* ------------------------------------------------- geometry (v6/v7) */

int wn_core_set_image(wn_core *core, int node, const char *path)
{
    char *copy;
    UiNode *n;
    if (core == NULL || !wn_core_node_is_alive(core, node) || path == NULL ||
        path[0] == '\0') {
        return -1;
    }
    n = &core->nodes[node];
    if (n->kind != R2_NODE_IMAGE) {
        return 1;
    }
    copy = wn_strdup_(path);
    if (copy == NULL) {
        return -2;
    }
    wn_free_(core->image_override[node]);
    core->image_override[node] = copy;
    wn_model_mark_dirty(core);
    return 0;
}

/* ABI v6: the host knows the new file's pixel size after wn_core_set_image.
 * The mutable node copy carries the intrinsic size used by layout/object-fit,
 * so updating it and marking layout dirty is enough. (0,0) means unknown. */
int wn_core_set_image_size(wn_core *core, int node, float width, float height)
{
    UiNode *n;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(width) || !isfinite(height) || width < 0.0f || height < 0.0f) {
        return -1;
    }
    n = &core->nodes[node];
    if (n->kind != R2_NODE_IMAGE) {
        return 1;
    }
    n->image_width = width;
    n->image_height = height;
    wn_model_mark_dirty(core);
    return 0;
}

/* ABI v7: restore one horizontal/vertical inset pair (left/right or top/bottom)
 * from the compiled snapshot, including the percentage bits. */
static void restore_inset_axis(UiNode *n, const WnNodeBase *base,
                               int side, int opposite)
{
    unsigned int pair = (1u << side) | (1u << opposite) |
                        (1u << (4 + side)) | (1u << (4 + opposite));
    n->inset[side] = base->inset[side];
    n->inset[opposite] = base->inset[opposite];
    n->inset_mask = (n->inset_mask & ~pair) | (base->inset_mask & pair);
}

/* ABI v7: declare one inset side in px and clear the opposite side plus any
 * percentage flag on that axis, matching a CSS `left`/`top` declaration. */
static void set_inset_axis(UiNode *n, int side, int opposite, float value)
{
    unsigned int clear = (1u << opposite) | (1u << (4 + opposite)) |
                         (1u << (4 + side));
    n->inset[side] = value;
    n->inset_mask = (n->inset_mask & ~clear) | (1u << side);
}

/* ABI v7: runtime width/height override. A negative size (including WN_AUTO)
 * restores the compiled value for that axis, including a compiled percentage.
 * Explicit sizes must be finite and non-negative. */
int wn_core_set_size(wn_core *core, int node, float width, float height)
{
    UiNode *n;
    const WnNodeBase *base;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(width) || !isfinite(height)) {
        return -1;
    }
    n = &core->nodes[node];
    base = &core->base[node];
    if (width < 0.0f) {
        n->width = base->width;
        n->width_pct = base->width_pct;
    } else {
        n->width = width;
        n->width_pct = 0.0f;
    }
    if (height < 0.0f) {
        n->height = base->height;
        n->height_pct = base->height_pct;
    } else {
        n->height = height;
        n->height_pct = 0.0f;
    }
    wn_model_mark_dirty(core);
    return 0;
}

/* ABI v8 (additive): runtime percentage size override. The percentage is
 * resolved by layout against the same basis a compiled `width: %` uses (the
 * containing block's content box), so a window resize re-resolves it with no
 * host call. WN_AUTO restores the compiled px/percentage pair of that axis;
 * any other negative value and every non-finite value are rejected.
 *
 * Zero is legal and means a zero-sized axis. The blob/layout contract uses
 * width_pct == 0 as "no percentage" (a compiled `0%` behaves that way too), so
 * an explicit 0% is stored as the 0 px size it resolves to: the geometry is
 * identical and no blob or layout rule has to change. */
int wn_core_set_size_pct(wn_core *core, int node, float width_pct,
                         float height_pct)
{
    UiNode *n;
    const WnNodeBase *base;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(width_pct) || !isfinite(height_pct)) {
        return -1;
    }
    if ((width_pct < 0.0f && width_pct != WN_AUTO) ||
        (height_pct < 0.0f && height_pct != WN_AUTO)) {
        return -1;
    }
    n = &core->nodes[node];
    base = &core->base[node];
    if (width_pct == WN_AUTO) {
        n->width = base->width;
        n->width_pct = base->width_pct;
    } else if (width_pct == 0.0f) {
        n->width = 0.0f;
        n->width_pct = 0.0f;
    } else {
        n->width = -1.0f;
        n->width_pct = width_pct;
    }
    if (height_pct == WN_AUTO) {
        n->height = base->height;
        n->height_pct = base->height_pct;
    } else if (height_pct == 0.0f) {
        n->height = 0.0f;
        n->height_pct = 0.0f;
    } else {
        n->height = -1.0f;
        n->height_pct = height_pct;
    }
    wn_model_mark_dirty(core);
    return 0;
}

/* ABI v7: runtime left/top override for a positioned node. WN_AUTO restores
 * the compiled left/right pair on the horizontal axis and top/bottom on the
 * vertical one; an explicit value clears the opposite side and its percentage
 * flag. A static node has no containing-block offset to override, so it is
 * rejected instead of silently mutating an in-flow box. */
int wn_core_set_position(wn_core *core, int node, float x, float y)
{
    UiNode *n;
    const WnNodeBase *base;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(x) || !isfinite(y)) {
        return -1;
    }
    n = &core->nodes[node];
    if (n->position == R2_POSITION_STATIC) {
        return 1;
    }
    base = &core->base[node];
    if (x == WN_AUTO) {
        restore_inset_axis(n, base, 3, 1);
    } else {
        set_inset_axis(n, 3, 1, x);
    }
    if (y == WN_AUTO) {
        restore_inset_axis(n, base, 0, 2);
    } else {
        set_inset_axis(n, 0, 2, y);
    }
    wn_model_mark_dirty(core);
    return 0;
}

/* ------------------------------------------------- style overrides (v7) */

/* Same limits the blob loader applies to a compiled family: a real name, not a
 * control sequence, and short enough for the text backend's fixed buffer.
 * Unknown families are accepted and resolved by the backend's normal fallback,
 * exactly like a compiled `font-family` stack. */
static int style_family_valid(const char *family)
{
    const unsigned char *p;
    size_t length = 0;
    if (family == NULL || family[0] == '\0') {
        return 0;
    }
    for (p = (const unsigned char *)family; *p != '\0'; ++p) {
        if (*p < 0x20u || *p == 0x7Fu) {
            return 0;
        }
        if (++length > 95u) {
            return 0;
        }
    }
    return 1;
}

const WnNodeStyle *wn_core_style_nearest(const wn_core *c, int node,
                                         unsigned int field)
{
    int walk;
    if (c == NULL || c->style == NULL || c->style_active == 0 || node < 0 ||
        node >= c->node_count) {
        return NULL;
    }
    for (walk = node; walk >= 0; walk = c->parent[walk]) {
        if ((c->style[walk].fields & field) != 0u) {
            return &c->style[walk];
        }
    }
    return NULL;
}

const char *wn_core_node_font_family(const wn_core *core, int node)
{
    const WnNodeStyle *style;
    if (core == NULL || node < 0 || node >= core->node_count) {
        return NULL;
    }
    style = wn_core_style_nearest(core, node, WN_STYLE_FONT_FAMILY);
    return style != NULL ? style->font_family : core->nodes[node].font_family;
}

float wn_core_node_font_size(const wn_core *core, int node)
{
    const WnNodeStyle *style;
    if (core == NULL || node < 0 || node >= core->node_count) {
        return 0.0f;
    }
    style = wn_core_style_nearest(core, node, WN_STYLE_FONT_SIZE);
    return style != NULL ? style->font_size : core->nodes[node].font_size;
}

int wn_core_set_color(wn_core *core, int node, uint32_t argb)
{
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    core->style[node].text_color = argb;
    core->style[node].fields |= WN_STYLE_TEXT_COLOR;
    core->style_active = 1;
    core->dirty = 1;
    return 0;
}

int wn_core_set_background(wn_core *core, int node, uint32_t argb)
{
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    core->style[node].background = argb;
    core->style[node].fields |= WN_STYLE_BACKGROUND;
    core->style_active = 1;
    core->dirty = 1;
    return 0;
}

int wn_core_set_font_family(wn_core *core, int node, const char *family)
{
    char *copy = NULL;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (family != NULL) {
        if (!style_family_valid(family)) {
            return -1;
        }
        copy = wn_strdup_(family);
        if (copy == NULL) {
            return -2;
        }
    }
    wn_free_(core->style[node].font_family);
    core->style[node].font_family = copy;
    if (copy != NULL) {
        core->style[node].fields |= WN_STYLE_FONT_FAMILY;
        core->style_active = 1;
    } else {
        core->style[node].fields &= ~(unsigned int)WN_STYLE_FONT_FAMILY;
    }
    wn_model_mark_dirty(core);
    return 0;
}

int wn_core_set_font_size(wn_core *core, int node, float size)
{
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (size == WN_AUTO) {
        core->style[node].fields &= ~(unsigned int)WN_STYLE_FONT_SIZE;
        core->style[node].font_size = 0.0f;
    } else {
        if (!isfinite(size) || size < WN_BLOB_MIN_FONT_SIZE ||
            size > WN_BLOB_MAX_FONT_SIZE) {
            return -1;
        }
        core->style[node].font_size = size;
        core->style[node].fields |= WN_STYLE_FONT_SIZE;
        core->style_active = 1;
    }
    wn_model_mark_dirty(core);
    return 0;
}

int wn_core_set_font_weight(wn_core *core, int node, int weight)
{
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (weight == 0) {
        core->style[node].fields &= ~(unsigned int)WN_STYLE_FONT_WEIGHT;
        core->style[node].font_weight = 0;
    } else {
        if (weight < 100 || weight > 900) {
            return -1;
        }
        core->style[node].font_weight = weight;
        core->style[node].fields |= WN_STYLE_FONT_WEIGHT;
        core->style_active = 1;
    }
    wn_model_mark_dirty(core);
    return 0;
}

int wn_core_reset_style(wn_core *core, int node, unsigned int fields)
{
    if (core == NULL || !wn_core_node_is_alive(core, node) || fields == 0u ||
        (fields & ~(unsigned int)WN_STYLE_ALL) != 0u) {
        return -1;
    }
    if ((fields & WN_STYLE_FONT_FAMILY) != 0u) {
        wn_free_(core->style[node].font_family);
        core->style[node].font_family = NULL;
    }
    core->style[node].fields &= ~fields;
    wn_model_mark_dirty(core);
    return 0;
}

/* App-wide typography layer. Clearing needs no allocation; setting pre-copies
 * one family string per target so a partial OOM cannot leave half the subtree
 * changed. */
int wn_core_set_font_family_tree(wn_core *core, int node, const char *family,
                                 int recursive)
{
    int *ids;
    char **copies = NULL;
    int count = 0;
    int i;

    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (family != NULL && !style_family_valid(family)) {
        return -1;
    }
    if (recursive) {
        ids = (int *)malloc((size_t)core->node_count * sizeof(int));
        if (ids == NULL) {
            return -2;
        }
        wn_model_collect_subtree(core, node, ids, &count);
    } else {
        ids = (int *)malloc(sizeof(int));
        if (ids == NULL) {
            return -2;
        }
        ids[0] = node;
        count = 1;
    }
    if (family != NULL) {
        copies = (char **)calloc((size_t)count, sizeof(char *));
        if (copies == NULL) {
            free(ids);
            return -2;
        }
        for (i = 0; i < count; ++i) {
            copies[i] = wn_strdup_(family);
            if (copies[i] == NULL) {
                int j;
                for (j = 0; j < i; ++j) {
                    wn_free_(copies[j]);
                }
                free(copies);
                free(ids);
                return -2;
            }
        }
    }
    for (i = 0; i < count; ++i) {
        int target = ids[i];
        wn_free_(core->style[target].font_family);
        core->style[target].font_family =
            copies != NULL ? copies[i] : NULL;
        if (copies != NULL) {
            core->style[target].fields |= WN_STYLE_FONT_FAMILY;
        } else {
            core->style[target].fields &= ~(unsigned int)WN_STYLE_FONT_FAMILY;
        }
    }
    if (copies != NULL) {
        core->style_active = 1;
    }
    free(copies);
    free(ids);
    wn_model_mark_dirty(core);
    return 0;
}

int wn_core_clone(wn_core *core, int template_node, int parent)
{
    int *src_ids;
    int *new_ids;
    int *map;
    int count = 0;
    int i;
    int result = -1;
    int oom = 0;
    int slots;
    char name[64];
    if (core == NULL || !wn_core_node_is_alive(core, template_node) ||
        !wn_core_node_is_alive(core, parent)) {
        return -1;
    }
    slots = core->node_count;
    src_ids = (int *)malloc((size_t)slots * sizeof(int));
    new_ids = (int *)malloc((size_t)slots * sizeof(int));
    map = (int *)malloc((size_t)slots * sizeof(int));
    if (src_ids == NULL || new_ids == NULL || map == NULL) {
        free(src_ids);
        free(new_ids);
        free(map);
        return -2;
    }
    wn_model_collect_subtree(core, template_node, src_ids, &count);
    if (count <= 0 || core->live_count + count > WN_NODE_MAX_CAPACITY) {
        free(src_ids);
        free(new_ids);
        free(map);
        return -2;
    }
    /* Grow once for the whole subtree instead of per slot. */
    if (wn_model_arena_reserve(core, core->live_count + count) != 0) {
        free(src_ids);
        free(new_ids);
        free(map);
        return -2;
    }
    for (i = 0; i < slots; ++i) {
        map[i] = -1;
    }
    for (i = 0; i < count; ++i) {
        map[src_ids[i]] = i;
    }
    for (i = 0; i < count; ++i) {
        new_ids[i] = wn_model_arena_alloc(core);
        if (new_ids[i] < 0) {
            while (i > 0) {
                wn_model_arena_release(core, new_ids[--i]);
            }
            free(src_ids);
            free(new_ids);
            free(map);
            return -2;
        }
    }
    for (i = 0; i < count; ++i) {
        int src = src_ids[i];
        int dst = new_ids[i];
        int src_parent = core->parent[src];
        core->nodes[dst] = core->nodes[src];
        core->nodes[dst].parent = -1;
        core->base[dst] = core->base[src];
        core->style[dst] = core->style[src];
        core->style[dst].font_family = NULL;
        /* A clone copies media intent (src/poster/flags/preload) but never the
         * session: it starts in IDLE with no playback. */
        core->media[dst].state = WN_MEDIA_STATE_IDLE;
        core->media[dst].error = WN_MEDIA_OK;
        core->media[dst].position_us = 0;
        core->media[dst].duration_us = 0;
        core->media[dst].stream_flags = 0;
        core->media[dst].volume = core->media[src].volume;
        core->media[dst].muted = core->media[src].muted;
        core->media[dst].loop = core->media[src].loop;
        core->media[dst].source_override = NULL;
        if (core->media[src].source_override != NULL) {
            core->media[dst].source_override =
                wn_strdup_(core->media[src].source_override);
            if (core->media[dst].source_override == NULL) {
                oom = 1;
            }
        }
        if (core->style[src].font_family != NULL) {
            core->style[dst].font_family =
                wn_strdup_(core->style[src].font_family);
            if (core->style[dst].font_family == NULL) {
                oom = 1;
            }
        }
        if (core->style[dst].fields != 0u) {
            core->style_active = 1;
        }
        core->parent[dst] = (src_parent >= 0 && map[src_parent] >= 0)
                                ? new_ids[map[src_parent]]
                                : parent;
        if (i == 0) {
            core->parent[dst] = parent;
        }
        core->nodes[dst].parent = core->parent[dst];
        core->visible[dst] = core->visible[src];
        snprintf(name, sizeof(name), "clone#%d", core->clone_serial++);
        core->names[dst] = wn_strdup_(name);
        if (core->names[dst] == NULL) {
            for (i = 0; i < count; ++i) {
                wn_model_arena_release(core, new_ids[i]);
            }
            free(src_ids);
            free(new_ids);
            free(map);
            return -2;
        }
        core->dynamic_node[dst] = 1;
        if (core->text_override[src] != NULL &&
            (core->text_override[dst] = wn_strdup_(core->text_override[src])) == NULL) {
            oom = 1;
        }
        if (core->image_override[src] != NULL &&
            (core->image_override[dst] = wn_strdup_(core->image_override[src])) == NULL) {
            oom = 1;
        }
        /* A cloned input shares the template's glyph pool but gets its own
         * editable copy of the value. */
        core->input_map[dst] = core->input_map[src];
        if (core->input_map[src] >= 0) {
            const char *source_value =
                core->input_value[src] != NULL ? core->input_value[src] : "";
            core->input_value[dst] = input_alloc_value(source_value);
            if (core->input_value[dst] == NULL) {
                oom = 1;
            }
            core->input_cursor[dst] = core->input_cursor[src];
            core->input_anchor[dst] = core->input_anchor[src];
            core->input_scroll[dst] = core->input_scroll[src];
        }
        core->class_count[dst] = core->class_count[src];
        for (int k = 0; k < core->class_count[src] && k < WN_MAX_CLASSES; ++k) {
            core->classes[dst * WN_MAX_CLASSES + k] =
                wn_strdup_(core->classes[src * WN_MAX_CLASSES + k]);
            if (core->classes[dst * WN_MAX_CLASSES + k] == NULL) {
                oom = 1;
            }
        }
        if (oom) {
            for (i = 0; i < count; ++i) {
                wn_model_arena_release(core, new_ids[i]);
            }
            free(src_ids);
            free(new_ids);
            free(map);
            return -2;
        }
    }
    /* Link the new nodes only after every payload copy succeeded. Pre-order
     * allocation means a node's parent is already linked when it is reached,
     * so appending at the tail preserves sibling order in O(1) per node. */
    for (i = 0; i < count; ++i) {
        wn_model_link_child(core, core->parent[new_ids[i]], new_ids[i]);
    }
    wn_model_mark_dirty(core);
    result = new_ids[0];
    free(src_ids);
    free(new_ids);
    free(map);
    return result;
}

int wn_core_remove(wn_core *core, int node)
{
    int *ids;
    int count = 0;
    int i;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (core->parent[node] < 0) {
        return -1; /* root */
    }
    ids = (int *)malloc((size_t)core->node_count * sizeof(int));
    if (ids == NULL) {
        return -2;
    }
    wn_model_collect_subtree(core, node, ids, &count);
    /* Detach the whole subtree with one O(1) unlink; the released slots keep
     * their internal links until wn_model_arena_release() resets them. */
    wn_model_unlink_child(core, node);
    for (i = 0; i < count; ++i) {
        core->state[ids[i]] = 0;
        if (core->hover == ids[i]) core->hover = -1;
        if (core->press == ids[i]) core->press = -1;
    }
    for (i = count - 1; i >= 0; --i) {
        wn_model_arena_release(core, ids[i]);
    }
    wn_core_refresh_focus_within(core);
    free(ids);
    wn_model_mark_dirty(core);
    return 0;
}

int wn_core_clear_children(wn_core *core, int node)
{
    int child;
    int result = 0;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    child = core->first_child[node];
    while (child >= 0) {
        int next = core->next_sibling[child];
        int status = wn_core_remove(core, child);
        if (status != 0) {
            result = status;
        }
        child = next;
    }
    return result;
}

static int is_ancestor(const wn_core *c, int maybe_ancestor, int node)
{
    int walk = node;
    while (walk >= 0) {
        if (walk == maybe_ancestor) {
            return 1;
        }
        walk = c->parent[walk];
    }
    return 0;
}

int wn_core_append(wn_core *core, int parent, int child)
{
    if (core == NULL || !wn_core_node_is_alive(core, parent) ||
        !wn_core_node_is_alive(core, child)) {
        return -1;
    }
    if (parent == child || is_ancestor(core, child, parent)) {
        return -1;
    }
    if (core->parent[child] < 0) {
        return -1; /* document root */
    }
    wn_model_unlink_child(core, child);
    core->order_key[child] = core->next_order++;
    wn_model_link_child(core, parent, child);
    wn_core_refresh_focus_within(core);
    wn_model_mark_dirty(core);
    return 0;
}

void wn_core_destroy(wn_core *core)
{
    int i;
    const wn_document *document;
    if (core == NULL) {
        return;
    }
    /* Destroying a core that still owns the platform IME must release it, or
     * the host keeps an attached context for a field that no longer exists.
     * Clearing the focus after the abort keeps wn_model_free_payload() from
     * blurring a second time for the focused slot. */
    wn_core_ime_abort(core);
    core->input_focus = -1;
    document = core->doc;
    /* Close every media session while the renderer sink is still alive; the
     * view clears the sink before destroying the backend. */
    wn_core_media_shutdown(core);
    if (core->nodes != NULL) {
        for (i = 0; i < core->node_count; ++i) {
            if (core->alive != NULL && core->alive[i]) {
                wn_model_free_payload(core, i);
            }
        }
    }
    wn_free_(core->nodes);
    wn_free_(core->base);
    wn_free_(core->style);
    wn_free_(core->media);
    wn_free_((void *)core->names);
    wn_free_(core->generation);
    wn_free_(core->alive);
    wn_free_(core->dynamic_node);
    wn_free_(core->visible);
    wn_free_(core->visible_eff);
    wn_free_(core->state);
    wn_free_(core->parent);
    wn_free_(core->order_key);
    wn_free_(core->free_list);
    wn_free_(core->rects);
    wn_free_(core->clips);
    wn_free_(core->scroll_x);
    wn_free_(core->scroll_y);
    wn_free_(core->scroll_max_x);
    wn_free_(core->scroll_max_y);
    wn_free_(core->first_child);
    wn_free_(core->next_sibling);
    wn_free_(core->prev_sibling);
    wn_free_(core->last_child);
    wn_free_(core->paint_items);
    wn_free_(core->paint_layers);
    wn_free_(core->paint_commands);
    wn_free_(core->paint_draws);
    wn_free_(core->text_override);
    wn_free_(core->image_override);
    wn_free_(core->input_map);
    wn_free_(core->input_value);
    wn_free_(core->input_cursor);
    wn_free_(core->input_anchor);
    wn_free_(core->input_scroll);
    wn_free_(core->input_records);
    wn_text_atlas_destroy(core->text_atlas);
    wn_free_(core->classes);
    wn_free_(core->class_count);
    wn_free_(core->vertices);
    wn_free_(core->solid_batches);
    wn_free_(core->glyph_vertices);
    wn_free_(core->glyph_batches);
    wn_free_(core->image_vertices);
    wn_free_(core->image_batches);
    wn_free_(core->video_batches);
    wn_free_(core->overlay_batches);
    wn_media_registry_destroy(core->media_registry);
    wn_free_(core);
    wn_document_release((wn_document *)document);
}
