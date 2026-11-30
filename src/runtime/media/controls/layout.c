/*
 * layout.c - bar geometry, availability and hit regions.
 *
 * The bar is laid out inside the node content box from the live session record
 * (state.c), and this unit derives one rectangle per region. Nothing here owns
 * a clock or a progress animation: while the session is paused the layout does
 * not move.
 */
#include <math.h>
#include <string.h>

#include "media/controls_internal.h"
#include "text/text_runtime.h"

/* Below this the bar cannot show a seek track without overlapping the icons;
 * the video then paints no native controls (documented). */
#define WN_CONTROLS_MIN_WIDTH  72.0f
#define WN_CONTROLS_MIN_HEIGHT 18.0f

static int point_in(const wn_rect *r, float x, float y)
{
    return r->w > 0.0f && r->h > 0.0f &&
           x >= r->x && x < r->x + r->w &&
           y >= r->y && y < r->y + r->h;
}

float clampf(float value, float low, float high)
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

static void rect_set(wn_rect *r, float x, float y, float w, float h)
{
    r->x = x;
    r->y = y;
    r->w = w;
    r->h = h;
}

const char *control_family(const wn_core *core, int node)
{
    const char *family = wn_core_node_font_family(core, node);
    if (family == NULL || family[0] == '\0') {
        return "Segoe UI";
    }
    return family;
}

int wn_media_controls_available(const wn_core *core, int node)
{
    const UiNode *n;
    const wn_rect *r;
    float w;
    float h;
    if (core == NULL || core->nodes == NULL || core->rects == NULL ||
        !wn_core_node_is_video(core, node)) {
        return 0;
    }
    n = &core->nodes[node];
    if ((n->media_flags & WN_MEDIA_FLAG_CONTROLS) == 0u) {
        return 0;
    }
    r = &core->rects[node];
    w = r->w - n->padding[1] - n->padding[3];
    h = r->h - n->padding[0] - n->padding[2];
    return w >= WN_CONTROLS_MIN_WIDTH && h >= WN_CONTROLS_MIN_HEIGHT;
}

static float measure_text(wn_core *core, int node, const char *text, float size)
{
    wn_text_metrics metrics;
    memset(&metrics, 0, sizeof(metrics));
    if (wn_text_measure_string(text, control_family(core, node), size, 400,
                               0.0f, &metrics) != 0) {
        return 0.0f;
    }
    return metrics.width > 0.0f ? metrics.width : 0.0f;
}

int wn_media_controls_resolve(wn_core *core, int node,
                              wn_media_controls_layout *out)
{
    const UiNode *n;
    const wn_rect *r;
    wn_media_state_info st;
    wn_rect content;
    char text[96];
    float bar_h;
    float pad;
    float btn;
    float gap;
    float track;
    float knob;
    float time_w;
    float cursor;
    float right;
    float volume_w;
    float seek_end;

    if (out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (core == NULL || core->media == NULL || !wn_core_node_is_video(core, node)) {
        return -1;
    }
    ensure_layout_for_hit(core);
    if (!wn_media_controls_available(core, node)) {
        return 0;
    }
    n = &core->nodes[node];
    r = &core->rects[node];
    content.x = r->x + n->padding[3];
    content.y = r->y + n->padding[0];
    content.w = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
    content.h = fmaxf(r->h - n->padding[0] - n->padding[2], 0.0f);
    memset(&st, 0, sizeof(st));
    if (wn_core_media_get_state(core, node, &st) != 0) {
        memset(&st, 0, sizeof(st));
        st.state = WN_MEDIA_STATE_IDLE;
    }

    bar_h = content.h * 0.16f;
    if (bar_h < 20.0f) bar_h = 20.0f;
    if (bar_h > 40.0f) bar_h = 40.0f;
    if (bar_h > content.h) bar_h = content.h;
    pad = clampf(bar_h * 0.18f, 2.0f, 7.0f);
    btn = bar_h - pad * 2.0f;
    if (btn < 10.0f) btn = 10.0f;
    if (btn > bar_h) btn = bar_h;
    gap = clampf(bar_h * 0.16f, 2.0f, 5.0f);
    track = clampf(bar_h * 0.11f, 3.0f, 5.0f);
    knob = clampf(track * 2.4f, 8.0f, 12.0f);

    out->visible = 1;
    wn_media_controls_state_apply(core, node, &st, out);
    out->font_size = clampf(bar_h * 0.42f, 9.0f, 13.0f);

    rect_set(&out->bar, content.x, content.y + content.h - bar_h,
             content.w, bar_h);

    /* Left cluster: play/pause. */
    rect_set(&out->play, out->bar.x + pad, out->bar.y + (bar_h - btn) * 0.5f,
             btn, btn);

    /* Right cluster: mute button and, when it still leaves a usable seek
     * track, the volume slider. */
    right = out->bar.x + out->bar.w - pad;
    rect_set(&out->mute, right - btn, out->bar.y + (bar_h - btn) * 0.5f,
             btn, btn);
    right = out->mute.x - gap;
    volume_w = clampf(out->bar.w * 0.16f, 30.0f, 72.0f);
    if (right - volume_w < out->play.x + btn + gap + 40.0f) {
        volume_w = 0.0f;
    }
    if (volume_w > 0.0f) {
        out->shows_volume = 1;
        rect_set(&out->volume, right - volume_w,
                 out->bar.y + (bar_h - track) * 0.5f, volume_w, track);
        rect_set(&out->volume_fill, out->volume.x, out->volume.y,
                 out->muted ? 0.0f : out->volume.w * st.volume,
                 out->volume.h);
        {
            float knob_center = out->volume.x +
                                (out->muted ? 0.0f : out->volume.w * st.volume);
            rect_set(&out->volume_knob, knob_center - knob * 0.5f,
                     out->bar.y + (bar_h - knob) * 0.5f, knob, knob);
        }
        right = out->volume.x - gap;
    } else {
        right = out->mute.x - gap;
    }

    /* Time text and the flexible seek track share the middle. */
    cursor = out->play.x + btn + gap;
    time_strings(core, node, &st, text, sizeof(text));
    time_w = measure_text(core, node, text, out->font_size);
    seek_end = right;
    if (time_w > 0.0f && seek_end - cursor - time_w - gap >= 40.0f) {
        out->shows_time = 1;
        rect_set(&out->time, cursor, out->bar.y, time_w, bar_h);
        cursor += time_w + gap;
    } else {
        time_w = 0.0f;
    }
    rect_set(&out->seek, cursor, out->bar.y + (bar_h - track) * 0.5f,
             seek_end - cursor, track);
    if (out->seek.w < 12.0f) {
        rect_set(&out->seek, 0.0f, 0.0f, 0.0f, 0.0f);
        out->seek_enabled = 0;
    }
    if (out->seek.w > 0.0f) {
        float progress = 0.0f;
        if (out->has_duration && out->position_us > 0) {
            progress = (float)((double)out->position_us /
                               (double)out->duration_us);
            progress = clampf(progress, 0.0f, 1.0f);
        }
        rect_set(&out->seek_fill, out->seek.x, out->seek.y,
                 out->seek.w * progress, out->seek.h);
        rect_set(&out->seek_knob, out->seek.x + out->seek.w * progress -
                                  knob * 0.5f,
                 out->bar.y + (bar_h - knob) * 0.5f, knob, knob);
    }
    return 0;
}

wn_media_control_part wn_media_controls_part_at(wn_core *core, int node,
                                                float x, float y)
{
    wn_media_controls_layout layout;
    if (wn_media_controls_resolve(core, node, &layout) != 0 || !layout.visible) {
        return WN_MEDIA_CONTROL_NONE;
    }
    if (!point_in(&layout.bar, x, y)) {
        return WN_MEDIA_CONTROL_NONE;
    }
    if (point_in(&layout.play, x, y)) {
        return WN_MEDIA_CONTROL_PLAY;
    }
    if (point_in(&layout.mute, x, y)) {
        return WN_MEDIA_CONTROL_MUTE;
    }
    if (layout.seek.w > 0.0f &&
        x >= layout.seek.x && x < layout.seek.x + layout.seek.w &&
        y >= layout.bar.y && y < layout.bar.y + layout.bar.h) {
        return WN_MEDIA_CONTROL_SEEK;
    }
    if (layout.shows_volume && layout.volume.w > 0.0f &&
        x >= layout.volume.x && x < layout.volume.x + layout.volume.w &&
        y >= layout.bar.y && y < layout.bar.y + layout.bar.h) {
        return WN_MEDIA_CONTROL_VOLUME;
    }
    if (layout.shows_time && point_in(&layout.time, x, y)) {
        return WN_MEDIA_CONTROL_TIME;
    }
    return WN_MEDIA_CONTROL_BAR;
}

int wn_media_controls_node_at(wn_core *core, float x, float y,
                              wn_media_control_part *out_part)
{
    int node;
    wn_media_controls_layout layout;
    if (out_part != NULL) {
        *out_part = WN_MEDIA_CONTROL_NONE;
    }
    if (core == NULL) {
        return -1;
    }
    node = wn_core_node_at(core, x, y);
    if (node < 0 || !wn_media_controls_available(core, node)) {
        return -1;
    }
    if (wn_media_controls_resolve(core, node, &layout) != 0 || !layout.visible ||
        !point_in(&layout.bar, x, y)) {
        return -1;
    }
    if (out_part != NULL) {
        *out_part = wn_media_controls_part_at(core, node, x, y);
    }
    return node;
}
