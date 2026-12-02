/*
 * view_internal.h - private surface of the embedded view modules.
 *
 * The view owns one core, one renderer and the platform seams (IME, media
 * provider chain, injected clock). The public wn_view_* contract stays in
 * wn_view.h and include/webnative.h; this header only carries the struct and
 * the helpers that cross a translation unit. Never installed under include/
 * and never exported from the engine.
 */
#ifndef WN_VIEW_INTERNAL_H
#define WN_VIEW_INTERNAL_H

#include "webnative.h"
#include "wn_view.h"
#include "wn_core.h"
#include "wn_renderer.h"
#include "wn_internal.h"

/* E7b: the parsed sidecar set is owned by media/subtitles (tracks.c). The view
 * only keeps one per <video> node plus the composed text handed to paint. */
struct wn_subtitle_set;
struct wn_subtitles;

/* One node's host-added subtitle state. Keyed by the opaque node handle, so a
 * removed node (or a recycled slot with a new generation) never inherits the
 * tracks of its predecessor. */
typedef struct WnViewSubtitleNode {
    wn_node_id node;
    struct wn_subtitle_set *set;
    char *text;                /* composed active cue text, owned */
    size_t text_capacity;
    size_t text_length;
    uint64_t signature;        /* active set of the last resolve (0 = none) */
    int active;
    int64_t start_us;
    int64_t end_us;
} WnViewSubtitleNode;

struct wn_view {
    wn_core *core;
    const wn_renderer_ops *ops;
    void *renderer;
    void *native_window;
    int width;
    int height;
    float dpi_scale;
    int owns_core;   /* 0 when the core is borrowed (tooling/tests) */
    const wn_document *document; /* owned when set by wn_view_replace_document */
    int loaded;
    int closed;
    int geometry_dirty;
    int upload_dirty;
    int have_frame;
    int64_t display_period_us;  /* last period published to the core */
    double created_ms;
    double first_frame_ms;
    char *html;
    char *base_url;
    char *css;
    char *value_scratch;      /* wn_view_get_value result, freed on next call */
    char *text_scratch;       /* wn_view_get_text result, freed on next call */
    /* ABI v7: the platform IME belongs to the view, not to one core. Kept here
     * so wn_view_replace_document can install it on the replacement core. */
    const wn_ime_ops *ime_ops;
    void *ime_context;
    /* Clipboard seam (NULL = the desktop default). Suites and demos install
     * wn_clipboard_memory() so copy/cut/paste never depend on another process
     * owning the OS clipboard. */
    const wn_clipboard_ops *clipboard;
    wn_event_cb callback;
    void *userdata;
    /* ABI v8: media events have their own callback family and are drained on
     * the UI thread from render/tick. */
    wn_media_event_cb media_callback;
    void *media_userdata;
    /* Explicit provider registrations mirrored here so a document replacement
     * (which builds a fresh core) keeps the view's media seam. media_null is
     * never stored: every core registry creates its own. */
    struct {
        const wn_media_provider_ops *ops;
        void *context;
        int32_t priority;
    } *media_providers;
    int media_provider_count;
    int media_provider_capacity;
    /* Injectable media clock so tests advance playback deterministically. */
    int64_t (*media_now_us)(void *context);
    void *media_now_context;
    /* E7b host-added subtitle sidecars: one record per <video> node that ever
     * received a track. Cleared by view_free and by document replacement. */
    WnViewSubtitleNode *subtitle_nodes;
    int subtitle_node_count;
    int subtitle_node_capacity;
    /* Internal cue-change hook (no public event struct): fires once whenever
     * the active cue set of a node changes between resolves. */
    wn_subtitle_change_cb subtitle_callback;
    void *subtitle_userdata;
    /* Re-entrancy guard: a callback may destroy this view while it is still
     * dispatching (own event or a nested wn_view_event on another view). The
     * free is deferred until the outermost dispatch returns so the flags below
     * are always valid to read. */
    int dispatch_depth;
    int dispatch_destroyed;
    int destroy_pending;
    wn_view_stats stats;
};

/* lifecycle.c: dirty flag and the deferred teardown shared with dispatch. */
void view_mark_geometry(wn_view *view);
void view_free(wn_view *view);

/* media.c: provider mirror, sink/clock install and the event drain. */
void view_media_provider_restore(wn_view *view);
void view_install_media(wn_view *view, wn_core *core);
void view_flush_media_events(wn_view *view);

/* subtitles.c: per-node sidecar tracks, cue resolution and the paint snapshot.
 * Every entry point is UI-thread only; `index` is a live core node index. */
void view_subtitles_reset(wn_view *view);
void view_subtitles_refresh(wn_view *view);
int view_subtitles_add(wn_view *view, int index, struct wn_subtitles *parsed,
                       const char *lang, const char *label, int is_default);
void view_subtitles_clear(wn_view *view, int index);
int view_subtitles_count(wn_view *view, int index);
int view_subtitles_select(wn_view *view, int index, int track);
int view_subtitles_selected(wn_view *view, int index);
int view_subtitles_set_delay(wn_view *view, int index, int64_t delay_us);

/* render.c: resize shared with the event path. */
void view_resize_internal(wn_view *view, int width, int height, float dpi);

/* api.c: handle mapping used by the node and media surfaces. */
int view_node_index(const wn_view *view, wn_node_id node);
wn_node_id view_node_handle(const wn_view *view, int index);

#endif /* WN_VIEW_INTERNAL_H */
