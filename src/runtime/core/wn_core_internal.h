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

/* The on-disk node record is a fixed contract shared with the Rust writer and
 * the blob loader. A field added without bumping both sides must fail here. */
_Static_assert(sizeof(WnBlobNode) == 252, "WnBlobNode must stay 252 bytes (v5)");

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
 * post-passes in paint.c; they borrow the owning item's clip and attrs. */
typedef struct {
    int node;
    wn_rect clip;
    int layer;
    float opacity;
    wn_transform transform;
} WnPaintItem;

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
#define WN_INSET_PCT(n, side) ((((n)->inset_mask) >> (4u + (side))) & 1u)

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

#define WN_MEDIA_EVENT_QUEUE 16
#define WN_MEDIA_EVENT_DETAIL 256

/* Media-v1 §3.6: media -> UI events are a bounded 64-slot ring. In worker
 * mode the media thread is the producer and the UI drains it on tick; the
 * session driver forwards each entry to the core event ring below. */
#define WN_MEDIA_WORKER_EVENT_QUEUE 64

typedef struct {
    int type;                    /* wn_media_event_type */
    int state;                   /* WN_MEDIA_STATE_* */
    int error;                   /* wn_media_status */
    int64_t position_us;
    int64_t duration_us;
    char detail[WN_MEDIA_EVENT_DETAIL];
} WnMediaWorkerEvent;

/* Snapshot of one registry entry. A session copies the chain when it opens so
 * the worker never dereferences the core or a registry that the UI could be
 * mutating/destroying (docs/media-v1.md §3.4, §3.6). */
typedef struct {
    const wn_media_provider_ops *ops;
    void *context;
} WnMediaProviderRef;

/* ABI v8: live media state per node. The blob only carries intent; position,
 * volume, mute and loop belong to the running core. `session` is allocated on
 * the first open and owns the provider handle, the decoded-frame queue and the
 * texture id of the last presented frame. A clone copies the intent and starts
 * with a NULL session, as the contract requires. */
/* 6 decoded frames, drop the oldest (§3.6). The byte budget below lowers the
 * effective capacity for very large frames. */
#define WN_MEDIA_VIDEO_RING 6

typedef struct {
    wn_video_frame frame;   /* plane pointers owned by the provider lease */
    int serial;             /* session serial at decode time */
    int used;
} WnMediaFrameSlot;

typedef struct {
    const wn_media_provider_ops *ops;
    void *context;
    wn_media_session *session;   /* provider handle, owned by this record */

    int64_t anchor_wall_us;      /* virtual clock anchor (play/seek) */
    int64_t anchor_position_us;
    int64_t seek_target_us;
    int64_t last_progress_position_us;
    int serial;                  /* bumps on seek/flush */
    int eof;
    int resume_playing;          /* SEEKING -> PLAYING when set */
    int decode_one;              /* preload=auto: decode one frame, stay paused */

    WnMediaFrameSlot frames[WN_MEDIA_VIDEO_RING]; /* decoded ring, oldest at 0 */
    int frame_count;
    int queue_capacity;          /* effective ring size (memory capped) */

    /* E5a1 measured playback metrics. decode_ms_* are written by the worker
     * under thread_mutex; the upload/seek/first-frame values are UI-thread
     * only but live here so wn_core_media_metrics has one source. */
    int decoded_frames;          /* frames produced by receive_video */
    double decode_ms_last, decode_ms_worst;
    double upload_ms_last, upload_ms_worst;
    double seek_ms_last, seek_ms_worst;
    int seek_count;              /* seeks completed by presenting a frame */
    int64_t seek_start_wall_us;  /* wall clock of the last seek request */
    int seek_pending;            /* SEEKING until the first frame is shown */
    int buffering_count;         /* PLAYING -> BUFFERING transitions */
    int hardware_decode;         /* provider reports accelerated decode */
    int native_imports;          /* decoder surfaces imported by the sink */
    double import_ms_last, import_ms_worst;
    int64_t first_frame_wall_us; /* open-request wall clock */
    double first_frame_ms;       /* open request -> first presented frame */

    /* E5a worker mode. The fields below are always present so all translation
     * units share one layout; only sessions opened while core->media_threads is
     * set use them. Mutex/cond/handle are opaque (Win32) and owned here. */
    int threaded;                /* 1 = provider calls run on the worker */
    void *thread_handle;         /* HANDLE */
    void *thread_mutex;          /* CRITICAL_SECTION * */
    void *thread_cond;           /* CONDITION_VARIABLE * */
    int thread_running;
    int thread_stop;             /* cancel requested by close */
    int thread_opened;           /* 0 pending, 1 OPENED, -1 ERROR */
    int thread_opened_applied;
    wn_media_info thread_info;
    int thread_error;
    char thread_detail[WN_MEDIA_EVENT_DETAIL];
    char *thread_src;            /* owned copy; valid on the media thread */
    WnMediaProviderRef *thread_providers;
    int thread_provider_count;
    int thread_loop;             /* loop hint at open */
    uint32_t allowed_formats;    /* sink formats captured at open */
    uint32_t native_kind;        /* sink native kind captured at open */
    void *native_device;         /* sink D3D11 device (opaque), if any */
    int play_after_open;         /* play() arrived while OPENING */
    int seek_after_open;         /* seek() arrived while OPENING */
    int64_t seek_after_open_target;

    /* UI -> worker scheduling. All protected by thread_mutex. */
    int worker_needs_frames;     /* PLAYING/BUFFERING/SEEKING */
    int worker_decode_one;       /* preload=auto one-shot */
    int64_t worker_clock_us;     /* latest presentation clock */
    int worker_command;          /* 0 none, 1 seek */
    int64_t worker_command_target;
    int worker_command_serial;
    int worker_seeking;          /* drop frames below worker_seek_target */
    int64_t worker_seek_target;
    int worker_dropped;          /* frames dropped on the media thread */
    int worker_pending_valid;    /* a read packet held back by clock pacing */
    wn_media_packet worker_packet; /* token owned by the provider until decode */

    WnMediaWorkerEvent worker_events[WN_MEDIA_WORKER_EVENT_QUEUE];
    int worker_event_head;
    int worker_event_tail;
    int worker_event_count;
} WnMediaSession;

typedef struct {
    int state;                   /* WN_MEDIA_STATE_* */
    int error;                   /* wn_media_status */
    int64_t position_us;
    int64_t duration_us;
    uint32_t stream_flags;       /* WN_MEDIA_INFO_* */
    float volume;                /* 0..1 */
    unsigned char muted;
    unsigned char loop;
    char *source_override;       /* owned; replaces the blob src */
    WnMediaSession *session;     /* owned; NULL when IDLE/ERROR */
    unsigned char auto_open;     /* preload>=metadata or autoplay pending */
    float intrinsic_w, intrinsic_h; /* provider/open size; 0 = unknown */

    /* Last frame uploaded to the renderer. Owned by the sink; paint copies the
     * id into a video batch. Kept across ERROR (an already presented frame is
     * never replaced by the poster), released on close/set_source/destroy. */
    uint64_t frame_texture;
    uint32_t frame_format;
    uint32_t frame_color;
    uint32_t frame_rotation;   /* 0/90/180/270 from the container */
    int64_t frame_pts_us;
    int64_t frame_duration_us;
    int64_t frame_interval_us;
    int frame_width, frame_height;
    unsigned char first_frame_seen;
    int presented;
    int dropped;

    /* Native <video controls> (E8). `control_focus` is the internal media
     * keyboard focus (only one video at a time); `control_drag` is the active
     * seek/volume drag part. Both live here so closing/removing the node
     * clears them with the rest of the record. */
    unsigned char control_focus;
    unsigned char control_drag;   /* wn_media_control_part */
} WnMediaNode;

typedef struct {
    int node;
    int type;                    /* wn_media_event_type */
    int state;                   /* WN_MEDIA_STATE_* */
    int error;                   /* wn_media_status */
    int64_t position_us;
    int64_t duration_us;
    char detail[WN_MEDIA_EVENT_DETAIL];
} WnMediaPendingEvent;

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
    int needs_layout;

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
    /* Renderer video sink and injectable clock (NULL = no GPU sink / wall
     * clock). Both are installed by the view and cleared before teardown. */
    const wn_video_sink_ops *media_sink;
    void *media_sink_context;
    int64_t (*media_now_us)(void *context);
    void *media_now_context;
};

/* Cross-module helpers. Mutations link/unlink the child lists incrementally;
 * build_hierarchy() is only the initial O(n) pass over the compiled document. */
void build_hierarchy(wn_core *c);
void layout_page(wn_core *c, float viewport_w, float viewport_h);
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

/* Per-item geometry ranges for the layer command model (NULL when the page
 * has no group layers). Defined in paint.c; input.c records its synthetic
 * passes there too. */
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
 * shared solid vertex stream. Defined in paint.c. */
void set_overlay_clip(wn_core *c, const wn_rect *clip);
void wn_paint_box(wn_core *c, float x, float y, float w, float h,
                  float radius, unsigned int argb);

#endif /* WN_CORE_INTERNAL_H */
