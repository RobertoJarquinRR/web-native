/*
 * glyphs.c - text run geometry for the display list.
 *
 * One pass over the paint items: shape each text node with the atlas, apply
 * text-align per line and text-overflow: ellipsis (single line only) and push
 * one quad per packed glyph into the shared glyph stream. Color, weight,
 * family and size come from the state/core accessors so a state override
 * changes the run exactly like layout does.
 */
#include <math.h>

#include "paint_internal.h"

void build_text_geometry(wn_core *c, float viewport_w, float viewport_h)
{
    int order_index;
    for (order_index = 0; order_index < c->paint_item_count; ++order_index) {
        const WnPaintItem *item = &c->paint_items[order_index];
        int node = item->node;
        const UiNode *n = &c->nodes[node];
        const wn_rect *r;
        unsigned int color;
        uint8_t a, cr, cg, cb;
        int j;
        wn_paint_draw *draw = wn_core_draw_for_item(c, order_index);
        int glyph_first = c->glyph_vertex_count;
        if (draw != NULL) {
            /* E7b: the subtitle pass records its glyph span on the video item
             * before this pass; keep that range instead of resetting it, so a
             * layered replay still draws the cue text after the frame. */
            if (draw->glyph.count == 0) {
                draw->glyph.first = glyph_first;
                draw->glyph.clip = item->clip;
            }
            glyph_first = draw->glyph.first;
        }
        if (n->kind != R2_NODE_TEXT) {
            continue;
        }
        r = &c->rects[node];
        color = wn_core_node_text_color(c, node);
        a = (uint8_t)((color >> 24) & 0xFFu);
        if (a == 0) {
            continue;
        }
        int weight = wn_core_node_font_weight(c, node);
        const char *family = wn_core_node_font_family(c, node);
        float size = wn_core_node_font_size(c, node);
        wn_paint_use_item(c, item);
        set_glyph_clip(c, &item->clip);
        cr = (uint8_t)((color >> 16) & 0xFFu);
        cg = (uint8_t)((color >> 8) & 0xFFu);
        cb = (uint8_t)(color & 0xFFu);

        {
            const char *text = c->text_override[node] != NULL ? c->text_override[node] : n->text;
            float wrap_width = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
            wn_text_block block;
            const wn_text_line_layout *layout;
            float node_leading;
            float avail = 0.0f;
            int align_per_line = 0;
            if (wn_text_block_get(text, family, size, weight,
                                  wrap_width, WN_LINE_HEIGHT(n), &block) != 0) {
                continue;
            }
            layout = block.layout;
            node_leading = r->h > block.box_height
                               ? (r->h - block.box_height) * 0.5f
                               : 0.0f;
            /* `text-align` shifts each line inside the parent content box.
             * Flex and grid parents already position the text item. */
            if (WN_TEXT_ALIGN(n) != 0 && c->parent[node] >= 0) {
                const UiNode *p = &c->nodes[c->parent[node]];
                if (p->kind == R2_NODE_BLOCK) {
                    avail = c->rects[c->parent[node]].w - p->padding[1] - p->padding[3];
                    align_per_line = 1;
                }
            }
            for (int line_index = 0; line_index < layout->line_count; ++line_index) {
                const wn_text_line *line = &layout->lines[line_index];
                const wn_atlas_run *run = wn_text_atlas_shape(
                    c->text_atlas, line->text, family, size, weight);
                float align_dx = 0.0f;
                float baseline;
                int draw_count;
                int ellipsis = 0;
                float ellipsis_x = 0.0f;
                const wn_atlas_run *ellipsis_run = NULL;
                if (run == NULL) {
                    continue;
                }
                draw_count = run->count;
                /* `text-overflow: ellipsis` is single-line only: with more than
                 * one line the box wraps normally and the flag is inert. The
                 * flag is only emitted for `overflow: hidden` boxes. */
                if ((n->text_flags & WN_TEXT_FLAG_ELLIPSIS) != 0u &&
                    layout->line_count == 1 && line->width > wrap_width) {
                    ellipsis_run = wn_text_atlas_shape(
                        c->text_atlas, "\xE2\x80\xA6", family, size, weight);
                    if (ellipsis_run != NULL && ellipsis_run->count > 0) {
                        float ellipsis_width = ellipsis_run->width;
                        float limit = wrap_width - ellipsis_width;
                        int i;
                        if (limit < 0.0f) {
                            limit = 0.0f;
                        }
                        ellipsis = 1;
                        ellipsis_x = wrap_width - ellipsis_width;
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
                if (align_per_line) {
                    float extent = layout->line_count == 1 ? r->w : line->width;
                    float room = avail - extent;
                    if (room > 0.0f) {
                        align_dx = WN_TEXT_ALIGN(n) == 1 ? room * 0.5f : room;
                    }
                }
                baseline = r->y + node_leading + block.half_leading + block.ascent +
                           (float)line_index * block.line_height;
                for (j = 0; j < draw_count; ++j) {
                    const wn_text_glyph *glyph = &run->glyphs[j];
                    const wn_atlas_glyph *packed = wn_text_atlas_glyph(
                        c->text_atlas, family, size, weight,
                        glyph->glyph);
                    float x;
                    float y;
                    if (packed == NULL || packed->width <= 0 || packed->height <= 0) {
                        continue;
                    }
                    x = floorf(r->x + align_dx + glyph->x + (float)packed->bearing_x + 0.5f);
                    y = floorf(baseline + (float)packed->bearing_y + 0.5f);
                    push_glyph_quad(c, x, y, (float)packed->width, (float)packed->height,
                                    packed->u0, packed->v0, packed->u1, packed->v1,
                                    viewport_w, viewport_h, cr, cg, cb, a);
                }
                if (ellipsis) {
                    int i;
                    for (i = 0; i < ellipsis_run->count; ++i) {
                        const wn_text_glyph *glyph = &ellipsis_run->glyphs[i];
                        const wn_atlas_glyph *packed = wn_text_atlas_glyph(
                            c->text_atlas, family, size, weight,
                            glyph->glyph);
                        float x;
                        float y;
                        if (packed == NULL || packed->width <= 0 ||
                            packed->height <= 0) {
                            continue;
                        }
                        x = floorf(r->x + align_dx + ellipsis_x + glyph->x +
                                   (float)packed->bearing_x + 0.5f);
                        y = floorf(baseline + (float)packed->bearing_y + 0.5f);
                        push_glyph_quad(c, x, y, (float)packed->width,
                                        (float)packed->height, packed->u0,
                                        packed->v0, packed->u1, packed->v1,
                                        viewport_w, viewport_h, cr, cg, cb, a);
                    }
                }
            }
        }
        if (draw != NULL) {
            draw->glyph.count = c->glyph_vertex_count - glyph_first;
        }
    }
}
