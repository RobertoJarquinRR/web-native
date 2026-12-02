/*
 * wn_core_internal.h - state shared by the core translation units.
 *
 * One struct per core instance, the compiled input spec, the style macros and
 * the helpers that more than one core module calls. Everything else stays
 * static in the file that owns it.
 */
#ifndef WN_CORE_INTERNAL_H
#define WN_CORE_INTERNAL_H

#include <stdint.h>

#include "document/wn_blob.h"
#include "document/wn_document_internal.h"
#include "text/text_atlas.h"
#include "wn_core.h"
#include "wn_media.h"
#include "wn_media_session.h"

/* The on-disk node record is a fixed contract shared with the Rust writer and
 * the blob loader. A field added without bumping both sides must fail here. */
/* Blob v8 appends the per-node class mask (14 * 4 = 56 bytes); blob v9 appends
 * four 16-byte min/max boxes; blob v10 appends a 24-byte fill descriptor and
 * the 8-byte aspect-ratio field: 252 + 56 + 64 + 24 + 8 = 404. */
_Static_assert(sizeof(WnBlobNode) == 404, "WnBlobNode must stay 404 bytes (v10)");

#define WN_MAX_CLASSES 8

/* Clear one state bit without a truncating constant cast (MSVC /W4 warns on
 * `(unsigned char)~WN_STATE_x`). */
#define WN_STATE_CLEAR(value, bit)                                           \
    ((unsigned char)((value) & (unsigned char)(0xFFu ^ (unsigned int)(bit))))

/* The node arena starts at WN_NODE_MIN_CAPACITY slots and grows on demand in
 * 1.5x steps, so a host can materialise large lists. WN_NODE_MAX_CAPACITY keeps
 * the int index arithmetic and the per-array byte sizes bounded. */
#define WN_NODE_MIN_CAPACITY 512
#define WN_NODE_MAX_CAPACITY (1 << 20)

/* 2x3 affine matrix in view pixels:
 *   x' = m0*x + m2*y + m4
 *   y' = m1*x + m3*y + m5
 * Identity is {1,0,0,1,0,0}. Only the geometry helpers consume it; the clip
 * rect in WnPaintItem stays screen-space (see the paint list notes below). */
typedef struct {
    float m0, m1, m2, m3, m4, m5;
} wn_transform;

#define WN_TRANSFORM_IDENTITY_INIT {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}

/* One entry of the ordered paint list built after layout. Today every item is
 * identity (layer 0, opacity 1, identity transform), so the batches it drives
 * are byte-identical to the historical DFS order. The fields exist so
 * z-index/transform/opacity lanes can change one value without re-plumbing the
 * builders:
 *   - clip: the node's screen-space scissor from compute_clips(). Transform is
 *     applied to geometry only; a transformed node stays clipped by its
 *     axis-aligned parent clip until the clipping lane lands.
 *   - layer: group layer id from the command list; 0 is the root layer. The
 *     stable sort by layer is a no-op for opacity-free pages, where every item
 *     stays 0.
 *   - opacity: direct-alpha factor for items on the flat path and the fallback
 *     when the layer cap is reached. A group root keeps 1 here because its
 *     layer carries the opacity. Multiplied into solid and glyph alpha and into
 *     the image vertex alpha.
 *   - transform: applied to solid/shadow/glyph/image vertex positions in pixel
 *     space before the clip-space projection.
 * Synthetic passes (input decorations, scrollbars) are not nodes and stay
 * post-passes in paint.c and paint/overlay.c; they borrow the owning item's
 * clip and attrs. */
typedef struct {
    int node;
    wn_rect clip;
    int layer;
    float opacity;
    wn_transform transform;
} WnPaintItem;

/* Blob v8 runtime class overlay (step 2).
 *
 * The compiled UiNode.class_mask is a document fact. This record is the
 * runtime side: the classes a host enabled, the property fields the overlay
 * materialised into the mutable node, and the inline geometry overrides that
 * must survive a class recompute. The compiled style is the base (read from
 * the document for compiled nodes, from the clone snapshot for dynamic ones),
 * so clearing every class restores it exactly. */
enum {
    WN_CLASS_FIELD_BACKGROUND   = 1u << 0,
    WN_CLASS_FIELD_TEXT_COLOR   = 1u << 1,
    WN_CLASS_FIELD_BORDER_COLOR = 1u << 2,
    WN_CLASS_FIELD_FONT_WEIGHT  = 1u << 3,
    WN_CLASS_FIELD_FONT_SIZE    = 1u << 4,
    WN_CLASS_FIELD_FONT_FAMILY  = 1u << 5,
    WN_CLASS_FIELD_LINE_HEIGHT  = 1u << 6,
    WN_CLASS_FIELD_TEXT_ALIGN   = 1u << 7,
    WN_CLASS_FIELD_TEXT_OVERFLOW = 1u << 8,
    WN_CLASS_FIELD_ALL          = 0x1FFu
};

enum {
    WN_CLASS_GEOM_WIDTH   = 1u << 0,
    WN_CLASS_GEOM_HEIGHT  = 1u << 1,
    WN_CLASS_GEOM_INSET_X = 1u << 2,
    WN_CLASS_GEOM_INSET_Y = 1u << 3
};

typedef struct {
    uint32_t mask[WN_MAX_DOC_CLASS_WORDS]; /* runtime-enabled class ids */
    uint32_t fields;   /* WN_CLASS_FIELD_* set by the class overlay */
    uint32_t geom;     /* WN_CLASS_GEOM_* host geometry overrides */
    float width;       /* host width override (percentage cleared) */
    float height;      /* host height override (percentage cleared) */
    float inset[4];    /* host inset pair values, top/right/bottom/left */
    uint32_t inset_mask; /* host inset declared/percentage bits per axis */
} WnNodeClass;

/* One active rule in cascade order: specificity then RULES array index. The
 * array index is the source order the format preserves (class id ascending,
 * declaration order inside a class). */
typedef struct {
    uint16_t specificity;
    uint32_t index;
} WnClassRuleOrder;

/* ui-tree/3 text input. Only the spec lives in the document; the text is
 * shaped and rasterized by the runtime like any other string. */
typedef struct {
    int node;
    const char *placeholder;
    int max_length;
} WnInputRecord;

#define WN_INPUT_MAX_BYTES 255
#define WN_INPUT_FOCUS_COLOR 0xFF3B82F6u
#define WN_INPUT_SELECTION_COLOR 0x663B82F6u
#define WN_INPUT_PLACEHOLDER_COLOR 0xFF6B7785u
#define WN_INPUT_CARET_WIDTH 2.0f

/* The runtime always carries the E1/CSS style extras (UI_STYLE_EXTRAS is set
 * by wn_document_format.h). Blob v2 writes every field, so pages that do not
 * use them keep the zero defaults and their geometry stays byte-identical. */
#define WN_TEXT_ALIGN(n) ((n)->text_align)
#define WN_LINE_HEIGHT(n) ((n)->line_height)
#define WN_MARGIN_AUTO(n, bit) ((((n)->margin_auto) >> (bit)) & 1)
/* 1 = border-box (width/height include padding); 0 = content-box (CSS
 * default). Pages that don't declare box-sizing keep the browser behaviour. */
#define WN_BOX_SIZING(n) ((n)->box_sizing)
#define WN_FLEX_GROW(n) ((n)->flex_grow)
#define WN_FLEX_SHRINK(n) ((n)->flex_shrink)
#define WN_FLEX_BASIS(n) ((n)->flex_basis)

/* Outer (border-box) width/height of the declared size. */
#define WN_DECL_W(n) ((WN_BOX_SIZING(n)) ? 0.0f : ((n)->padding[1] + (n)->padding[3]))
#define WN_DECL_H(n) ((WN_BOX_SIZING(n)) ? 0.0f : ((n)->padding[0] + (n)->padding[2]))

/* Blob v10 calc(): the px lane is an offset added to the percentage lane.
 * Without a positive percentage the flag is inert, so a runtime size override
 * that clears width_pct keeps the historical px rule. */
#define WN_WIDTH_CALC(n) \
    (((n)->calc_flags & WN_BLOB_CALC_WIDTH) != 0u && (n)->width_pct > 0.0f)
#define WN_HEIGHT_CALC(n) \
    (((n)->calc_flags & WN_BLOB_CALC_HEIGHT) != 0u && (n)->height_pct > 0.0f)

/* Blob v4 positioning. `inset` order is top,right,bottom,left. */
#define WN_POSITION(n) ((n)->position)
#define WN_IS_ABSOLUTE(n) ((n)->position == R2_POSITION_ABSOLUTE)
#define WN_IS_FIXED(n) ((n)->position == R2_POSITION_FIXED)
#define WN_IS_STICKY(n) ((n)->position == R2_POSITION_STICKY)
/* absolute and fixed both leave normal flow; sticky does not. */
#define WN_IS_OUT_OF_FLOW(n) \
    ((n)->position == R2_POSITION_ABSOLUTE || (n)->position == R2_POSITION_FIXED)
#define WN_IS_POSITIONED(n) ((n)->position != R2_POSITION_STATIC)
#define WN_INSET_SET(n, side) ((((n)->inset_mask) >> (side)) & 1u)
#define WN_INSET_PCT(n, side) ((((n)->inset_mask) >> (4u + (unsigned)(side))) & 1u)

#ifndef R2_NODE_INPUT
#define R2_NODE_INPUT 5
#endif

/* ABI v7: compiled geometry restored by the WN_AUTO sentinel of the runtime
 * layout overrides. Clones copy the template's base, so "auto" restores the
 * clone's own starting geometry instead of the template handle's current one. */
typedef struct {
    float width, height;
    float width_pct, height_pct;
    float inset[4];
    unsigned int inset_mask;
    unsigned char calc_flags; /* blob v10: WN_BLOB_CALC_WIDTH/_HEIGHT */
} WnNodeBase;

/* ABI v7 style lane: per-slot presence bits plus the override values. The
 * compiled UiNode is never mutated, so clearing a bit naturally restores the
 * compiled value (and inherited fields fall back to the nearest ancestor
 * override, then the compiled node). `font_family` is an owned copy. */
typedef struct {
    unsigned int fields;         /* WN_STYLE_* presence mask */
    uint32_t text_color;         /* WN_STYLE_TEXT_COLOR */
    uint32_t background;         /* WN_STYLE_BACKGROUND */
    char *font_family;           /* WN_STYLE_FONT_FAMILY, owned */
    float font_size;             /* WN_STYLE_FONT_SIZE */
    int font_weight;             /* WN_STYLE_FONT_WEIGHT */
} WnNodeStyle;

struct wn_core {
    const wn_document *doc;

    /* Mutable node arena. [0, compiled_count) are copies of the compiled nodes;
     * slots from compiled_count up are cloned at runtime. Removed slots are
     * recycled through free_list; generation[i] invalidates handles that were
     * issued before the slot was reused. */
    UiNode *nodes;
    WnNodeBase *base;            /* compiled size/inset snapshot per slot */
    WnNodeStyle *style;          /* ABI v7 runtime style overrides per slot */
    WnMediaNode *media;          /* ABI v8 media state per slot */
    int style_active;            /* 1 once any override was set (fast path) */
    const char **names;          /* compiled names are borrowed from wn_document */
    int node_count;              /* high-water mark */
    int live_count;
    int node_capacity;
    uint32_t *generation;
    unsigned char *alive;
    unsigned char *dynamic_node;
    unsigned char *visible;
    unsigned char *visible_eff;
    /* ABI v6: WN_STATE_HOVER|PRESS|SELECTED bits per slot. hover/press below
     * cache the single pointer-driven node; selected is read from this mask so
     * several nodes can stay selected. */
    unsigned char *state;
    int *parent;
    int *order_key;
    int next_order;
    int *free_list;
    int free_count;
    int clone_serial;
    int hierarchy_rebuilds;      /* build_hierarchy() calls; diagnostics */

    wn_rect *rects;
    wn_rect *clips;
    int *first_child;
    int *next_sibling;
    int *prev_sibling;
    int *last_child;

    /* Wheel/trackpad offsets per axis. scroll_max_* is the bound the layout
     * pass computes. Horizontal is reserved in this lane: layout keeps
     * scroll_max_x at 0 for every node, so the x half of the scroll service is
     * inert while the vertical behaviour stays exactly as it was. */
    float *scroll_x;
    float *scroll_y;
    float *scroll_max_x;
    float *scroll_max_y;

    int hover;
    int press;

    wn_vertex *vertices;
    int vertex_count;
    int vertex_capacity;
    wn_draw_batch *solid_batches;
    int solid_batch_count;
    int solid_batch_capacity;

    /* Blob v10 gradient descriptors, one per gradient quad emitted into the
     * solid vertex stream. Grown on demand; reset at the start of every
     * display-list build and published through wn_display_list.gradients. */
    wn_gradient *gradients;
    int gradient_count;
    int gradient_capacity;

    wn_glyph_vertex *glyph_vertices;
    int glyph_vertex_count;
    int glyph_vertex_capacity;
    wn_draw_batch *glyph_batches;
    int glyph_batch_count;
    int glyph_batch_capacity;

    wn_image_vertex *image_vertices;
    int image_vertex_count;
    int image_vertex_capacity;
    wn_image_batch *image_batches;
    int image_batch_count;
    int image_batch_capacity;

    /* ABI v8: `<video>` frame batches. Vertices live in image_vertices; the
     * batch only adds the texture id, pixel format and flags. */
    wn_video_batch *video_batches;
    int video_batch_count;
    int video_batch_capacity;

    /* E8 native <video controls>. The quads share `vertices` and are recorded
     * in a separate batch list drawn after video frames. */
    wn_draw_batch *overlay_batches;
    int overlay_batch_count;
    int overlay_batch_capacity;

    wn_display_list list;

    int width;
    int height;
    double last_layout_ms;

    char **text_override;
    char **image_override;

    char **classes;
    unsigned char *class_count;

    /* Blob v8 runtime class cascade. class_state is per slot; class_base holds
     * a style snapshot only for dynamic nodes (compiled nodes read the
     * document), and class_order is the reusable cascade scratch. */
    WnNodeClass *class_state;
    UiNode **class_base;
    WnClassRuleOrder *class_order;
    int class_order_capacity;
    int layout_passes;
    int display_builds;          /* wn_core_build_display_list() calls */

    /* Blob v10 runtime tokens. The loader already validated the ids; this
     * layer keeps the declarations grouped by token for a change and the
     * per-token override strings.
     *
     * token_decl_ids/rules: parallel arrays grouped by token id (token t owns
     * [offsets[t - 1], offsets[t])). Each entry is one declaration index and
     * the RULES index that contains it, built once in wn_core_create();
     * memory is 8 bytes per token-referencing declaration plus
     * (token_count + 1) * 4 bytes of offsets. A document with no token
     * reference allocates nothing.
     * decl_effective: lazily allocated full copy of class_decls (16 bytes per
     * declaration) so a token change patches only its declarations without
     * touching the borrowed blob. decl_text: lazily allocated owned strings
     * for font-family declarations (NULL except while overridden).
     * token_value: one owned override per token (NULL = compiled value);
     * token_override_count is the fast-path check for the merge. */
    uint32_t *token_decl_offsets;
    uint32_t *token_decl_ids;
    uint32_t *token_decl_rules;
    int token_decl_count;
    char **token_value;
    WnBlobRuleDecl *decl_effective;
    char **decl_text;
    int token_override_count;

    wn_text_atlas *text_atlas;
    /* ui-tree/3 text input state. `input_map[node]` indexes input_records
     * (shared by clones); -1 means "not an input". */
    WnInputRecord *input_records;
    int input_record_count;
    int *input_map;
    char **input_value;
    int *input_cursor;
    int *input_anchor;
    float *input_scroll;         /* editor-local text offset, not page scroll */
    int input_focus;
    int input_drag;
    double caret_blink_ms;
    /* ABI v7: platform IME backend (NULL when the host has none) and the
     * single active composition. The text is UTF-8 and only enters the value
     * buffer on commit; `ime_swallow` keeps the just-committed text so a final
     * WM_CHAR that repeats it is dropped instead of inserting twice. */
    const wn_ime_ops *ime_ops;
    void *ime_context;
    char ime_text[WN_INPUT_MAX_BYTES + 1];
    char ime_swallow[WN_INPUT_MAX_BYTES + 1];
    int ime_node;                 /* input owning the composition, -1 none */
    int ime_caret;                /* codepoint index inside ime_text */
    int ime_swallow_len;          /* bytes pending in ime_swallow */
    int ime_swallow_pos;          /* bytes already matched/swallowed */

    /* Ordered paint list: visible nodes with a non-empty clip, DFS order, then
     * a stable sort by layer. Capacity tracks node_capacity. */
    WnPaintItem *paint_items;
    int paint_item_count;
    int paint_item_capacity;
    /* Group layers and command list, allocated lazily: a page with no
     * `opacity < 1` group keeps these NULL and the renderers' historical
     * single-pass fast path. `paint_draws` is per paint item and only built
     * when `paint_layer_count > 1`. */
    wn_paint_layer *paint_layers;
    int paint_layer_count;
    int paint_layer_capacity;
    wn_paint_command *paint_commands;
    int paint_command_count;
    int paint_command_capacity;
    wn_paint_draw *paint_draws;
    int paint_draw_capacity;
    /* Geometry helper context: the item whose transform/opacity the push_*
     * helpers apply. NULL means identity/opaque (also the post-build reset). */
    const WnPaintItem *paint_item;

    int dirty;
    /* A playing video asks for a frame every tick, but the frame only changes
     * the batch texture id, not the geometry. `media_dirty` carries that
     * "present the current frame" request separately so the view can retarget
     * the video batch instead of rebuilding and re-uploading the whole list. */
    int media_dirty;
    int needs_layout;
    /* Blob v9: nonzero while flex measures an item's content base. Min/max
     * clamping is suspended so the flex base size is the content size, not
     * the clamped hypothetical size (CSS Flexbox 9.2/9.7). */
    int layout_no_bounds;

    /* ABI v8: provider registry (always contains media_null as the last,
     * non-removable entry) and the ordered media-event ring drained by the
     * view on render/tick. */
    struct wn_media_registry *media_registry;
    WnMediaPendingEvent media_events[WN_MEDIA_EVENT_QUEUE];
    int media_event_head;
    int media_event_tail;
    int media_event_count;
    /* Media worker mode: 0 = inline deterministic loop (tests), 1 = one
     * thread per session (production on Windows). `media_thread_leaks` counts
     * workers detached after the 500 ms close budget (§3.6 rule 4). */
    int media_threads;
    int media_thread_leaks;
    /* Measured display period published by the view (0 = assume 60 Hz). The
     * video presenter uses it as the display lead. */
    int64_t display_period_us;
    /* Renderer video sink and injectable clock (NULL = no GPU sink / wall
     * clock). Both are installed by the view and cleared before teardown. */
    const wn_video_sink_ops *media_sink;
    void *media_sink_context;
    /* E5b audio backend (WASAPI on Windows), installed by the composition.
     * NULL keeps the session silent and on the virtual clock. */
    const wn_audio_backend *media_audio_backend;
    int64_t (*media_now_us)(void *context);
    void *media_now_context;
};

/* Cross-module helpers. Mutations link/unlink the child lists incrementally;
 * build_hierarchy() is only the initial O(n) pass over the compiled document. */
void build_hierarchy(wn_core *c);
void layout_page(wn_core *c, float viewport_w, float viewport_h);
/* "A video wants its current frame presented": a repaint of the frame batch,
 * not a model change. Kept apart from `dirty` so the view can skip the build. */
int wn_core_media_dirty(const wn_core *c);
/* paint.c: rewrites the video batch texture ids in place when every <video>
 * with a frame already owns its batch. Returns 1 when the list is current and
 * 0 when the change needs wn_core_build_display_list() (poster/placeholder
 * transition, a merged batch, or a native-controls bar due for a repaint). */
int wn_core_media_retarget(wn_core *c);

/* Blob v9 min/max constraints. The min helpers return -1 when the property
 * is not declared; the max helpers do the same. Percentages resolve against
 * basis; a negative basis (indefinite height) makes a percentage constraint
 * inert, as CSS does for auto-height containing blocks. The clamp helpers
 * take and return a border-box size. Implemented in core/layout.c; the
 * intrinsic width (kind_ops.h) and the flex, block and absolute passes share
 * them. */
float wn_layout_min_width(const wn_core *c, int node, float basis);
float wn_layout_max_width(const wn_core *c, int node, float basis);
float wn_layout_min_height(const wn_core *c, int node, float basis);
float wn_layout_max_height(const wn_core *c, int node, float basis);
float wn_layout_clamp_width(const wn_core *c, int node, float width, float basis);
float wn_layout_clamp_height(const wn_core *c, int node, float height, float basis);
void ensure_layout_for_hit(wn_core *core);
/* Rebuilds the derived WN_STATE_FOCUS_WITHIN bits from the FOCUSED mask. */
void wn_core_refresh_focus_within(wn_core *c);

wn_rect rect_intersection(wn_rect a, wn_rect b);
int rect_is_empty(wn_rect r);

/* ABI v7 style overrides: nearest self-or-ancestor record carrying `field`
 * (one WN_STYLE_* bit), or NULL when the chain has no override. */
const WnNodeStyle *wn_core_style_nearest(const wn_core *c, int node,
                                         unsigned int field);

const WnInputRecord *input_record(const wn_core *c, int node);
float input_line_height(const wn_core *c, int node);
char *input_alloc_value(const char *text);
void wn_core_input_drag_to(wn_core *core, int node, float pointer_x);
int wn_core_caret_visible(const wn_core *core);
void wn_core_set_caret_epoch(wn_core *core, double ms);
int build_input_state(wn_core *c);
void build_input_text_geometry(wn_core *c, float viewport_w, float viewport_h);
void build_input_decorations(wn_core *c);
/* Cancel an active composition and tell the platform IME to blur. Used when
 * focus is cleared outside wn_core_blur_input (disabled subtree, removal). */
void wn_core_ime_abort(wn_core *c);

/* Blob v10 token index (core/model/token.c): built once by wn_core_create()
 * and released by wn_core_destroy(). Returns 0 on success (including the
 * empty case), -1 when the index cannot be allocated. */
int wn_token_index_build(wn_core *c);
void wn_token_index_free(wn_core *c);

/* Blob v8 class cascade (core/model/class.c). class_state/class_base are
 * allocated with the arena; the cascade itself allocates nothing per toggle.
 * set/clear return 0 ok, -1 invalid node or class id, -2 out of memory (only a
 * dynamic node's one-time base snapshot can fail). */
int wn_core_set_class_id(wn_core *c, int node, uint32_t class_id, int enabled);
int wn_core_clear_classes(wn_core *c, int node);
uint32_t wn_core_class_mask_word(const wn_core *c, int node, int word);
/* 1 when the class overlay set a field (WN_CLASS_FIELD_*) on this node. Used by
 * the paint state helpers so a class colour outranks a compiled state colour. */
int wn_core_class_has_field(const wn_core *c, int node, unsigned int field);
/* 1 while a runtime class (or its materialised fields) is active on the node. */
int wn_core_class_overlay_active(const wn_core *c, int node);
/* Rebuilds the node's effective style from base + active classes + inline
 * geometry. Also refreshes generated text runs. Requests a relayout only when
 * a layout-relevant value changed. */
void wn_core_class_recompute(wn_core *c, int node);
/* Clone/free hooks used by the arena and wn_core_clone. */
int wn_core_class_clone(wn_core *c, int src, int dst);
void wn_core_class_free_slot(wn_core *c, int node);

/* Per-item geometry ranges for the layer command model (NULL when the page
 * has no group layers). Defined in paint.c; core/input/paint.c records its
 * synthetic passes there too. */
wn_paint_draw *wn_core_draw_for_item(wn_core *c, int item);

/* Paint list maintenance (layout.c). The item build walks the same visible
 * subtrees as the old DFS order and skips empty clips. The sort is a stable
 * merge sort; it returns the number of element copies (0 when all layers are
 * equal, the production fast path) so tests can assert the no-copy path. */
int wn_core_sort_paint_items(wn_core *c);
/* Culling helper: transformed node AABB vs the viewport plus a non-empty clip.
 * Computed and tested, never applied by the item build: a box outside the
 * viewport can still cast a box-shadow into it, so dropping the item is not
 * pixel-safe until shadows join the visibility test. */
int wn_paint_item_visible(const wn_core *c, const WnPaintItem *item);
/* Publishes the item whose transform/opacity the push_* helpers apply. NULL
 * restores the identity/opaque fast path. */
void wn_paint_use_item(wn_core *c, const WnPaintItem *item);

void push_quad(wn_core *c, float x, float y, float w, float h,
               float vw, float vh, unsigned int argb);
void push_rounded_ring(wn_core *c, float x, float y, float w, float h,
                       float radius, float ring, unsigned int argb);
void push_glyph_quad(wn_core *c, float x, float y, float w, float h,
                     float u0, float v0, float u1, float v1,
                     float vw, float vh,
                     uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void set_solid_clip(wn_core *c, const wn_rect *clip);
void set_glyph_clip(wn_core *c, const wn_rect *clip);
/* E8 controls overlay: switch the solid batch target to the overlay list (so
 * the quads draw after the video frame) and push one rounded box into the
 * shared solid vertex stream. Defined in paint/clip.c. */
void set_overlay_clip(wn_core *c, const wn_rect *clip);
void wn_paint_box(wn_core *c, float x, float y, float w, float h,
                  float radius, unsigned int argb);

#endif /* WN_CORE_INTERNAL_H */
