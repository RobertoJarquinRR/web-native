/*
 * media_controls.c - native <video controls> for the engine.
 *
 * One always-visible bar per video that declares WN_MEDIA_FLAG_CONTROLS. It is
 * laid out from the node content box, painted after the frame into the
 * display list overlay pass, and hit-tested before the normal DOM/video path.
 *
 * Every value shown (position, duration, progress, volume, mute, playing) comes
 * from the live session record. This module owns no clock and no progress
 * animation; while the session is paused nothing moves.
 *
 * Out of scope in this wave: fullscreen, picture-in-picture, playback rate,
 * subtitle/audio track menus and auto-hide. See docs/media-v1.md.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "media/media_controls.h"
#include "core/wn_core_internal.h"
#include "text/text_atlas.h"
#include "text/text_runtime.h"

#define WN_CONTROLS_BAR_COLOR       0xCC0A0A0Au
#define WN_CONTROLS_BAR_ERROR       0xCC2A1012u
#define WN_CONTROLS_EDGE_COLOR      0x33FFFFFFu
#define WN_CONTROLS_ICON_COLOR      0xFFF2F4F8u
#define WN_CONTROLS_ICON_DIM        0xFF8F959Eu
#define WN_CONTROLS_TRACK_COLOR     0x66FFFFFFu
#define WN_CONTROLS_TRACK_DIM       0x2EFFFFFFu
#define WN_CONTROLS_FILL_COLOR      0xFFE8EAEDu
#define WN_CONTROLS_FILL_DIM        0x88C7CBD1u
#define WN_CONTROLS_FILL_ERROR      0xFFCF6679u
#define WN_CONTROLS_TRACK_ERROR     0x55FF8A80u
#define WN_CONTROLS_TEXT_COLOR      0xFFF2F4F8u
#define WN_CONTROLS_TEXT_DIM        0xFF9AA0A6u
#define WN_CONTROLS_TEXT_ERROR      0xFFB98A8Eu
#define WN_CONTROLS_BUTTON_BG       0x22FFFFFFu
#define WN_CONTROLS_FOCUS_COLOR     0x803B82F6u

/* Below this the bar cannot show a seek track without overlapping the icons;
 * the video then paints no native controls (documented). */
#define WN_CONTROLS_MIN_WIDTH  72.0f
#define WN_CONTROLS_MIN_HEIGHT 18.0f

static const WnMediaNode *media_of(const wn_core *core, int node)
{
    if (core == NULL || core->media == NULL ||
        !wn_core_node_is_video(core, node)) {
        return NULL;
    }
    return &core->media[node];
}

static int point_in(const wn_rect *r, float x, float y)
{
    return r->w > 0.0f && r->h > 0.0f &&
           x >= r->x && x < r->x + r->w &&
           y >= r->y && y < r->y + r->h;
}

static float clampf(float value, float low, float high)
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

static const char *control_family(const wn_core *core, int node)
{
    const char *family = wn_core_node_font_family(core, node);
    if (family == NULL || family[0] == '\0') {
        return "Segoe UI";
    }
    return family;
}

int wn_media_controls_format_time(int64_t us, char *out, int capacity)
{
    int64_t total;
    int64_t hours;
    int64_t minutes;
    int64_t seconds;
    if (out == NULL || capacity <= 0) {
        return 0;
    }
    if (us < 0) {
        us = 0;
    }
    total = us / 1000000;
    hours = total / 3600;
    minutes = (total / 60) % 60;
    seconds = total % 60;
    if (hours > 0) {
        snprintf(out, (size_t)capacity, "%lld:%02lld:%02lld",
                 (long long)hours, (long long)minutes, (long long)seconds);
        return 1;
    }
    snprintf(out, (size_t)capacity, "%lld:%02lld",
             (long long)minutes, (long long)seconds);
    return 0;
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

static void time_strings(wn_core *core, int node, const wn_media_state_info *st,
                         char *out, size_t capacity)
{
    char position[32];
    char duration[32];
    int64_t pos = st->position_us;
    (void)core;
    (void)node;
    if (st->duration_us > 0 && pos > st->duration_us) {
        pos = st->duration_us;
    }
    wn_media_controls_format_time(pos, position, (int)sizeof(position));
    if (st->duration_us > 0) {
        wn_media_controls_format_time(st->duration_us, duration,
                                      (int)sizeof(duration));
    } else {
        snprintf(duration, sizeof(duration), "--:--");
    }
    snprintf(out, capacity, "%s / %s", position, duration);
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
    out->state = st.state;
    out->error = st.state == WN_MEDIA_STATE_ERROR;
    out->enabled = st.state != WN_MEDIA_STATE_IDLE &&
                   st.state != WN_MEDIA_STATE_OPENING &&
                   st.state != WN_MEDIA_STATE_ERROR;
    out->play_enabled = out->enabled && st.state != WN_MEDIA_STATE_SEEKING;
    out->audio_enabled = out->enabled;
    out->has_duration = st.duration_us > 0;
    out->seek_enabled = out->enabled && out->has_duration;
    out->muted = st.muted != 0;
    out->position_us = st.position_us;
    out->duration_us = st.duration_us;
    out->playing = st.state == WN_MEDIA_STATE_PLAYING ||
                   st.state == WN_MEDIA_STATE_BUFFERING;
    if (st.state == WN_MEDIA_STATE_SEEKING) {
        const WnMediaSession *session = core->media[node].session;
        out->playing = session != NULL && session->resume_playing != 0;
    }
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

/* ------------------------------------------------------------- icon paint */

static uint8_t color_a(unsigned int color)
{
    return (uint8_t)((color >> 24) & 0xFFu);
}

static void paint_play_triangle(wn_core *core, const wn_rect *box,
                                unsigned int color)
{
    const int strips = 7;
    float x0 = box->x + box->w * 0.34f;
    float x1 = box->x + box->w * 0.70f;
    float y0 = box->y + box->h * 0.24f;
    float y1 = box->y + box->h * 0.76f;
    float step = (y1 - y0) / (float)strips;
    float half = (y1 - y0) * 0.5f;
    float middle = (y0 + y1) * 0.5f;
    int i;
    for (i = 0; i < strips; ++i) {
        float mid = y0 + ((float)i + 0.5f) * step;
        float width = (x1 - x0) * (1.0f - fabsf((mid - middle) / half));
        if (width > 0.0f) {
            wn_paint_box(core, x0, y0 + (float)i * step, width,
                         step + 0.6f, 0.0f, color);
        }
    }
}

static void paint_pause_bars(wn_core *core, const wn_rect *box,
                             unsigned int color)
{
    float width = box->w * 0.15f;
    float gap = box->w * 0.16f;
    float height = box->h * 0.52f;
    float x = box->x + box->w * 0.5f - gap * 0.5f - width;
    float y = box->y + (box->h - height) * 0.5f;
    wn_paint_box(core, x, y, width, height, 1.0f, color);
    wn_paint_box(core, x + width + gap, y, width, height, 1.0f, color);
}

static void paint_speaker(wn_core *core, const wn_rect *box, unsigned int color,
                          int muted)
{
    float body_w = box->w * 0.20f;
    float body_h = box->h * 0.26f;
    float body_x = box->x + box->w * 0.18f;
    float body_y = box->y + (box->h - body_h) * 0.5f;
    float cone_x = body_x + body_w;
    int i;
    wn_paint_box(core, body_x, body_y, body_w, body_h, 0.0f, color);
    for (i = 0; i < 4; ++i) {
        float h = box->h * (0.28f + 0.10f * (float)i);
        float w = box->w * 0.11f;
        float x = cone_x + (float)i * box->w * 0.09f;
        float y = box->y + (box->h - h) * 0.5f;
        wn_paint_box(core, x, y, w, h, 0.0f, color);
    }
    if (muted) {
        for (i = 0; i < 5; ++i) {
            float x = box->x + box->w * (0.20f + 0.13f * (float)i);
            float y = box->y + box->h * (0.76f - 0.13f * (float)i);
            wn_paint_box(core, x, y, box->w * 0.09f, box->h * 0.09f, 0.0f,
                         color);
        }
    }
}

static void paint_time_text(wn_core *core, int node, const wn_rect *box,
                            const char *text, float size, unsigned int color)
{
    const wn_atlas_run *run;
    float x;
    float baseline;
    int i;
    if (core->text_atlas == NULL || text == NULL || text[0] == '\0') {
        return;
    }
    run = wn_text_atlas_shape(core->text_atlas, text, control_family(core, node),
                              size, 400);
    if (run == NULL || run->count <= 0) {
        return;
    }
    x = box->x + box->w - run->width;
    if (x < box->x) {
        x = box->x;
    }
    baseline = box->y + (box->h - (run->ascent + run->descent)) * 0.5f +
               run->ascent;
    for (i = 0; i < run->count; ++i) {
        const wn_text_glyph *glyph = &run->glyphs[i];
        const wn_atlas_glyph *packed = wn_text_atlas_glyph(
            core->text_atlas, control_family(core, node), size, 400,
            glyph->glyph);
        float gx;
        float gy;
        if (packed == NULL || packed->width <= 0 || packed->height <= 0) {
            continue;
        }
        gx = floorf(x + glyph->x + (float)packed->bearing_x + 0.5f);
        gy = floorf(baseline + (float)packed->bearing_y + 0.5f);
        push_glyph_quad(core, gx, gy, (float)packed->width,
                        (float)packed->height, packed->u0, packed->v0,
                        packed->u1, packed->v1, (float)core->width,
                        (float)core->height, (uint8_t)((color >> 16) & 0xFFu),
                        (uint8_t)((color >> 8) & 0xFFu),
                        (uint8_t)(color & 0xFFu), color_a(color));
    }
}

void wn_media_controls_paint(wn_core *core, int node, const wn_rect *clip)
{
    wn_media_controls_layout layout;
    wn_media_state_info st;
    char text[96];
    unsigned int icon;
    unsigned int track;
    unsigned int fill;
    unsigned int text_color;
    unsigned int bar_color;
    const WnMediaNode *m;
    float radius;
    float edge_x;
    float edge_w;

    if (wn_media_controls_resolve(core, node, &layout) != 0 || !layout.visible) {
        return;
    }
    m = media_of(core, node);
    icon = layout.enabled ? WN_CONTROLS_ICON_COLOR : WN_CONTROLS_ICON_DIM;
    track = layout.error ? WN_CONTROLS_TRACK_ERROR
                         : (layout.enabled ? WN_CONTROLS_TRACK_COLOR
                                           : WN_CONTROLS_TRACK_DIM);
    fill = layout.error ? WN_CONTROLS_FILL_ERROR
                        : (layout.enabled ? WN_CONTROLS_FILL_COLOR
                                          : WN_CONTROLS_FILL_DIM);
    text_color = layout.error ? WN_CONTROLS_TEXT_ERROR
                              : (layout.enabled ? WN_CONTROLS_TEXT_COLOR
                                                : WN_CONTROLS_TEXT_DIM);
    bar_color = layout.error ? WN_CONTROLS_BAR_ERROR : WN_CONTROLS_BAR_COLOR;
    if (!layout.enabled && !layout.error) {
        bar_color = 0x990A0A0Au;
    }

    /* Follow the video box border-radius so a rounded player does not leak a
     * square bar into its corners; square boxes keep radius 0. */
    radius = core->nodes[node].border_radius;
    if (radius > 0.0f) {
        radius -= core->nodes[node].border_width;
        if (radius < 0.0f) {
            radius = 0.0f;
        }
        if (radius > layout.bar.h * 0.5f) {
            radius = layout.bar.h * 0.5f;
        }
    }
    edge_x = layout.bar.x + radius;
    edge_w = layout.bar.w - radius * 2.0f;
    if (edge_w < 0.0f) {
        edge_w = 0.0f;
    }
    set_glyph_clip(core, clip);
    wn_paint_box(core, layout.bar.x, layout.bar.y, layout.bar.w,
                 layout.bar.h, radius, bar_color);
    wn_paint_box(core, edge_x, layout.bar.y, edge_w, 1.0f, 0.0f,
                 WN_CONTROLS_EDGE_COLOR);
    if (m != NULL && m->control_focus) {
        wn_paint_box(core, layout.bar.x, layout.bar.y, layout.bar.w, 2.0f,
                     0.0f, WN_CONTROLS_FOCUS_COLOR);
    }

    if (layout.seek.w > 0.0f) {
        wn_paint_box(core, layout.seek.x, layout.seek.y, layout.seek.w,
                     layout.seek.h, layout.seek.h * 0.5f, track);
        if (layout.seek_fill.w > 0.0f) {
            wn_paint_box(core, layout.seek_fill.x, layout.seek_fill.y,
                         layout.seek_fill.w, layout.seek_fill.h,
                         layout.seek_fill.h * 0.5f, fill);
        }
        wn_paint_box(core, layout.seek_knob.x, layout.seek_knob.y,
                     layout.seek_knob.w, layout.seek_knob.h,
                     layout.seek_knob.w * 0.5f, fill);
    }
    if (layout.shows_volume && layout.volume.w > 0.0f) {
        wn_paint_box(core, layout.volume.x, layout.volume.y, layout.volume.w,
                     layout.volume.h, layout.volume.h * 0.5f, track);
        if (layout.volume_fill.w > 0.0f) {
            wn_paint_box(core, layout.volume_fill.x, layout.volume_fill.y,
                         layout.volume_fill.w, layout.volume_fill.h,
                         layout.volume_fill.h * 0.5f, fill);
        }
        wn_paint_box(core, layout.volume_knob.x, layout.volume_knob.y,
                     layout.volume_knob.w, layout.volume_knob.h,
                     layout.volume_knob.w * 0.5f, fill);
    }

    wn_paint_box(core, layout.play.x, layout.play.y, layout.play.w,
                 layout.play.h, layout.play.w * 0.5f,
                 WN_CONTROLS_BUTTON_BG);
    if (layout.playing) {
        paint_pause_bars(core, &layout.play, icon);
    } else {
        paint_play_triangle(core, &layout.play, icon);
    }
    wn_paint_box(core, layout.mute.x, layout.mute.y, layout.mute.w,
                 layout.mute.h, layout.mute.w * 0.5f, WN_CONTROLS_BUTTON_BG);
    paint_speaker(core, &layout.mute, icon, layout.muted);

    if (layout.shows_time) {
        memset(&st, 0, sizeof(st));
        st.position_us = layout.position_us;
        st.duration_us = layout.duration_us;
        time_strings(core, node, &st, text, sizeof(text));
        paint_time_text(core, node, &layout.time, text, layout.font_size,
                        text_color);
    }
}

/* ---------------------------------------------------------- interaction */

static void clear_drag(wn_core *core)
{
    int i;
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO) {
            core->media[i].control_drag = 0;
        }
    }
}

void wn_media_controls_focus(wn_core *core, int node)
{
    int i;
    if (core == NULL || !wn_media_controls_available(core, node)) {
        return;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO) {
            core->media[i].control_focus = (unsigned char)(i == node ? 1 : 0);
        }
    }
    core->dirty = 1;
}

void wn_media_controls_blur(wn_core *core)
{
    int i;
    int changed = 0;
    if (core == NULL) {
        return;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO &&
            core->media[i].control_focus) {
            core->media[i].control_focus = 0;
            changed = 1;
        }
    }
    if (changed) {
        core->dirty = 1;
    }
}

int wn_media_controls_focused(const wn_core *core)
{
    int i;
    if (core == NULL) {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO &&
            core->media[i].control_focus) {
            return i;
        }
    }
    return -1;
}

static void toggle_play(wn_core *core, int node, const wn_media_controls_layout *layout,
                        int *changed)
{
    int state = layout->state;
    if (!layout->play_enabled) {
        return;
    }
    if (state == WN_MEDIA_STATE_PLAYING || state == WN_MEDIA_STATE_BUFFERING) {
        (void)wn_core_media_pause(core, node);
    } else {
        (void)wn_core_media_play(core, node);
    }
    if (changed != NULL) {
        *changed = 1;
    }
}

static void apply_seek(wn_core *core, int node,
                       const wn_media_controls_layout *layout, float x)
{
    float t;
    int64_t target;
    if (!layout->seek_enabled || layout->seek.w <= 0.0f ||
        layout->duration_us <= 0) {
        return;
    }
    t = (x - layout->seek.x) / layout->seek.w;
    t = clampf(t, 0.0f, 1.0f);
    target = (int64_t)((double)t * (double)layout->duration_us + 0.5);
    if (target < 0) {
        target = 0;
    }
    if (target > layout->duration_us) {
        target = layout->duration_us;
    }
    (void)wn_core_media_seek(core, node, target);
}

static void apply_volume(wn_core *core, int node,
                         const wn_media_controls_layout *layout, float x)
{
    float t;
    if (!layout->audio_enabled || !layout->shows_volume ||
        layout->volume.w <= 0.0f) {
        return;
    }
    t = (x - layout->volume.x) / layout->volume.w;
    t = clampf(t, 0.0f, 1.0f);
    (void)wn_core_media_set_volume(core, node, t);
}

int wn_media_controls_pointer_down(wn_core *core, float x, float y)
{
    wn_media_control_part part;
    wn_media_controls_layout layout;
    int node;
    if (core == NULL) {
        return -1;
    }
    node = wn_media_controls_node_at(core, x, y, &part);
    if (node < 0) {
        return -1;
    }
    wn_core_blur_input(core);
    wn_media_controls_focus(core, node);
    clear_drag(core);
    if (wn_media_controls_resolve(core, node, &layout) != 0) {
        return node;
    }
    switch (part) {
    case WN_MEDIA_CONTROL_PLAY:
        toggle_play(core, node, &layout, NULL);
        break;
    case WN_MEDIA_CONTROL_MUTE:
        if (layout.audio_enabled) {
            (void)wn_core_media_set_muted(core, node, !layout.muted);
        }
        break;
    case WN_MEDIA_CONTROL_SEEK:
        if (layout.seek_enabled) {
            core->media[node].control_drag = WN_MEDIA_CONTROL_SEEK;
            apply_seek(core, node, &layout, x);
        }
        break;
    case WN_MEDIA_CONTROL_VOLUME:
        if (layout.audio_enabled) {
            core->media[node].control_drag = WN_MEDIA_CONTROL_VOLUME;
            apply_volume(core, node, &layout, x);
        }
        break;
    case WN_MEDIA_CONTROL_BAR:
    case WN_MEDIA_CONTROL_TIME:
    case WN_MEDIA_CONTROL_NONE:
    default:
        break;
    }
    core->dirty = 1;
    return node;
}

int wn_media_controls_pointer_move(wn_core *core, float x, float y)
{
    int i;
    if (core == NULL) {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        wn_media_controls_layout layout;
        if (!core->alive[i] || core->nodes[i].kind != R2_NODE_VIDEO ||
            core->media[i].control_drag == 0) {
            continue;
        }
        if (wn_media_controls_resolve(core, i, &layout) != 0 || !layout.visible) {
            core->media[i].control_drag = 0;
            return -1;
        }
        if (core->media[i].control_drag == WN_MEDIA_CONTROL_SEEK) {
            apply_seek(core, i, &layout, x);
        } else if (core->media[i].control_drag == WN_MEDIA_CONTROL_VOLUME) {
            apply_volume(core, i, &layout, x);
        }
        return i;
    }
    {
        wn_media_control_part part;
        int node = wn_media_controls_node_at(core, x, y, &part);
        if (node >= 0) {
            int previous = core->hover;
            if (previous >= 0 && previous != node) {
                core->state[previous] =
                    WN_STATE_CLEAR(core->state[previous], WN_STATE_HOVER);
            }
            core->state[node] |= (unsigned char)WN_STATE_HOVER;
            core->hover = node;
            if (previous != node) {
                core->dirty = 1;
            }
            return node;
        }
    }
    return -1;
}

int wn_media_controls_pointer_up(wn_core *core, float x, float y)
{
    int i;
    if (core == NULL) {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        wn_media_controls_layout layout;
        if (!core->alive[i] || core->nodes[i].kind != R2_NODE_VIDEO ||
            core->media[i].control_drag == 0) {
            continue;
        }
        if (wn_media_controls_resolve(core, i, &layout) == 0 && layout.visible) {
            if (core->media[i].control_drag == WN_MEDIA_CONTROL_SEEK) {
                apply_seek(core, i, &layout, x);
            } else if (core->media[i].control_drag ==
                       WN_MEDIA_CONTROL_VOLUME) {
                apply_volume(core, i, &layout, x);
            }
        }
        core->media[i].control_drag = 0;
        core->dirty = 1;
        return i;
    }
    {
        wn_media_control_part part;
        int node = wn_media_controls_node_at(core, x, y, &part);
        if (node >= 0) {
            wn_media_controls_focus(core, node);
            return node;
        }
    }
    return -1;
}

void wn_media_controls_pointer_leave(wn_core *core)
{
    if (core == NULL) {
        return;
    }
    clear_drag(core);
}

int wn_media_controls_key(wn_core *core, int key, uint32_t modifiers,
                          int *changed)
{
    int node;
    wn_media_controls_layout layout;
    if (changed != NULL) {
        *changed = 0;
    }
    if (core == NULL) {
        return -1;
    }
    node = wn_media_controls_focused(core);
    if (node < 0) {
        return -1;
    }
    if (key != WN_KEY_SPACE || modifiers != 0u) {
        return -1;
    }
    if (wn_media_controls_resolve(core, node, &layout) != 0 || !layout.visible) {
        return -1;
    }
    if (layout.play_enabled) {
        toggle_play(core, node, &layout, changed);
    }
    return node;
}

/* Public core entry point used by wn_view's key dispatch. */
int wn_core_media_key(wn_core *core, int key, uint32_t modifiers, int *changed)
{
    return wn_media_controls_key(core, key, modifiers, changed);
}
