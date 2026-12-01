/*
 * overlay.c - synthetic passes that are not nodes.
 *
 * Scrollbars for overflow:auto|scroll boxes that really overflow borrow the
 * owning item's clip and paint attributes (transform/opacity). They are painted
 * inside the node clip before images and text; the bar is not a node and takes
 * no part in hit testing. The native controls bar is built by paint.c because
 * it is the only pass that talks to media/media_controls.h.
 *
 * E7b subtitle overlay: the host-owned parsed sidecars and the cue lookup live
 * in the view; the UI thread resolves the active set and leaves one composed
 * UTF-8 block on the media node. This pass turns that block into the UA box and
 * the engine glyphs. It is not a node, so the video keeps every pointer event,
 * and it paints after the frame/controls but before the text pass.
 */
#include <math.h>
#include <string.h>

#include "paint_internal.h"
#include "text/text_runtime.h"

/* Visible scrollbars for `overflow:auto|scroll` boxes that really overflow.
 * Subtle track + rounded thumb; painted inside the node clip before
 * images/text. Wheel scrolling needs no hit test on the bar. The horizontal
 * branch is reserved: scroll_max_x is always 0 today, so it never paints, but
 * it keeps the same track/thumb style for when layout computes x overflow. */
void build_scrollbars(wn_core *c)
{
    const float track_w = 8.0f;
    const float edge = 2.0f;
    int order;
    /* Synthetic post-pass: scrollbars are not nodes/items, but each one borrows
     * the owning item's clip and (currently identity) paint attrs. */
    for (order = 0; order < c->paint_item_count; ++order) {
        const WnPaintItem *item = &c->paint_items[order];
        int node = item->node;
        const UiNode *n = &c->nodes[node];
        const wn_rect *r;
        wn_paint_draw *draw;
        int scrollbar_first = c->vertex_count;
        if (n->overflow != R2_OVERFLOW_SCROLL) {
            continue;
        }
        wn_paint_use_item(c, item);
        r = &c->rects[node];

        if (c->scroll_max_y[node] > 0.5f) {
            float view_h = r->h - n->padding[0] - n->padding[2];
            if (view_h > track_w * 2.0f) {
                float content_h = view_h + c->scroll_max_y[node];
                float track_x = r->x + r->w - n->padding[1] - track_w - edge;
                float track_y = r->y + n->padding[0] + edge;
                float track_h = view_h - edge * 2.0f;
                if (track_h > 0.0f) {
                    float thumb_h = track_h * view_h / content_h;
                    float thumb_y = track_y;
                    float travel;
                    if (thumb_h < 24.0f) {
                        thumb_h = 24.0f;
                    }
                    if (thumb_h > track_h) {
                        thumb_h = track_h;
                    }
                    travel = track_h - thumb_h;
                    if (travel > 0.0f) {
                        thumb_y += travel *
                                   (c->scroll_y[node] / c->scroll_max_y[node]);
                    }
                    set_solid_clip(c, &item->clip);
                    push_rounded_quad(c, track_x, track_y, track_w, track_h,
                                      track_w * 0.5f, (float)c->width,
                                      (float)c->height, 0x33000000u);
                    push_rounded_quad(c, track_x, thumb_y, track_w, thumb_h,
                                      track_w * 0.5f, (float)c->width,
                                      (float)c->height, 0x665A667Au);
                }
            }
        }

        if (c->scroll_max_x[node] > 0.5f) {
            float view_w = r->w - n->padding[1] - n->padding[3];
            if (view_w > track_w * 2.0f) {
                float content_w = view_w + c->scroll_max_x[node];
                float track_x = r->x + n->padding[3] + edge;
                float track_y = r->y + r->h - n->padding[2] - track_w - edge;
                float track_len = view_w - edge * 2.0f;
                if (track_len > 0.0f) {
                    float thumb_w = track_len * view_w / content_w;
                    float thumb_x = track_x;
                    float travel;
                    if (thumb_w < 24.0f) {
                        thumb_w = 24.0f;
                    }
                    if (thumb_w > track_len) {
                        thumb_w = track_len;
                    }
                    travel = track_len - thumb_w;
                    if (travel > 0.0f) {
                        thumb_x += travel *
                                   (c->scroll_x[node] / c->scroll_max_x[node]);
                    }
                    set_solid_clip(c, &item->clip);
                    push_rounded_quad(c, track_x, track_y, track_len, track_w,
                                      track_w * 0.5f, (float)c->width,
                                      (float)c->height, 0x33000000u);
                    push_rounded_quad(c, thumb_x, track_y, thumb_w, track_w,
                                      track_w * 0.5f, (float)c->width,
                                      (float)c->height, 0x665A667Au);
                }
            }
        }
        draw = wn_core_draw_for_item(c, order);
        if (draw != NULL) {
            draw->scrollbar.first = scrollbar_first;
            draw->scrollbar.count = c->vertex_count - scrollbar_first;
            draw->scrollbar.clip = item->clip;
        }
    }
}

/* ------------------------------------------------- E7b subtitle overlay */
/*
 * A UA-style text box near the bottom of the video content box: the composed
 * active cues are wrapped to the box width, one background quad goes to the
 * overlay solid list (after the frame and the controls) and the glyphs go to
 * the shared glyph stream. No ::cue styling, no per-cue position, no hit test.
 * A single line that cannot wrap (one long word) uses the same ellipsis rule as
 * text-overflow: ellipsis.
 */
#define WN_SUBTITLE_BG_COLOR    0xCC000000u
#define WN_SUBTITLE_TEXT_COLOR  0xFFF2F4F8u
#define WN_SUBTITLE_EDGE        10.0f   /* inset from the content box bottom */
#define WN_SUBTITLE_SIDE        8.0f    /* minimum side margin */
#define WN_SUBTITLE_PAD_X       6.0f
#define WN_SUBTITLE_PAD_Y       4.0f
/* One paragraph (a cue line) is copied here to hand the text engine a
 * NUL-terminated slice. Longer text cannot fit a video box and is ellipsized. */
#define WN_SUBTITLE_LINE_MAX    4096u

/* Copies the next '\n'-separated paragraph and advances the cursor. Returns 0
 * only at the end of the composed block. */
static int subtitle_next_paragraph(const char **cursor, char *buffer,
                                   size_t capacity)
{
    const char *start = *cursor;
    const char *end;
    size_t length;
    if (start == NULL || *start == '\0') {
        return 0;
    }
    end = strchr(start, '\n');
    length = end != NULL ? (size_t)(end - start) : strlen(start);
    if (length >= capacity) {
        length = capacity - 1u;
        while (length > 0u &&
               ((unsigned char)start[length] & 0xC0u) == 0x80u) {
            length -= 1u;
        }
    }
    memcpy(buffer, start, length);
    buffer[length] = '\0';
    *cursor = end != NULL ? end + 1 : start + strlen(start);
    return 1;
}

static const char *subtitle_family(const wn_core *c, int node)
{
    const char *family = wn_core_node_font_family(c, node);
    if (family == NULL || family[0] == '\0') {
        return "Segoe UI";
    }
    return family;
}

/* One line of one paragraph: centered in the box text width, with the shared
 * ellipsis truncation when the paragraph is a single overlong line. */
static void subtitle_push_line(wn_core *c, const wn_text_line *line,
                               int single_line, const char *family, float size,
                               int weight, float x, float baseline,
                               float wrap_width)
{
    const wn_atlas_run *run;
    const wn_atlas_run *ellipsis_run = NULL;
    int draw_count;
    int i;
    float extent = line->width;
    float offset;
    float ellipsis_x = 0.0f;
    int ellipsis = 0;

    if (c->text_atlas == NULL) {
        return;
    }
    run = wn_text_atlas_shape(c->text_atlas, line->text, family, size, weight);
    if (run == NULL) {
        return;
    }
    draw_count = run->count;
    if (single_line && line->width > wrap_width + 0.01f) {
        ellipsis_run = wn_text_atlas_shape(c->text_atlas,
                                           "\xE2\x80\xA6", family, size,
                                           weight);
        if (ellipsis_run != NULL && ellipsis_run->count > 0) {
            float limit = wrap_width - ellipsis_run->width;
            if (limit < 0.0f) {
                limit = 0.0f;
            }
            ellipsis = 1;
            ellipsis_x = wrap_width - ellipsis_run->width;
            extent = wrap_width;
            draw_count = run->count;
            for (i = 0; i < run->count; ++i) {
                if (run->glyphs[i].x + run->glyphs[i].advance >
                    limit + 0.01f) {
                    draw_count = i;
                    break;
                }
            }
        }
    }
    offset = (wrap_width - extent) * 0.5f;
    if (offset < 0.0f) {
        offset = 0.0f;
    }
    for (i = 0; i < draw_count; ++i) {
        const wn_text_glyph *glyph = &run->glyphs[i];
        const wn_atlas_glyph *packed = wn_text_atlas_glyph(
            c->text_atlas, family, size, weight, glyph->glyph);
        float gx;
        float gy;
        if (packed == NULL || packed->width <= 0 || packed->height <= 0) {
            continue;
        }
        gx = floorf(x + offset + glyph->x + (float)packed->bearing_x + 0.5f);
        gy = floorf(baseline + (float)packed->bearing_y + 0.5f);
        push_glyph_quad(c, gx, gy, (float)packed->width,
                        (float)packed->height, packed->u0, packed->v0,
                        packed->u1, packed->v1, (float)c->width,
                        (float)c->height,
                        (uint8_t)((WN_SUBTITLE_TEXT_COLOR >> 16) & 0xFFu),
                        (uint8_t)((WN_SUBTITLE_TEXT_COLOR >> 8) & 0xFFu),
                        (uint8_t)(WN_SUBTITLE_TEXT_COLOR & 0xFFu),
                        (uint8_t)((WN_SUBTITLE_TEXT_COLOR >> 24) & 0xFFu));
    }
    if (ellipsis && ellipsis_run != NULL) {
        for (i = 0; i < ellipsis_run->count; ++i) {
            const wn_text_glyph *glyph = &ellipsis_run->glyphs[i];
            const wn_atlas_glyph *packed = wn_text_atlas_glyph(
                c->text_atlas, family, size, weight, glyph->glyph);
            float gx;
            float gy;
            if (packed == NULL || packed->width <= 0 ||
                packed->height <= 0) {
                continue;
            }
            gx = floorf(x + offset + ellipsis_x + glyph->x +
                        (float)packed->bearing_x + 0.5f);
            gy = floorf(baseline + (float)packed->bearing_y + 0.5f);
            push_glyph_quad(c, gx, gy, (float)packed->width,
                            (float)packed->height, packed->u0, packed->v0,
                            packed->u1, packed->v1, (float)c->width,
                            (float)c->height,
                            (uint8_t)((WN_SUBTITLE_TEXT_COLOR >> 16) & 0xFFu),
                            (uint8_t)((WN_SUBTITLE_TEXT_COLOR >> 8) & 0xFFu),
                            (uint8_t)(WN_SUBTITLE_TEXT_COLOR & 0xFFu),
                            (uint8_t)((WN_SUBTITLE_TEXT_COLOR >> 24) & 0xFFu));
        }
    }
}

/* Paints one node's active cue block. Returns 1 when it emitted geometry. */
static int build_subtitle_node(wn_core *c, const WnPaintItem *item, int order,
                               int node)
{
    const UiNode *n = &c->nodes[node];
    const wn_rect *r = &c->rects[node];
    const char *text = c->media[node].subtitle_text;
    uint32_t text_length = c->media[node].subtitle_text_length;
    const char *family = subtitle_family(c, node);
    float size = wn_core_node_font_size(c, node);
    int weight = wn_core_node_font_weight(c, node);
    float line_height = WN_LINE_HEIGHT(n);
    char paragraph[WN_SUBTITLE_LINE_MAX];
    const char *cursor;
    float border = n->border_width > 0.0f ? n->border_width : 0.0f;
    float content_x;
    float content_y;
    float content_w;
    float content_h;
    float limit;
    float bottom_inset = WN_SUBTITLE_EDGE;
    float max_natural = 0.0f;
    float text_w;
    float total_h = 0.0f;
    float box_w;
    float box_h;
    float box_x;
    float box_y;
    float paragraph_y;
    wn_text_block block;
    int box_first;
    int glyph_first;
    wn_paint_draw *draw = NULL;

    if (text == NULL || text_length == 0u || c->text_atlas == NULL) {
        return 0;
    }
    if (!(size > 0.0f)) {
        size = 16.0f;
    }
    if (weight <= 0) {
        weight = 400;
    }
    content_x = r->x + border + n->padding[3];
    content_y = r->y + border + n->padding[0];
    content_w = r->w - border * 2.0f - n->padding[1] - n->padding[3];
    content_h = r->h - border * 2.0f - n->padding[0] - n->padding[2];
    if (content_w <= WN_SUBTITLE_SIDE * 2.0f + 8.0f ||
        content_h <= WN_SUBTITLE_EDGE * 2.0f + 8.0f) {
        return 0;
    }
    limit = content_w - WN_SUBTITLE_SIDE * 2.0f;
    /* Clear the native controls bar when the node declares it: the bar is
     * bottom-anchored and would otherwise sit under the cue. The geometry
     * mirrors media/controls/layout.c without including that module (the core
     * must not gain a paint -> media edge). */
    if ((n->media_flags & WN_MEDIA_FLAG_CONTROLS) != 0u &&
        content_w >= 72.0f && content_h >= 18.0f) {
        float bar_h = content_h * 0.16f;
        if (bar_h < 20.0f) {
            bar_h = 20.0f;
        }
        if (bar_h > 40.0f) {
            bar_h = 40.0f;
        }
        if (bar_h > content_h) {
            bar_h = content_h;
        }
        bottom_inset += bar_h;
    }

    /* Pass 1: natural width of every paragraph, so a short cue hugs its text
     * and a long one is capped by the content box. */
    cursor = text;
    while (subtitle_next_paragraph(&cursor, paragraph, sizeof(paragraph))) {
        if (paragraph[0] == '\0') {
            continue;
        }
        if (wn_text_block_get(paragraph, family, size, weight, 1.0e9f,
                              line_height, &block) != 0) {
            continue;
        }
        /* layout->width is the widest line; block.measured is only the
         * backend's "positive metrics" flag. */
        if (block.layout->width > max_natural) {
            max_natural = block.layout->width;
        }
    }
    if (max_natural <= 0.0f) {
        return 0;
    }
    text_w = max_natural < limit ? max_natural : limit;
    if (text_w < 1.0f) {
        text_w = 1.0f;
    }

    /* Pass 2: wrapped height. */
    cursor = text;
    while (subtitle_next_paragraph(&cursor, paragraph, sizeof(paragraph))) {
        if (paragraph[0] == '\0') {
            continue;
        }
        if (wn_text_block_get(paragraph, family, size, weight, text_w,
                              line_height, &block) != 0) {
            continue;
        }
        total_h += block.box_height;
    }
    if (total_h <= 0.0f) {
        return 0;
    }
    box_w = text_w + WN_SUBTITLE_PAD_X * 2.0f;
    box_h = total_h + WN_SUBTITLE_PAD_Y * 2.0f;
    box_x = content_x + (content_w - box_w) * 0.5f;
    box_y = content_y + content_h - bottom_inset - box_h;
    if (box_y < content_y) {
        box_y = content_y;
    }

    wn_paint_use_item(c, item);
    box_first = c->vertex_count;
    set_overlay_clip(c, &item->clip);
    wn_paint_box(c, box_x, box_y, box_w, box_h, 0.0f, WN_SUBTITLE_BG_COLOR);
    draw = wn_core_draw_for_item(c, order);
    if (draw != NULL) {
        /* The controls pass may already own this range; extending it keeps the
         * box in the same overlay batch the layered replay draws after the
         * frame. */
        if (draw->control.count == 0) {
            draw->control.first = box_first;
            draw->control.clip = item->clip;
        }
        draw->control.count = c->vertex_count - draw->control.first;
    }

    set_glyph_clip(c, &item->clip);
    glyph_first = c->glyph_vertex_count;
    paragraph_y = box_y + WN_SUBTITLE_PAD_Y;
    cursor = text;
    while (subtitle_next_paragraph(&cursor, paragraph, sizeof(paragraph))) {
        int line_index;
        if (paragraph[0] == '\0') {
            continue;
        }
        if (wn_text_block_get(paragraph, family, size, weight, text_w,
                              line_height, &block) != 0) {
            continue;
        }
        for (line_index = 0; line_index < block.line_count; ++line_index) {
            const wn_text_line *line = &block.layout->lines[line_index];
            float baseline = paragraph_y + block.half_leading + block.ascent +
                             (float)line_index * block.line_height;
            subtitle_push_line(c, line, block.line_count == 1, family, size,
                               weight, box_x + WN_SUBTITLE_PAD_X, baseline,
                               text_w);
        }
        paragraph_y += block.box_height;
    }
    if (draw != NULL && c->glyph_vertex_count > glyph_first) {
        /* build_text_geometry keeps this span for non-text items. */
        draw->glyph.first = glyph_first;
        draw->glyph.clip = item->clip;
        draw->glyph.count = c->glyph_vertex_count - glyph_first;
    }
    return c->vertex_count > box_first ||
           (draw != NULL && draw->glyph.count > 0);
}

void build_subtitles(wn_core *c)
{
    int order;
    if (c == NULL || c->media == NULL || c->text_atlas == NULL) {
        return;
    }
    for (order = 0; order < c->paint_item_count; ++order) {
        const WnPaintItem *item = &c->paint_items[order];
        int node = item->node;
        if (c->nodes[node].kind != R2_NODE_VIDEO) {
            continue;
        }
        if (!c->media[node].subtitle_active) {
            continue;
        }
        (void)build_subtitle_node(c, item, order, node);
    }
    wn_paint_use_item(c, NULL);
}
