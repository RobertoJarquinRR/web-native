/*
 * flex.c - flex lines, wrapping, grow/shrink/basis and alignment.
 *
 * Keeps the documented R2 behaviour: same wrap shrink rule, same margin:auto
 * handling and the same line measurement order. Items are measured at (0,0),
 * broken into lines, grown, then placed and translated into position.
 */
#include <math.h>
#include <stdlib.h>

#include "core/kind_ops.h"
#include "core/layout_internal.h"

static float align_offset(int align, float extent, float size)
{
    if (align == ALIGN_CENTER) {
        return (extent - size) * 0.5f;
    }
    if (align == ALIGN_END) {
        return extent - size;
    }
    return 0.0f;
}

static void justify_offsets(int justify, float free, int count, float gap,
                            float *start, float *spacing)
{
    if (count <= 1) {
        *start = (justify == JUSTIFY_CENTER) ? free * 0.5f
               : (justify == JUSTIFY_END) ? free : 0.0f;
        *spacing = gap;
        return;
    }
    if (justify == JUSTIFY_CENTER) {
        *start = free * 0.5f;
        *spacing = gap;
    } else if (justify == JUSTIFY_END) {
        *start = free;
        *spacing = gap;
    } else if (justify == JUSTIFY_SPACE_BETWEEN) {
        *start = 0.0f;
        *spacing = gap + free / (float)(count - 1);
    } else {
        *start = 0.0f;
        *spacing = gap;
    }
}
static float layout_flex_children(wn_core *c, int parent, float content_x,
                                  float content_y, float content_w,
                                  float content_h)
{
    const UiNode *p = &c->nodes[parent];
    int *items;
    float *item_w;
    float *item_h;
    int *line_start;
    int *line_count;
    float *line_cross;
    float *line_main;
    float *base_main;
    float *target_main;
    float *min_main;
    float *max_main;
    char *frozen;
    char *block;
    int count = 0;
    int child;

    for (child = c->first_child[parent]; child >= 0; child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible[child] ||
            WN_IS_OUT_OF_FLOW(&c->nodes[child])) {
            continue;
        }
        ++count;
    }
    if (count == 0) {
        return 0.0f;
    }
    block = (char *)malloc((size_t)count *
                           (3u * sizeof(int) + 8u * sizeof(float) + 1u));
    if (block == NULL) {
        return 0.0f;
    }
    items = (int *)block;
    line_start = items + count;
    line_count = line_start + count;
    item_w = (float *)(line_count + count);
    item_h = item_w + count;
    line_cross = item_h + count;
    line_main = line_cross + count;
    base_main = line_main + count;
    target_main = base_main + count;
    min_main = target_main + count;
    max_main = min_main + count;
    frozen = (char *)(max_main + count);

    count = 0;
    for (child = c->first_child[parent]; child >= 0; child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible[child] ||
            WN_IS_OUT_OF_FLOW(&c->nodes[child])) {
            continue;
        }
        items[count] = child;
        ++count;
    }

    const int row = (p->direction == 0);
    const int wrap = (p->wrap != 0);
    const float gap = p->gap > 0.0f ? p->gap : 0.0f;
    int k;

    /* 1. Measure every item at (0,0). Blob v9 keeps this pass free of
     * min/max clamping: the flex base size is the content size, and the
     * hypothetical main size is clamped in step 2b. */
    c->layout_no_bounds = 1;
    for (k = 0; k < count; ++k) {
        int id = items[k];
        const UiNode *n = &c->nodes[id];
        float forced = -1.0f;
        float basis = WN_FLEX_BASIS(n);
        if (n->width < 0.0f && n->width_pct == 0.0f) {
            float margins = n->margin[1] + n->margin[3];
            float limit = fmaxf(content_w - margins, 0.0f);
            if (row) {
                forced = fminf(limit, wn_intrinsic_width(c, id, content_w));
            } else if (p->align != ALIGN_STRETCH) {
                forced = fminf(limit, wn_intrinsic_width(c, id, content_w));
            }
        }
        if (basis >= 0.0f) {
            if (row) {
                forced = basis + WN_DECL_W(n);
            } else {
                float saved = c->nodes[id].height;
                c->nodes[id].height = basis - WN_DECL_H(n);
                layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0, forced, -1.0f);
                c->nodes[id].height = saved;
                item_w[k] = c->rects[id].w;
                item_h[k] = c->rects[id].h;
                continue;
            }
        }
        layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0, forced, -1.0f);
        item_w[k] = c->rects[id].w;
        item_h[k] = c->rects[id].h;
    }
    c->layout_no_bounds = 0;

    /* 2. Break into lines (wrap) or use one line with up-to-20% shrink. */
    int lines = 0;
    if (wrap) {
        int start = 0;
        while (start < count) {
            int remaining = count - start;
            int take = 1;
            int used_shrink = 0;
            float shrink_scale = 1.0f;
            if (remaining == 1) {
                take = 1;
                float base = row ? item_w[start] : item_h[start];
                float limit = row ? content_w : content_h;
                if (limit < 0.0f) {
                    limit = base;
                }
                if (base > limit) {
                    shrink_scale = limit / base;
                    used_shrink = 1;
                }
            } else {
                for (k = remaining; k >= 2; --k) {
                    float sum = 0.0f;
                    int j;
                    for (j = start; j < start + k; ++j) {
                        sum += row ? item_w[j] : item_h[j];
                    }
                    float need = sum + gap * (float)(k - 1);
                    float limit = row ? content_w : content_h;
                    if (limit < 0.0f) {
                        continue;
                    }
                    if (need <= limit + 0.01f) {
                        take = k;
                        break;
                    }
                    float scale = (limit - gap * (float)(k - 1)) / sum;
                    if (scale >= 0.80f) {
                        take = k;
                        shrink_scale = scale;
                        used_shrink = 1;
                        break;
                    }
                }
                if (take == 1 && remaining > 1) {
                    float base = row ? item_w[start] : item_h[start];
                    float limit = row ? content_w : content_h;
                    if (limit >= 0.0f && base > limit) {
                        shrink_scale = limit / base;
                        used_shrink = 1;
                    }
                }
            }
            if (used_shrink) {
                int j;
                for (j = start; j < start + take; ++j) {
                    if (row) {
                        item_w[j] *= shrink_scale;
                    } else {
                        item_h[j] *= shrink_scale;
                    }
                }
            }
            line_start[lines] = start;
            line_count[lines] = take;
            line_main[lines] = 0.0f;
            float cross = 0.0f;
            int j;
            for (j = start; j < start + take; ++j) {
                line_main[lines] += row ? item_w[j] : item_h[j];
                float value = row ? item_h[j] : item_w[j];
                if (value > cross) {
                    cross = value;
                }
            }
            line_main[lines] += gap * (float)(take - 1);
            line_cross[lines] = cross;
            ++lines;
            start += take;
        }
    } else {
        line_start[0] = 0;
        line_count[0] = count;
        line_main[0] = 0.0f;
        line_cross[0] = 0.0f;
        int j;
        for (j = 0; j < count; ++j) {
            line_main[0] += row ? item_w[j] : item_h[j];
            float value = row ? item_h[j] : item_w[j];
            if (value > line_cross[0]) {
                line_cross[0] = value;
            }
        }
        line_main[0] += gap * (float)(count - 1);
        lines = 1;
        float limit = row ? content_w : content_h;
        if (limit >= 0.0f && line_main[0] > limit + 0.01f && count > 0) {
            float base_sum = 0.0f;
            for (j = 0; j < count; ++j) {
                base_sum += row ? item_w[j] : item_h[j];
            }
            float scale = (limit - gap * (float)(count - 1)) / base_sum;
            /* A lone overflowing item shrinks when flex-shrink allows it: the
             * 20% heuristic only exists for multi-item lines (wave 1 keeps
             * that rule). flex-shrink: 0 still overflows. */
            if (scale < 1.0f &&
                (scale >= 0.80f ||
                 (count == 1 &&
                  WN_FLEX_SHRINK(&c->nodes[items[0]]) > 0.0f))) {
                for (j = 0; j < count; ++j) {
                    if (row) {
                        item_w[j] *= scale;
                    } else {
                        item_h[j] *= scale;
                    }
                }
                line_main[0] = limit;
            }
        }
    }

    /* 2a-bis. Blob v9: clamp every item's cross size before the single-line
     * cross-size override. This makes an auto-height row account for a child
     * min-height in the line cross size (intrinsic contribution). */
    {
        int li;
        for (li = 0; li < lines; ++li) {
            int start = line_start[li];
            int take = line_count[li];
            int j;
            for (j = start; j < start + take; ++j) {
                int id = items[j];
                float value;
                if (row) {
                    float clamped = wn_layout_clamp_height(c, id, item_h[j], content_h);
                    if (fabsf(clamped - item_h[j]) > 0.0001f) {
                        item_h[j] = clamped;
                        layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0,
                                    item_w[j], clamped);
                        item_w[j] = c->rects[id].w;
                    }
                    value = item_h[j];
                } else {
                    float clamped = wn_layout_clamp_width(c, id, item_w[j], content_w);
                    if (fabsf(clamped - item_w[j]) > 0.0001f) {
                        item_w[j] = clamped;
                        layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0,
                                    clamped, -1.0f);
                        item_h[j] = c->rects[id].h;
                    }
                    value = item_w[j];
                }
                if (value > line_cross[li]) {
                    line_cross[li] = value;
                }
            }
        }
    }

    /* 2b. Blob v9 main-axis sizing. Grow distributes free space from the
     * content base, clamps each hypothetical size to min/max and freezes a
     * violated item so the remaining free space goes to the others (CSS
     * Flexbox 9.7). Items that do not grow are clamped directly. */
    {
        int li;
        for (li = 0; li < lines; ++li) {
            int start = line_start[li];
            int take = line_count[li];
            float limit = row ? content_w : content_h;
            float free;
            float grow_sum = 0.0f;
            int j;
            int guard = 0;
            if (take <= 0) {
                continue;
            }
            for (j = start; j < start + take; ++j) {
                int id = items[j];
                const UiNode *n = &c->nodes[id];
                float decl = row ? WN_DECL_W(n) : WN_DECL_H(n);
                float min_prop = row ? wn_layout_min_width(c, id, content_w)
                                     : wn_layout_min_height(c, id, content_h);
                float max_prop = row ? wn_layout_max_width(c, id, content_w)
                                     : wn_layout_max_height(c, id, content_h);
                base_main[j] = row ? item_w[j] : item_h[j];
                target_main[j] = base_main[j];
                frozen[j] = 0;
                min_main[j] = min_prop >= 0.0f ? min_prop + decl : 0.0f;
                max_main[j] = max_prop >= 0.0f ? max_prop + decl : 1.0e30f;
                if (min_prop >= 0.0f && max_prop >= 0.0f && min_prop > max_prop) {
                    max_main[j] = min_main[j];
                }
                grow_sum += WN_FLEX_GROW(n);
            }
            free = limit >= 0.0f ? limit - line_main[li] : 0.0f;
            if (limit >= 0.0f && free > 0.01f && grow_sum > 0.0f) {
                for (;;) {
                    float active_grow = 0.0f;
                    float frozen_sum = 0.0f;
                    float base_unfrozen = 0.0f;
                    int changed = 0;
                    for (j = start; j < start + take; ++j) {
                        if (frozen[j]) {
                            frozen_sum += target_main[j];
                        } else {
                            active_grow += WN_FLEX_GROW(&c->nodes[items[j]]);
                            base_unfrozen += base_main[j];
                        }
                    }
                    if (active_grow <= 0.0f) {
                        for (j = start; j < start + take; ++j) {
                            if (!frozen[j]) {
                                float value = base_main[j];
                                if (value < min_main[j]) value = min_main[j];
                                if (value > max_main[j]) value = max_main[j];
                                target_main[j] = value;
                                frozen[j] = 1;
                            }
                        }
                        break;
                    }
                    {
                        float remaining = limit - gap * (float)(take - 1) -
                                          frozen_sum - base_unfrozen;
                        for (j = start; j < start + take; ++j) {
                            float value;
                            float clamped;
                            if (frozen[j]) {
                                continue;
                            }
                            value = base_main[j] +
                                    remaining * WN_FLEX_GROW(&c->nodes[items[j]]) /
                                    active_grow;
                            clamped = value;
                            if (clamped < min_main[j]) clamped = min_main[j];
                            if (clamped > max_main[j]) clamped = max_main[j];
                            if (fabsf(clamped - value) > 0.0001f) {
                                target_main[j] = clamped;
                                frozen[j] = 1;
                                changed = 1;
                            }
                        }
                        if (!changed) {
                            for (j = start; j < start + take; ++j) {
                                if (!frozen[j]) {
                                    target_main[j] = base_main[j] +
                                        remaining * WN_FLEX_GROW(&c->nodes[items[j]]) /
                                        active_grow;
                                }
                            }
                            break;
                        }
                    }
                    if (++guard > take + 2) {
                        break;
                    }
                }
            } else {
                for (j = start; j < start + take; ++j) {
                    float value = base_main[j];
                    if (value < min_main[j]) value = min_main[j];
                    if (value > max_main[j]) value = max_main[j];
                    target_main[j] = value;
                }
            }
            for (j = start; j < start + take; ++j) {
                int id = items[j];
                const UiNode *n = &c->nodes[id];
                float previous = row ? item_w[j] : item_h[j];
                if (fabsf(target_main[j] - previous) <= 0.0001f) {
                    continue;
                }
                if (row) {
                    item_w[j] = target_main[j];
                    layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0,
                                item_w[j], -1.0f);
                    item_h[j] = c->rects[id].h;
                } else {
                    float saved = c->nodes[id].height;
                    c->nodes[id].height = target_main[j] - WN_DECL_H(n);
                    layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0,
                                -1.0f, -1.0f);
                    c->nodes[id].height = saved;
                    item_h[j] = target_main[j];
                    item_w[j] = c->rects[id].w;
                }
            }
            line_main[li] = 0.0f;
            line_cross[li] = 0.0f;
            for (j = start; j < start + take; ++j) {
                float main_value = row ? item_w[j] : item_h[j];
                float cross_value = row ? item_h[j] : item_w[j];
                line_main[li] += main_value;
                if (cross_value > line_cross[li]) {
                    line_cross[li] = cross_value;
                }
            }
            line_main[li] += gap * (float)(take - 1);
        }
    }

    /* Single line: the line cross size is the container's inner cross size
     * when that is definite. */
    if (lines == 1) {
        if (row && content_h >= 0.0f) {
            line_cross[0] = content_h;
        } else if (!row && content_w >= 0.0f) {
            line_cross[0] = content_w;
        }
    }

    /* 3. Place lines and translate the measured subtrees. */
    float cross_origin = 0.0f;
    float return_main = 0.0f;
    int l;
    for (l = 0; l < lines; ++l) {
        int start = line_start[l];
        int take = line_count[l];
        float limit = row ? content_w : (content_h >= 0.0f ? content_h : line_main[l]);
        float free = limit - line_main[l];
        if (free < 0.0f) {
            free = 0.0f;
        }
        /* Main-axis auto margins absorb the free space before
         * justify-content (CSS). `margin-top:auto` in a column pins the item
         * to the bottom; `margin-left/right:auto` centres/splits in a row. */
        float auto_unit = 0.0f;
        {
            int auto_sides = 0;
            int scan;
            for (scan = start; scan < start + take; ++scan) {
                const UiNode *an = &c->nodes[items[scan]];
                (void)an;
                if (row) {
                    auto_sides += WN_MARGIN_AUTO(an, 3) + WN_MARGIN_AUTO(an, 1);
                } else {
                    auto_sides += WN_MARGIN_AUTO(an, 0) + WN_MARGIN_AUTO(an, 2);
                }
            }
            if (auto_sides > 0) {
                auto_unit = free / (float)auto_sides;
                free = 0.0f;
            }
        }
        float start_off, spacing;
        justify_offsets(p->justify, free, take, gap, &start_off, &spacing);
        float cursor = start_off;
        float auto_used = 0.0f;
        int j;
        for (j = start; j < start + take; ++j) {
            int id = items[j];
            const UiNode *n = &c->nodes[id];
            float w = item_w[j];
            float h = item_h[j];
            float cross_extent = line_cross[l];
            if (row) {
                if (WN_MARGIN_AUTO(n, 3)) {
                    auto_used += auto_unit;
                }
                if (p->align == ALIGN_STRETCH && n->height < 0.0f && n->height_pct == 0.0f) {
                    h = cross_extent;
                }
                h = wn_layout_clamp_height(c, id, h, content_h);
                float off = align_offset(p->align, cross_extent, h);
                if (WN_MARGIN_AUTO(n, 0) && WN_MARGIN_AUTO(n, 2)) {
                    off = (cross_extent - h) * 0.5f;
                } else if (WN_MARGIN_AUTO(n, 0)) {
                    off = cross_extent - h;
                } else if (WN_MARGIN_AUTO(n, 2)) {
                    off = 0.0f;
                }
                c->rects[id].w = w;
                c->rects[id].h = h;
                translate_subtree(c, id, content_x + cursor + auto_used,
                                  content_y + cross_origin + off);
                cursor += w + spacing;
                if (WN_MARGIN_AUTO(n, 1)) {
                    auto_used += auto_unit;
                }
            } else {
                if (WN_MARGIN_AUTO(n, 0)) {
                    auto_used += auto_unit;
                }
                if (p->align == ALIGN_STRETCH && n->width < 0.0f && n->width_pct == 0.0f) {
                    w = cross_extent;
                }
                w = wn_layout_clamp_width(c, id, w, content_w);
                float off = align_offset(p->align, cross_extent, w);
                if (WN_MARGIN_AUTO(n, 3) && WN_MARGIN_AUTO(n, 1)) {
                    off = (cross_extent - w) * 0.5f;
                } else if (WN_MARGIN_AUTO(n, 3)) {
                    off = cross_extent - w;
                } else if (WN_MARGIN_AUTO(n, 1)) {
                    off = 0.0f;
                }
                c->rects[id].w = w;
                c->rects[id].h = h;
                translate_subtree(c, id, content_x + cross_origin + off,
                                  content_y + cursor + auto_used);
                cursor += h + spacing;
                if (WN_MARGIN_AUTO(n, 2)) {
                    auto_used += auto_unit;
                }
            }
        }
        cross_origin += line_cross[l] + gap;
        if (row) {
            return_main += line_cross[l];
            if (l + 1 < lines) {
                return_main += gap;
            }
        } else if (line_main[l] > return_main) {
            return_main = line_main[l];
        }
    }

    free(block);
    return return_main;
}
float wn_layout_flex_children(wn_core *c, int node, float content_x, float content_y,
                              float content_w, float content_h)
{
    return content_y + layout_flex_children(c, node, content_x, content_y, content_w, content_h);
}