/*
 * paint.c - bar and icon painting primitives.
 *
 * The caller (core/paint.c) has already selected the overlay solid batch and
 * set wn_paint_use_item for the video item, so opacity/transform apply. This
 * unit paints one resolved layout: the bar, the tracks/knobs, the play/pause
 * and speaker icons and the time text through the engine atlas.
 */
#include <math.h>
#include <string.h>

#include "media/controls_internal.h"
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

static const WnMediaNode *media_of(const wn_core *core, int node)
{
    if (core == NULL || core->media == NULL ||
        !wn_core_node_is_video(core, node)) {
        return NULL;
    }
    return &core->media[node];
}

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
