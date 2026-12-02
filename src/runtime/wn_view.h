/*
 * wn_view.h - embedded view facade (engine-owned core + renderer).
 *
 * Internal header: adds diagnostics/stats on top of the frozen wn_view_* ABI.
 */
#ifndef WN_VIEW_H
#define WN_VIEW_H

#include "webnative.h"
#include "wn_clipboard.h"
#include "wn_core.h"

#if defined(__cplusplus)
extern "C" {
#endif

typedef struct wn_view_stats {
    int frames;
    double startup_ms;        /* create -> first presented frame */
    double frame_total_ms;    /* wall time of every wn_view_render call */
    double cpu_frame_total_ms;/* upload + encode + submit, present excluded */
    double last_layout_ms;
    double last_render_ms;
    int image_failures;       /* images skipped by the backend so far */
    double frame_period_ms;   /* measured display period (Present duration) */
} wn_view_stats;

int wn_view_get_stats(const wn_view *view, wn_view_stats *stats);
/* Measured display period in microseconds (0 until the backend blocks on
 * vsync). The presenter uses it as its display lead instead of assuming 60 Hz. */
int wn_view_frame_period_us(const wn_view *view);
/* Clears the per-run counters and restarts the startup clock (wn_app_run). */
void wn_view_reset_stats(wn_view *view);
/* 1 when the next frame would change pixels (dirty/have no frame yet). */
int wn_view_needs_render(const wn_view *view);
/* Texture target without a window (tooling, tests, offscreen PNG). */
wn_view *wn_view_create_offscreen(int32_t width, int32_t height);
/* Same, but borrowing an existing core (the caller keeps ownership). */
wn_view *wn_view_create_offscreen_with_core(wn_core *core, int32_t width, int32_t height);
wn_view *wn_view_create_with_core(void *native_window_handle, wn_core *core,
                                  int32_t width, int32_t height);
/* Copy the last offscreen frame to a PNG. WN_OK on success. */
wn_status wn_view_readback(wn_view *view, const char *png_path);
/* Replaces the compiled document; the view retains its own reference (the
 * caller keeps theirs). Returns 0 on success. */
int wn_view_replace_document(wn_view *view, wn_document *document);

/* Tooling/test surface: states and wheel on the view's own core.
 * `state` is one or more host-settable WN_STATE_* bits; the derived
 * WN_STATE_FOCUS_WITHIN is rejected with WN_ERR_INVALID_ARGUMENT. */
wn_status wn_view_set_state(wn_view *view, int node, int state, int enabled);
/* Applies the wheel and returns the scroll container node, or -1. */
int wn_view_wheel_node(wn_view *view, float x, float y, float delta_x, float delta_y);
void wn_view_display_counts(const wn_view *view, int *vertices, int *glyphs, int *images);
int wn_view_image_cache_count(const wn_view *view);
long long wn_view_image_cache_bytes(const wn_view *view);
const char *wn_view_backend(const wn_view *view);
const char *wn_view_device(const wn_view *view);
int wn_view_render_width(const wn_view *view);
int wn_view_render_height(const wn_view *view);

/* Internal command surface used by wn_app_*. Same semantics as the ABI. */
wn_status wn_view_set_text(wn_view *view, const char *id, const char *text_utf8);
wn_status wn_view_set_class(wn_view *view, const char *id, const char *class_name,
                            int enabled);

/* Blob v8 class cascade (ABI 8, additive). Same contract as the public
 * wn_node_set_class family; the app layer forwards to these. */
wn_status wn_view_node_set_class(wn_view *view, wn_node_id node,
                                 uint32_t class_id, int enabled);
wn_status wn_view_node_set_class_name(wn_view *view, wn_node_id node,
                                      const char *name, int enabled);
wn_status wn_view_node_clear_classes(wn_view *view, wn_node_id node);
uint64_t wn_view_node_class_mask(wn_view *view, wn_node_id node, int word);

/* Blob v10 runtime tokens (ABI 8, additive). Same contract as
 * wn_app_set_token(): NULL resets the token to its compiled value. */
wn_status wn_view_set_token(wn_view *view, uint32_t token_id, const char *value);

/* Dynamic UI (ABI v3) internal surface. wn_node_id values are the same opaque
 * handles exposed by include/webnative.h. */
wn_node_id wn_view_find(wn_view *view, const char *name);
wn_node_id wn_view_root(wn_view *view);
int32_t wn_view_node_count(wn_view *view);
/* Handle encoding used by the ABI: wn_view_handle() packs the slot generation
 * and the 1-based index; wn_view_resolve_handle() rejects stale handles. */
wn_node_id wn_view_handle(const wn_view *view, int index);
int wn_view_resolve_handle(const wn_view *view, wn_node_id node);
/* Borrowed core handle (never destroyed by the caller); used by the ABI layer
 * to read tree relations without duplicating the handle mapping. */
const wn_core *wn_view_core(const wn_view *view);
wn_status wn_view_set_visible(wn_view *view, wn_node_id node, int visible);
wn_status wn_view_set_image(wn_view *view, wn_node_id node, const char *path);
wn_status wn_view_set_node_text(wn_view *view, wn_node_id node, const char *utf8);
wn_node_id wn_view_clone(wn_view *view, wn_node_id template_node, wn_node_id parent);
wn_status wn_view_remove(wn_view *view, wn_node_id node);
wn_status wn_view_clear_children(wn_view *view, wn_node_id node);
wn_status wn_view_append(wn_view *view, wn_node_id parent, wn_node_id child);
wn_status wn_view_set_state_handle(wn_view *view, wn_node_id node, uint32_t state,
                                   int enabled);
uint32_t wn_view_get_state_handle(const wn_view *view, wn_node_id node);
const char *wn_view_get_text(wn_view *view, wn_node_id node);
wn_status wn_view_get_rect(wn_view *view, wn_node_id node, wn_rect *out);
wn_status wn_view_scroll_into_view(wn_view *view, wn_node_id node, float margin);
wn_status wn_view_set_image_size(wn_view *view, wn_node_id node,
                                 float width, float height);
wn_status wn_view_set_size(wn_view *view, wn_node_id node,
                           float width, float height);
wn_status wn_view_set_position(wn_view *view, wn_node_id node, float x, float y);
wn_status wn_view_set_color(wn_view *view, wn_node_id node, uint32_t argb);
wn_status wn_view_set_background(wn_view *view, wn_node_id node, uint32_t argb);
wn_status wn_view_set_font_family(wn_view *view, wn_node_id node,
                                  const char *family);
wn_status wn_view_set_font_size(wn_view *view, wn_node_id node, float size);
wn_status wn_view_set_font_weight(wn_view *view, wn_node_id node, int weight);
wn_status wn_view_reset_style(wn_view *view, wn_node_id node, uint32_t fields);
wn_status wn_view_set_font_family_tree(wn_view *view, const char *family,
                                       int recursive);

/* Text input (ABI v4) internal surface. */
int wn_view_input_focused(const wn_view *view);
wn_status wn_view_set_value(wn_view *view, wn_node_id node, const char *utf8);
const char *wn_view_get_value(wn_view *view, wn_node_id node);
wn_status wn_view_focus_input(wn_view *view, wn_node_id node);
wn_status wn_view_blur_input(wn_view *view);

/* ABI v6: marks the core dirty so the next wn_view_render() re-runs paint.
 * Hosts with their own loop call it from their timer/frame callback. */
wn_status wn_view_tick(wn_view *view);

/* ---------------------------------------------------------- media (v8) */
/* Provider seam and per-node media controls for the embedded facade. The
 * provider vtable types come from include/webnative_media.h. */
wn_status wn_view_register_media_provider(wn_view *view,
        const wn_media_provider_ops *ops, void *context, int32_t priority);
wn_status wn_view_unregister_media_provider(wn_view *view,
        const wn_media_provider_ops *ops, void *context);
wn_status wn_view_load_media_provider(wn_view *view, const char *dll_path);
wn_status wn_view_on_media_event(wn_view *view, wn_media_event_cb cb,
                                 void *userdata);
wn_status wn_view_media_open(wn_view *view, wn_node_id node);
wn_status wn_view_media_play(wn_view *view, wn_node_id node);
wn_status wn_view_media_pause(wn_view *view, wn_node_id node);
wn_status wn_view_media_seek(wn_view *view, wn_node_id node,
                             int64_t position_us);
wn_status wn_view_media_set_volume(wn_view *view, wn_node_id node, float gain);
wn_status wn_view_media_set_muted(wn_view *view, wn_node_id node, int muted);
wn_status wn_view_media_set_loop(wn_view *view, wn_node_id node, int loop);
wn_status wn_view_media_set_source(wn_view *view, wn_node_id node,
                                   const char *path_utf8);
wn_status wn_view_media_get_state(wn_view *view, wn_node_id node,
                                  wn_media_state_info *out);

/* E7b: host-added SRT/WebVTT sidecars. Tracks are never read from a
 * document-level <track> (the app already indexes its sidecars and a <track>
 * would force a blob change owned by another wave). path_utf8 is loaded and
 * parsed once; lang/label are copied and may be NULL. A track added with
 * is_default selects itself only while nothing is selected. */
wn_status wn_view_media_add_subtitle(wn_view *view, wn_node_id node,
                                     const char *path_utf8, const char *lang,
                                     const char *label, int is_default);
wn_status wn_view_media_clear_subtitles(wn_view *view, wn_node_id node);
int wn_view_media_subtitle_count(wn_view *view, wn_node_id node);
/* -1 turns subtitles off; 0..count-1 selects that track. */
wn_status wn_view_media_select_subtitle(wn_view *view, wn_node_id node,
                                        int index);
/* Selected index, -1 when off. */
int wn_view_media_subtitle_selected(wn_view *view, wn_node_id node);
wn_status wn_view_media_set_subtitle_delay(wn_view *view, wn_node_id node,
                                           int32_t delay_ms);

/* Internal cue-change hook. The media event family has no cuechange slot at
 * ABI v8 and this wave may not add a public event struct, so the overlay
 * reports the change here instead (documented in docs/media-roadmap.md E7b).
 * Fires once per resolve when the visible cue set changes, including when it
 * becomes empty; text is the composed UTF-8 block for the new set and is only
 * valid during the call. */
typedef void (*wn_subtitle_change_cb)(void *userdata, wn_node_id node,
                                      int active, int64_t start_us,
                                      int64_t end_us, const char *text,
                                      uint32_t text_length);
void wn_view_on_subtitle_change(wn_view *view, wn_subtitle_change_cb cb,
                                void *userdata);

/* Test/tooling: replaces the wall clock used by the inline media loop. NULL
 * restores wn_now_ms(); the view keeps the pair across document replacement. */
void wn_view_set_media_clock(wn_view *view,
                             int64_t (*now_us)(void *context), void *context);

/* Internal test/demo seam: installs the clipboard used by Ctrl+C/X/V on the
 * focused input. NULL restores the desktop (Win32) default. The core never
 * touches the clipboard, so this changes no ABI or input semantics. */
void wn_view_set_clipboard(wn_view *view, const wn_clipboard_ops *ops);

/* ABI v7 internal: installs the platform IME backend on the view. The backend
 * (ops + opaque context) is retained by the view and re-installed on the core
 * built by wn_view_replace_document(); focus is restored by node name when the
 * same editable field exists in the new document. Standalone installs the Win32
 * one from wn_host_ops; embedded hosts may pass their own (or NULL to keep
 * composition inert). */
void wn_view_set_ime(wn_view *view, const wn_ime_ops *ops, void *context);

#if defined(__cplusplus)
}
#endif

#endif /* WN_VIEW_H */
