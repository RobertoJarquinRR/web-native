/*
 * media_controls.h - native <video controls> layout, hit regions and paint.
 *
 * Internal module (no public ABI). The document only declares intent with
 * WN_MEDIA_FLAG_CONTROLS; the engine reads the live session state from the
 * media record, lays out one always-visible bar inside the video content box,
 * paints it after the frame and routes pointer/keyboard input to it before the
 * DOM path.
 *
 * The bar never owns a clock, duration or progress of its own: position,
 * duration, volume, mute and state come from the session driver. There is no
 * auto-hide animation, fullscreen button or track menu in this wave.
 */
#ifndef WN_MEDIA_CONTROLS_H
#define WN_MEDIA_CONTROLS_H

#include <stdint.h>

#include "wn_core.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* Regions exposed by the bar. BAR is the empty part of the bar: it swallows the
 * click but performs no action. */
typedef enum wn_media_control_part {
    WN_MEDIA_CONTROL_NONE = 0,
    WN_MEDIA_CONTROL_BAR = 1,
    WN_MEDIA_CONTROL_PLAY = 2,
    WN_MEDIA_CONTROL_SEEK = 3,
    WN_MEDIA_CONTROL_MUTE = 4,
    WN_MEDIA_CONTROL_VOLUME = 5,
    WN_MEDIA_CONTROL_TIME = 6
} wn_media_control_part;

/* Geometry in view pixels. All rects are inside `bar`, which is inside the
 * node content box and the effective clip. `seek_fill`/`volume_fill` are
 * derived from the real position/gain, never from a timer. */
typedef struct wn_media_controls_layout {
    int visible;          /* controls flag + box big enough */
    int enabled;          /* the session is ready (not IDLE/OPENING/ERROR) */
    int error;            /* WN_MEDIA_STATE_ERROR */
    int playing;          /* pause icon while PLAYING/BUFFERING (or resuming) */
    int muted;
    int play_enabled;
    int seek_enabled;     /* known duration and a ready session */
    int audio_enabled;    /* mute/volume are meaningful */
    int shows_time;
    int shows_volume;
    int has_duration;
    float font_size;      /* measured time text size */
    wn_rect bar;
    wn_rect play;
    wn_rect time;
    wn_rect seek;
    wn_rect seek_fill;
    wn_rect seek_knob;
    wn_rect mute;
    wn_rect volume;
    wn_rect volume_fill;
    wn_rect volume_knob;
    int64_t position_us;
    int64_t duration_us;
    int state;            /* wn_media_state */
} wn_media_controls_layout;

/* 1 when the node is a live video with WN_MEDIA_FLAG_CONTROLS and a box large
 * enough to carry the bar. Cheap; used by paint before laying out. */
int wn_media_controls_available(const wn_core *core, int node);

/* Full layout. Returns 0 on success, -1 for an invalid node. `out.visible` is
 * 0 when the node has no controls or the box is too small. */
int wn_media_controls_resolve(wn_core *core, int node,
                              wn_media_controls_layout *out);

/* Classifies a point for a specific node (no z-order test). NONE when the
 * point is not inside the visible bar. */
wn_media_control_part wn_media_controls_part_at(wn_core *core, int node,
                                                float x, float y);

/* Topmost painted node under the point when that node is a video whose bar
 * contains the point. The control bar is tested before the DOM/video node. */
int wn_media_controls_node_at(wn_core *core, float x, float y,
                              wn_media_control_part *out_part);

/* Paint one bar. The caller has already selected the overlay solid batch and
 * set `wn_paint_use_item` for the video item, so opacity/transform apply. */
void wn_media_controls_paint(wn_core *core, int node, const wn_rect *clip);

/* Pointer routing. Each returns the video node that owns the event, or -1
 * when the event does not belong to a control bar. Down/up are fully
 * swallowed: no press/select state, no fall-through to an ancestor. */
int wn_media_controls_pointer_down(wn_core *core, float x, float y);
int wn_media_controls_pointer_move(wn_core *core, float x, float y);
int wn_media_controls_pointer_up(wn_core *core, float x, float y);
void wn_media_controls_pointer_leave(wn_core *core);

/* Internal media focus. One video owns it at a time; pointer down inside the
 * node takes it, pointer down on another interactive node releases it. */
void wn_media_controls_focus(wn_core *core, int node);
void wn_media_controls_blur(wn_core *core);
int wn_media_controls_focused(const wn_core *core);

/* Space toggles play/pause while the focused node is ready. Returns the node
 * (consumed) or -1. */
int wn_media_controls_key(wn_core *core, int key, uint32_t modifiers,
                          int *changed);

/* "H:MM:SS" for >= 1 hour, "M:SS" otherwise; us < 0 formats as "0:00".
 * Returns 1 when the hour field was printed. Test/diagnostic hook. */
int wn_media_controls_format_time(int64_t us, char *out, int capacity);

#if defined(__cplusplus)
}
#endif

#endif /* WN_MEDIA_CONTROLS_H */
