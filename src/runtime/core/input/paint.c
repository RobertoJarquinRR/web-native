/*
 * paint.c - input text run, selection quad, focus ring, caret and composition.
 *
 * Both passes walk the ordered paint list and only touch input nodes. The glyph
 * pass shapes the value (or placeholder, or composition) with the atlas; the
 * decoration pass paints the focus ring, the translucent selection, the caret
 * and the composition underline. Synthetic post-pass: neither is a node.
 */

#include <math.h>

#include "core/input_internal.h"

static int input_ime_origin_index(const wn_core *c, int node)
{
    int start;
    int end;
    input_selection_bounds(c, node, &start, &end);
    if (start < end) {
        return start;
    }
    return c->input_cursor[node];
}

/* Baseline of the single editor line, shared by value and composition glyphs. */
static float input_baseline(wn_core *c, int node, const wn_rect *content)
{
    const wn_atlas_run *run = input_run(c, node, input_text(c, node));
    float ascent = 0.0f;
    float descent = 0.0f;
    if (run != NULL && (run->count > 0 || run->ascent > 0.0f)) {
        ascent = run->ascent;
        descent = run->descent;
    } else {
        float line_height = input_line_height(c, node);
        (void)input_line_metrics(c, node, &ascent, &line_height);
        descent = line_height - ascent;
    }
    return content->y + (content->h - (ascent + descent)) * 0.5f + ascent;
}

void build_input_text_geometry(wn_core *c, float viewport_w, float viewport_h)
{
    int order_index;
    for (order_index = 0; order_index < c->paint_item_count; ++order_index) {
        const WnPaintItem *item = &c->paint_items[order_index];
        int node = item->node;
        const UiNode *n = &c->nodes[node];
        const WnInputRecord *record = input_record(c, node);
        const char *value;
        const char *text;
        unsigned int color;
        uint8_t a, cr, cg, cb;
        wn_rect content;
        wn_rect clip;
        float scroll;
        int use_placeholder;
        int composing;
        int weight;
        const char *family;
        float size;
        wn_paint_draw *draw = wn_core_draw_for_item(c, order_index);
        int glyph_first = c->glyph_vertex_count;
        if (n->kind != R2_NODE_INPUT || record == NULL) {
            continue;
        }
        weight = wn_core_node_font_weight(c, node);
        family = wn_core_node_font_family(c, node);
        size = wn_core_node_font_size(c, node);
        value = input_text(c, node);
        composing = c->ime_node == node;
        /* While composing, the composition replaces the placeholder and is
         * painted at the caret; the value stays visible. */
        use_placeholder = value[0] == '\0' && record->placeholder[0] != '\0' &&
                          !composing;
        text = use_placeholder ? record->placeholder : value;
        if (text[0] == '\0' && !(composing && c->ime_text[0] != '\0')) {
            continue;
        }
        color = use_placeholder ? WN_INPUT_PLACEHOLDER_COLOR
                                : wn_core_node_text_color(c, node);
        a = (uint8_t)((color >> 24) & 0xFFu);
        if (a == 0u) {
            continue;
        }
        content = input_content_rect(c, node);
        clip = rect_intersection(item->clip, content);
        if (rect_is_empty(clip)) {
            continue;
        }
        input_update_scroll(c, node);
        scroll = c->input_scroll[node];
        wn_paint_use_item(c, item);
        set_glyph_clip(c, &clip);
        if (draw != NULL) {
            draw->input_glyph.first = glyph_first;
            draw->input_glyph.clip = clip;
        }
        cr = (uint8_t)((color >> 16) & 0xFFu);
        cg = (uint8_t)((color >> 8) & 0xFFu);
        cb = (uint8_t)(color & 0xFFu);
        /* Single-line inputs center the line box vertically, like a browser
         * text field; a content box shorter than the line still overflows
         * symmetrically and is clipped. */
        {
            const wn_atlas_run *run = input_run(c, node, text);
            float baseline = input_baseline(c, node, &content);
            if (run != NULL) {
                for (int i = 0; i < run->count; ++i) {
                    const wn_atlas_glyph *packed = wn_text_atlas_glyph(
                        c->text_atlas, family, size, weight,
                        run->glyphs[i].glyph);
                    if (packed == NULL || packed->width <= 0 || packed->height <= 0) {
                        continue;
                    }
                    float x = floorf(content.x + run->glyphs[i].x - scroll +
                                     (float)packed->bearing_x + 0.5f);
                    float y = floorf(baseline + (float)packed->bearing_y + 0.5f);
                    push_glyph_quad(c, x, y, (float)packed->width, (float)packed->height,
                                    packed->u0, packed->v0, packed->u1, packed->v1,
                                    viewport_w, viewport_h, cr, cg, cb, a);
                }
            }
            /* Composition text is painted after the value at the caret origin
             * (the selection start when a commit will replace it). Underline is
             * added by build_input_decorations. */
            if (composing && c->ime_text[0] != '\0') {
                const wn_atlas_run *ime_run = input_run(c, node, c->ime_text);
                float origin = content.x +
                               input_prefix_width(c, node, value,
                                                  input_ime_origin_index(c, node)) -
                               scroll;
                if (ime_run != NULL) {
                    for (int i = 0; i < ime_run->count; ++i) {
                        const wn_atlas_glyph *packed = wn_text_atlas_glyph(
                            c->text_atlas, family, size,
                            weight, ime_run->glyphs[i].glyph);
                        if (packed == NULL || packed->width <= 0 ||
                            packed->height <= 0) {
                            continue;
                        }
                        float x = floorf(origin + ime_run->glyphs[i].x +
                                         (float)packed->bearing_x + 0.5f);
                        float y = floorf(baseline + (float)packed->bearing_y + 0.5f);
                        push_glyph_quad(c, x, y, (float)packed->width,
                                        (float)packed->height, packed->u0,
                                        packed->v0, packed->u1, packed->v1,
                                        viewport_w, viewport_h, cr, cg, cb, a);
                    }
                }
            }
        }
        if (draw != NULL) {
            draw->input_glyph.count = c->glyph_vertex_count - glyph_first;
        }
    }
}

/* Selection quad, focus ring and caret. Solids are painted before glyphs, so
 * this runs after every background but before build_text_geometry. */
void build_input_decorations(wn_core *c)
{
    int order_index;
    /* Synthetic post-pass: decorations are not nodes/items; they reuse the
     * owning input item's clip and paint attrs. */
    for (order_index = 0; order_index < c->paint_item_count; ++order_index) {
        const WnPaintItem *item = &c->paint_items[order_index];
        int node = item->node;
        const UiNode *n = &c->nodes[node];
        const WnInputRecord *record = input_record(c, node);
        wn_rect content;
        wn_rect clip;
        float scroll;
        int start;
        int end;
        int decoration_first = c->vertex_count;
        int body_first;
        wn_paint_draw *draw = wn_core_draw_for_item(c, order_index);
        if (n->kind != R2_NODE_INPUT || record == NULL) {
            continue;
        }
        content = input_content_rect(c, node);
        input_update_scroll(c, node);
        scroll = c->input_scroll[node];
        wn_paint_use_item(c, item);

        if (c->input_focus == node) {
            const wn_rect *r = &c->rects[node];
            const float ring = 2.0f;
            set_solid_clip(c, &item->clip);
            push_rounded_ring(c, r->x, r->y, r->w, r->h, n->border_radius, ring,
                              WN_INPUT_FOCUS_COLOR);
        }
        body_first = c->vertex_count;
        if (draw != NULL) {
            draw->decoration.first = decoration_first;
            draw->decoration.count = body_first - decoration_first;
            draw->decoration.clip = item->clip;
        }

        clip = rect_intersection(item->clip, content);
        if (rect_is_empty(clip)) {
            continue;
        }
        set_solid_clip(c, &clip);
        if (draw != NULL) {
            draw->input_body.first = body_first;
            draw->input_body.clip = clip;
        }

        if (c->input_focus == node && input_has_selection(c, node)) {
            float x0;
            float x1;
            input_selection_bounds(c, node, &start, &end);
            x0 = content.x +
                 input_prefix_width(c, node, input_text(c, node), start) - scroll;
            x1 = content.x + input_prefix_width(c, node, input_text(c, node), end) - scroll;
            if (x0 < content.x) {
                x0 = content.x;
            }
            if (x1 > content.x + content.w) {
                x1 = content.x + content.w;
            }
            if (x1 > x0) {
                push_quad(c, x0, content.y, x1 - x0, content.h,
                          (float)c->width, (float)c->height,
                          WN_INPUT_SELECTION_COLOR);
            }
        }

        if (c->input_focus == node && wn_core_caret_visible(c)) {
            float caret = content.x +
                          input_prefix_width(c, node, input_text(c, node),
                                             c->input_cursor[node]) -
                          scroll;
            float max_caret = content.x + content.w - WN_INPUT_CARET_WIDTH;
            if (caret < content.x) {
                caret = content.x;
            }
            if (caret > max_caret) {
                caret = max_caret;
            }
            caret = floorf(caret + 0.5f);
            if (content.h > 2.0f) {
                push_quad(c, caret, content.y + 1.0f, WN_INPUT_CARET_WIDTH,
                          content.h - 2.0f, (float)c->width, (float)c->height,
                          n->text_color);
            }
        }
        if (c->input_focus == node && c->ime_node == node &&
            c->ime_text[0] != '\0') {
            float x0;
            float x1;
            float baseline;
            int origin = input_ime_origin_index(c, node);
            x0 = content.x +
                 input_prefix_width(c, node, input_text(c, node), origin) - scroll;
            x1 = x0 + input_prefix_width(c, node, c->ime_text,
                                         utf8_count(c->ime_text));
            if (x0 < content.x) {
                x0 = content.x;
            }
            if (x1 > content.x + content.w) {
                x1 = content.x + content.w;
            }
            baseline = input_baseline(c, node, &content);
            if (x1 > x0) {
                push_quad(c, x0, floorf(baseline + 1.0f), x1 - x0, 1.0f,
                          (float)c->width, (float)c->height, n->text_color);
            }
        }
        if (draw != NULL) {
            draw->input_body.count = c->vertex_count - body_first;
        }
    }
}
