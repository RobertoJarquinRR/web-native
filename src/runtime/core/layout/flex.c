/*
 * flex.c - flex lines, wrapping, flexible lengths and cross-axis alignment.
 *
 * Follows CSS Flexible Box Layout section 9:
 *   - 9.3 line breaking: items accumulate until the next outer main size would
 *     overflow a definite main size; only then does a line start. Wrapping no
 *     longer shrinks items to hide an overflow.
 *   - 9.4/9.6 cross sizing: a line's cross size is its largest outer cross size
 *     (border box plus cross margins). A single line with a definite cross size
 *     takes the container's inner cross size. Multi-line containers share the
 *     leftover cross space between lines under the default align-content:
 *     stretch. align-items: stretch gives an auto cross size the line size
 *     minus the item's cross margins and lays the item out again with that
 *     definite size, so its descendants stretch too.
 *   - 9.7 resolving flexible lengths: the iterative freeze loop with scaled
 *     shrink factors (flex-shrink * flex base size), the min/max floor and the
 *     "flex factor sum below one" rule. Margins are part of every outer
 *     contribution.
 * min:auto uses the content-based minimum size of 4.5, approximated by a
 * min-content walk that treats percentages as auto.
 */
#include <math.h>
#include <stdlib.h>

#include "core/kind_ops.h"
#include "core/layout_internal.h"

/* Margin sides: 0 top, 1 right, 2 bottom, 3 left. Main/cross invert with the
 * flex direction. */
static int main_start_side(int row) { return row ? 3 : 0; }
static int main_end_side(int row) { return row ? 1 : 2; }
static int cross_start_side(int row) { return row ? 0 : 3; }
static int cross_end_side(int row) { return row ? 2 : 1; }

/* A margin:auto contributes zero while flexible lengths are resolved; the
 * leftover space is handed to the auto margins during placement. */
static float margin_len(const UiNode *n, int side)
{
    return WN_MARGIN_AUTO(n, side) ? 0.0f : n->margin[side];
}

static float main_margin_sum(const UiNode *n, int row)
{
    return margin_len(n, main_start_side(row)) +
           margin_len(n, main_end_side(row));
}

static float cross_margin_sum(const UiNode *n, int row)
{
    return margin_len(n, cross_start_side(row)) +
           margin_len(n, cross_end_side(row));
}

static void justify_offsets(int justify, float free, int count, float gap,
                            float *start, float *spacing)
{
    *start = 0.0f;
    *spacing = gap;
    if (count <= 1) {
        if (justify == JUSTIFY_CENTER) {
            *start = free * 0.5f;
        } else if (justify == JUSTIFY_END) {
            *start = free;
        }
        return;
    }
    if (justify == JUSTIFY_CENTER) {
        *start = free * 0.5f;
    } else if (justify == JUSTIFY_END) {
        *start = free;
    } else if (justify == JUSTIFY_SPACE_BETWEEN && free > 0.0f) {
        *spacing = gap + free / (float)(count - 1);
    }
}

/* Cross-axis offset of an item's border box inside its line, margins and
 * margin:auto included (CSS 9.6). extent is the line's outer cross size.
 * `auto_margins` is 0 for the static position of an out-of-flow box, where
 * CSS 10.3.7 resolves auto margins to zero. */
static float cross_offset(int align, const UiNode *n, int row, float extent,
                          float size, float m_start, float m_end,
                          int auto_margins)
{
    int start_auto = auto_margins && WN_MARGIN_AUTO(n, cross_start_side(row));
    int end_auto = auto_margins && WN_MARGIN_AUTO(n, cross_end_side(row));
    if (start_auto || end_auto) {
        float slack = extent - size - m_start - m_end;
        if (slack < 0.0f) {
            slack = 0.0f;
        }
        if (start_auto && end_auto) {
            return m_start + slack * 0.5f;
        }
        return start_auto ? m_start + slack : m_start;
    }
    {
        float outer = size + m_start + m_end;
        if (align == ALIGN_CENTER) {
            return (extent - outer) * 0.5f + m_start;
        }
        if (align == ALIGN_END) {
            return extent - outer + m_start;
        }
    }
    return m_start;
}

/* CSS Flexbox 4.1: the static position of an absolutely positioned child of
 * a flex container is the position its margin box would have as the sole flex
 * item. Reuses the line placement rules above (justify offsets and
 * cross-alignment) instead of a second copy of the flex algorithm. Auto
 * margins contribute zero, as CSS 10.3.7 resolves them for an out-of-flow box
 * without definite opposite insets. `content_*` is the flex container's
 * content box and `outer_w/outer_h` the child's used border-box size; the
 * result is the child's margin-box origin inside that content box. */
void wn_layout_flex_static_position(wn_core *c, int parent, int node,
                                    float content_x, float content_y,
                                    float content_w, float content_h,
                                    float outer_w, float outer_h,
                                    float *out_x, float *out_y)
{
    const UiNode *p = &c->nodes[parent];
    const UiNode *n = &c->nodes[node];
    const int row = (p->direction == 0);
    const float main_size = row ? outer_w : outer_h;
    const float cross_size = row ? outer_h : outer_w;
    const float main_limit = row ? content_w : content_h;
    const float cross_extent = row ? content_h : content_w;
    const float main_start = margin_len(n, main_start_side(row));
    const float main_end = margin_len(n, main_end_side(row));
    const float cross_start = margin_len(n, cross_start_side(row));
    const float cross_end = margin_len(n, cross_end_side(row));
    const float free = main_limit - main_size - main_start - main_end;
    float start;
    float spacing;
    float cross;

    justify_offsets(p->justify, free, 1, 0.0f, &start, &spacing);
    cross = cross_offset(p->align, n, row, cross_extent, cross_size,
                         cross_start, cross_end, 0);
    if (row) {
        *out_x = content_x + start;
        *out_y = content_y + cross - cross_start;
    } else {
        *out_x = content_x + cross - cross_start;
        *out_y = content_y + start;
    }
}

/* Min-content width of a node's contents, ignoring the node's own width. Used
 * by the content-based automatic minimum size (CSS 4.5): a percentage or
 * calc() child against an auto-sized ancestor is auto (no basis) and must not
 * inflate the floor. Declared px widths still count: they cannot shrink. */
static float content_min_width(wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    const WnKindOps *ops = wn_kind_ops(n->kind);
    float content = 0.0f;
    int child;
    int count = 0;
    if (ops == NULL) {
        ops = wn_kind_ops(R2_NODE_BLOCK);
    }
    if (ops->is_leaf) {
        return ops->intrinsic_width(c, node, 0.0f);
    }
    {
        int row = (n->direction == 0);
        int nowrap = row && (n->wrap == 0);
        float sum = 0.0f;
        float maxv = 0.0f;
        for (child = c->first_child[node]; child >= 0;
             child = c->next_sibling[child]) {
            const UiNode *cn = &c->nodes[child];
            float cw;
            if (!c->alive[child] || !c->visible[child] ||
                WN_IS_OUT_OF_FLOW(cn)) {
                continue;
            }
            if (cn->width >= 0.0f && !WN_WIDTH_CALC(cn)) {
                cw = cn->width + WN_DECL_W(cn);
            } else {
                cw = content_min_width(c, child);
            }
            cw += margin_len(cn, 3) + margin_len(cn, 1);
            sum += cw;
            if (cw > maxv) {
                maxv = cw;
            }
            ++count;
        }
        content = nowrap ? sum + (n->gap > 0.0f ? n->gap : 0.0f) *
                               (float)(count - 1)
                         : maxv;
    }
    if (n->kind == R2_NODE_GRID && n->grid_mode == R2_GRID_AUTO_FILL &&
        n->grid_column_px > content) {
        content = n->grid_column_px;
    }
    return content + n->padding[1] + n->padding[3];
}

/* Automatic minimum main size (CSS Flexbox 4.5): the smaller of the specified
 * size suggestion (a calc() sum; an indefinite percentage basis is inert) and
 * the content suggestion. No height equivalent: a column keeps the zero floor. */
static float automatic_min_main(wn_core *c, int id, int row, float available)
{
    const UiNode *n = &c->nodes[id];
    float content;
    float specified = -1.0f;
    if (!row) {
        return 0.0f;
    }
    content = content_min_width(c, id);
    if (n->width >= 0.0f && !WN_WIDTH_CALC(n)) {
        specified = n->width + WN_DECL_W(n);
    } else if (n->width_pct > 0.0f && available >= 0.0f) {
        specified = (WN_WIDTH_CALC(n) ? n->width : 0.0f) +
                    available * n->width_pct * 0.01f + WN_DECL_W(n);
    }
    if (specified >= 0.0f && specified < content) {
        content = specified;
    }
    return content > 0.0f ? content : 0.0f;
}

/* CSS Flexbox 9.7: resolve the flexible lengths of one line in place. limit is
 * the container's inner main size (-1 when indefinite). basis is the
 * percentage basis of a main-axis min/max constraint. */
static void resolve_line(wn_core *c, const int *items, float *item_w,
                         float *item_h, int row, int start, int take,
                         float limit, float gap, float basis, float *base,
                         float *target, float *minv, float *maxv, float *raw,
                         char *frozen)
{
    float gap_total = gap * (float)(take - 1);
    float sum_outer = 0.0f;
    float initial_free;
    int grow_mode;
    int j;
    int guard = 0;

    for (j = 0; j < take; ++j) {
        int id = items[start + j];
        const UiNode *n = &c->nodes[id];
        float decl = row ? WN_DECL_W(n) : WN_DECL_H(n);
        float min_prop = row ? wn_layout_min_width(c, id, basis)
                             : wn_layout_min_height(c, id, basis);
        float max_prop = row ? wn_layout_max_width(c, id, basis)
                             : wn_layout_max_height(c, id, basis);
        float min_sz;
        float max_sz;
        float b = row ? item_w[start + j] : item_h[start + j];
        if (min_prop >= 0.0f) {
            min_sz = min_prop + decl;
        } else {
            min_sz = automatic_min_main(c, id, row, basis);
        }
        max_sz = max_prop >= 0.0f ? max_prop + decl : 1.0e30f;
        if (min_sz > max_sz) {
            max_sz = min_sz;
        }
        base[j] = b;
        target[j] = b;
        minv[j] = min_sz;
        maxv[j] = max_sz;
        frozen[j] = 0;
        sum_outer += b + main_margin_sum(n, row);
    }
    if (limit < 0.0f) {
        return;
    }
    grow_mode = (sum_outer + gap_total) < limit;

    /* Freeze the inflexible items at their hypothetical main size. */
    for (j = 0; j < take; ++j) {
        int id = items[start + j];
        float factor = grow_mode ? WN_FLEX_GROW(&c->nodes[id])
                                 : WN_FLEX_SHRINK(&c->nodes[id]);
        if (factor <= 0.0f) {
            target[j] = base[j] < minv[j] ? minv[j]
                      : (base[j] > maxv[j] ? maxv[j] : base[j]);
            frozen[j] = 1;
        } else if (grow_mode && base[j] > maxv[j]) {
            target[j] = maxv[j];
            frozen[j] = 1;
        } else if (!grow_mode && base[j] < minv[j]) {
            target[j] = minv[j];
            frozen[j] = 1;
        }
    }

    initial_free = limit - gap_total;
    for (j = 0; j < take; ++j) {
        const UiNode *n = &c->nodes[items[start + j]];
        initial_free -= (frozen[j] ? target[j] : base[j]) +
                        main_margin_sum(n, row);
    }

    for (;;) {
        float remaining = limit - gap_total;
        float sum_factors = 0.0f;
        float sum_scaled = 0.0f;
        int active = 0;
        float total_violation = 0.0f;
        for (j = 0; j < take; ++j) {
            const UiNode *n = &c->nodes[items[start + j]];
            float factor;
            remaining -= (frozen[j] ? target[j] : base[j]) +
                         main_margin_sum(n, row);
            if (frozen[j]) {
                continue;
            }
            active = 1;
            factor = grow_mode
                ? WN_FLEX_GROW(&c->nodes[items[start + j]])
                : WN_FLEX_SHRINK(&c->nodes[items[start + j]]);
            sum_factors += factor;
            sum_scaled += factor * base[j];
        }
        if (!active) {
            break;
        }
        if (sum_factors <= 0.0f) {
            for (j = 0; j < take; ++j) {
                if (!frozen[j]) {
                    target[j] = base[j] < minv[j] ? minv[j]
                              : (base[j] > maxv[j] ? maxv[j] : base[j]);
                    frozen[j] = 1;
                }
            }
            break;
        }
        /* Sum of flex factors below one: clamp the distributed free space. */
        if (sum_factors < 1.0f) {
            float scaled_free = initial_free * sum_factors;
            if (fabsf(scaled_free) < fabsf(remaining)) {
                remaining = scaled_free;
            }
        }
        if (!grow_mode && sum_scaled <= 0.0f) {
            for (j = 0; j < take; ++j) {
                if (!frozen[j]) {
                    target[j] = base[j] < minv[j] ? minv[j]
                              : (base[j] > maxv[j] ? maxv[j] : base[j]);
                    frozen[j] = 1;
                }
            }
            break;
        }
        for (j = 0; j < take; ++j) {
            float t;
            if (frozen[j]) {
                continue;
            }
            if (grow_mode) {
                t = base[j] + remaining *
                              WN_FLEX_GROW(&c->nodes[items[start + j]]) /
                              sum_factors;
            } else {
                t = base[j] - fabsf(remaining) *
                              (WN_FLEX_SHRINK(&c->nodes[items[start + j]]) *
                               base[j]) / sum_scaled;
            }
            raw[j] = t;
            target[j] = t < minv[j] ? minv[j] : (t > maxv[j] ? maxv[j] : t);
            total_violation += target[j] - raw[j];
        }
        if (fabsf(total_violation) < 0.0001f) {
            for (j = 0; j < take; ++j) {
                frozen[j] = 1;
            }
            break;
        }
        for (j = 0; j < take; ++j) {
            if (frozen[j]) {
                continue;
            }
            if ((total_violation > 0.0f && target[j] > raw[j]) ||
                (total_violation < 0.0f && target[j] < raw[j])) {
                frozen[j] = 1;
            }
        }
        if (++guard > take + 2) {
            for (j = 0; j < take; ++j) {
                frozen[j] = 1;
            }
            break;
        }
    }

    for (j = 0; j < take; ++j) {
        if (row) {
            item_w[start + j] = target[j];
        } else {
            item_h[start + j] = target[j];
        }
    }
}

/* Record one flex line: outer main size plus gaps, and the largest outer cross
 * size (border box + cross margins), clamped by the item's cross min/max. */
static void close_line(wn_core *c, const int *items, const float *item_w,
                       const float *item_h, int row, int start, int take,
                       float gap, float cross_basis, int *line_start,
                       int *line_count, float *line_main, float *line_cross,
                       int line)
{
    float main_used = 0.0f;
    float cross = 0.0f;
    int j;
    for (j = 0; j < take; ++j) {
        int id = items[start + j];
        const UiNode *n = &c->nodes[id];
        float mv = row ? item_w[start + j] : item_h[start + j];
        float cv = row ? item_h[start + j] : item_w[start + j];
        cv = row ? wn_layout_clamp_height(c, id, cv, cross_basis)
                 : wn_layout_clamp_width(c, id, cv, cross_basis);
        main_used += mv + main_margin_sum(n, row);
        cv += cross_margin_sum(n, row);
        if (cv > cross) {
            cross = cv;
        }
    }
    line_start[line] = start;
    line_count[line] = take;
    line_main[line] = main_used + gap * (float)(take - 1);
    line_cross[line] = cross;
}

/* CSS 9.3: real line breaking. A line always takes at least one item, so a
 * lone oversized item overflows instead of being shrunk to fit. */
static int build_lines(wn_core *c, const int *items, const float *item_w,
                       const float *item_h, int count, int row, int wrap,
                       float limit, float gap, float cross_basis,
                       int *line_start, int *line_count, float *line_main,
                       float *line_cross)
{
    if (wrap && limit >= 0.0f) {
        int lines = 0;
        int start = 0;
        float used = 0.0f;
        int k;
        for (k = 0; k < count; ++k) {
            const UiNode *n = &c->nodes[items[k]];
            float outer = (row ? item_w[k] : item_h[k]) +
                          main_margin_sum(n, row);
            float add = outer + (k > start ? gap : 0.0f);
            if (k > start && used + add > limit + 0.01f) {
                close_line(c, items, item_w, item_h, row, start, k - start,
                           gap, cross_basis, line_start, line_count,
                           line_main, line_cross, lines);
                ++lines;
                start = k;
                used = outer;
            } else {
                used += add;
            }
        }
        close_line(c, items, item_w, item_h, row, start, count - start,
                   gap, cross_basis, line_start, line_count, line_main,
                   line_cross, lines);
        return lines + 1;
    }
    close_line(c, items, item_w, item_h, row, 0, count, gap, cross_basis,
               line_start, line_count, line_main, line_cross, 0);
    return 1;
}

/* CSS 9.4: the single line takes the container's inner cross size; multiple
 * lines share the leftover cross space equally (align-content: stretch). */
static void size_lines(int lines, int row, float content_w, float content_h,
                       float gap, float *line_cross)
{
    float limit;
    float total;
    float free;
    int l;
    if (lines == 1) {
        if (row && content_h >= 0.0f) {
            line_cross[0] = content_h;
        } else if (!row && content_w >= 0.0f) {
            line_cross[0] = content_w;
        }
        return;
    }
    limit = row ? content_h : content_w;
    if (limit < 0.0f) {
        return;
    }
    total = gap * (float)(lines - 1);
    for (l = 0; l < lines; ++l) {
        total += line_cross[l];
    }
    free = limit - total;
    if (free > 0.0f) {
        free /= (float)lines;
        for (l = 0; l < lines; ++l) {
            line_cross[l] += free;
        }
    }
}

static float layout_flex_children(wn_core *c, int parent, float content_x,
                                  float content_y, float content_w,
                                  float content_h)
{
    const UiNode *p = &c->nodes[parent];
    int *items;
    int *line_start;
    int *line_count;
    float *item_w;
    float *item_h;
    float *line_main;
    float *line_cross;
    float *base;
    float *target;
    float *minv;
    float *maxv;
    float *raw;
    char *frozen;
    void *block;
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
    {
        block = malloc((size_t)count *
                       (3u * sizeof(int) + 9u * sizeof(float) + 1u));
        if (block == NULL) {
            return 0.0f;
        }
        items = (int *)block;
        line_start = items + count;
        line_count = line_start + count;
        item_w = (float *)(line_count + count);
        item_h = item_w + count;
        line_main = item_h + count;
        line_cross = line_main + count;
        base = line_cross + count;
        target = base + count;
        minv = target + count;
        maxv = minv + count;
        raw = maxv + count;
        frozen = (char *)(raw + count);
    }

    count = 0;
    for (child = c->first_child[parent]; child >= 0; child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible[child] ||
            WN_IS_OUT_OF_FLOW(&c->nodes[child])) {
            continue;
        }
        items[count] = child;
        ++count;
    }

    {
        const int row = (p->direction == 0);
        const int wrap = (p->wrap != 0);
        const float gap_main = row ? p->column_gap : p->row_gap;
        const float gap_cross = row ? p->row_gap : p->column_gap;
        float gap = gap_main;
        float cross_gap = gap_cross;
        float main_limit = row ? content_w : content_h;
        float basis = row ? content_w : content_h;
        float cross_basis = row ? content_h : content_w;
        int lines;
        int k;
        int l;
        if (p->row_gap == 0.0f && p->column_gap == 0.0f) {
            /* Legacy documents and tests store only the shorthand. */
            gap = p->gap > 0.0f ? p->gap : 0.0f;
            cross_gap = gap;
        }
        gap = gap > 0.0f ? gap : 0.0f;
        cross_gap = cross_gap > 0.0f ? cross_gap : 0.0f;

        /* 1. Measure every item at (0,0) without min/max clamping: the flex
         * base size is the content size (CSS 9.2). */
        c->layout_no_bounds = 1;
        for (k = 0; k < count; ++k) {
            int id = items[k];
            const UiNode *n = &c->nodes[id];
            float forced_w = -1.0f;
            float basis_size = WN_FLEX_BASIS(n);
            if (basis_size >= 0.0f) {
                if (row) {
                    forced_w = basis_size + WN_DECL_W(n);
                } else {
                    float saved = c->nodes[id].height;
                    c->nodes[id].height = basis_size - WN_DECL_H(n);
                    if (n->width < 0.0f && n->width_pct == 0.0f &&
                        p->align != ALIGN_STRETCH) {
                        float margins = n->margin[1] + n->margin[3];
                        float limit = fmaxf(content_w - margins, 0.0f);
                        forced_w = fminf(limit, wn_intrinsic_width(c, id, content_w));
                    }
                    layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0,
                                forced_w, -1.0f);
                    c->nodes[id].height = saved;
                    item_w[k] = c->rects[id].w;
                    item_h[k] = c->rects[id].h;
                    continue;
                }
            } else if (n->width < 0.0f && n->width_pct == 0.0f) {
                /* Auto main size: max-content on a row. On a column the width
                 * is the cross axis, so a non-stretch item keeps the
                 * fit-content clamp (max-content bounded by the line). */
                if (row) {
                    forced_w = wn_intrinsic_width(c, id, content_w);
                } else if (p->align != ALIGN_STRETCH) {
                    float margins = n->margin[1] + n->margin[3];
                    float limit = fmaxf(content_w - margins, 0.0f);
                    forced_w = fminf(limit, wn_intrinsic_width(c, id, content_w));
                }
            }
            layout_node(c, id, 0.0f, 0.0f, content_w, content_h, 0,
                        forced_w, -1.0f);
            item_w[k] = c->rects[id].w;
            item_h[k] = c->rects[id].h;
        }
        c->layout_no_bounds = 0;

        /* 2. Break the items into lines (9.3). */
        lines = build_lines(c, items, item_w, item_h, count, row, wrap,
                            main_limit, gap, cross_basis, line_start,
                            line_count, line_main, line_cross);

        /* 3. Cross size per line (9.4) and the multi-line stretch. */
        size_lines(lines, row, content_w, content_h, cross_gap, line_cross);

        /* 4. Resolve flexible lengths per line (9.7). */
        for (l = 0; l < lines; ++l) {
            int start = line_start[l];
            int take = line_count[l];
            float used = 0.0f;
            resolve_line(c, items, item_w, item_h, row, start, take,
                         main_limit, gap, basis, base, target, minv, maxv,
                         raw, frozen);
            for (k = 0; k < take; ++k) {
                const UiNode *n = &c->nodes[items[start + k]];
                used += (row ? item_w[start + k] : item_h[start + k]) +
                        main_margin_sum(n, row);
            }
            line_main[l] = used + gap * (float)(take - 1);
        }

        /* 5. Place the lines and the items, then translate each subtree. */
        {
            float cross_origin = 0.0f;
            float return_main = 0.0f;
            for (l = 0; l < lines; ++l) {
                int start = line_start[l];
                int take = line_count[l];
                float limit = row ? content_w
                                  : (content_h >= 0.0f ? content_h : line_main[l]);
                float free = limit - line_main[l];
                int auto_sides = 0;
                float auto_unit = 0.0f;
                float start_off;
                float spacing;
                float cursor;
                int j;
                for (j = 0; j < take; ++j) {
                    const UiNode *on = &c->nodes[items[start + j]];
                    auto_sides += WN_MARGIN_AUTO(on, main_start_side(row)) +
                                  WN_MARGIN_AUTO(on, main_end_side(row));
                }
                if (free > 0.0f && auto_sides > 0) {
                    auto_unit = free / (float)auto_sides;
                    free = 0.0f;
                }
                justify_offsets(p->justify, free, take, gap, &start_off,
                                &spacing);
                cursor = start_off;
                for (j = 0; j < take; ++j) {
                    int id = items[start + j];
                    const UiNode *n = &c->nodes[id];
                    float m_start = WN_MARGIN_AUTO(n, main_start_side(row))
                                        ? auto_unit
                                        : margin_len(n, main_start_side(row));
                    float m_end = WN_MARGIN_AUTO(n, main_end_side(row))
                                      ? auto_unit
                                      : margin_len(n, main_end_side(row));
                    float target_x;
                    float target_y;
                    if (row) {
                        float m_cs = margin_len(n, 0);
                        float m_ce = margin_len(n, 2);
                        float w = item_w[start + j];
                        float h;
                        int auto_cross = n->height < 0.0f && n->height_pct == 0.0f;
                        if (p->align == ALIGN_STRETCH && auto_cross) {
                            h = line_cross[l] - m_cs - m_ce;
                            if (h < 0.0f) {
                                h = 0.0f;
                            }
                            h = wn_layout_clamp_height(c, id, h, content_h);
                            layout_node(c, id, 0.0f, 0.0f, content_w,
                                        content_h, 0, w, h);
                        } else {
                            layout_node(c, id, 0.0f, 0.0f, content_w,
                                        content_h, 0, w, -1.0f);
                        }
                        h = c->rects[id].h;
                        /* layout_node applied a relative inset at (0,0); keep
                         * it on top of the flex position (CSS 9.6/relative). */
                        target_x = content_x + cursor + m_start +
                                   (c->rects[id].x - n->margin[3]);
                        target_y = content_y + cross_origin +
                                   cross_offset(p->align, n, row,
                                                line_cross[l], h, m_cs, m_ce, 1) +
                                   (c->rects[id].y - n->margin[0]);
                        translate_subtree(c, id,
                                          target_x - c->rects[id].x,
                                          target_y - c->rects[id].y);
                        cursor += m_start + w + m_end + spacing;
                    } else {
                        float m_cs = margin_len(n, 3);
                        float m_ce = margin_len(n, 1);
                        float h = item_h[start + j];
                        float w;
                        int auto_cross = n->width < 0.0f && n->width_pct == 0.0f;
                        /* Blob v10: an auto column main size with a ratio is
                         * resolved from the used width (CSS Flexbox 9.2). The
                         * measured base only matters when flexing changed it;
                         * otherwise let layout_node transfer the ratio so a
                         * cross min-width reaches the height too. */
                        int ratio_main = n->aspect_declared &&
                                         n->aspect_ratio > 0.0f &&
                                         n->height < 0.0f && n->height_pct <= 0.0f;
                        float forced_main =
                            ratio_main && fabsf(h - base[j]) < 0.0001f
                                ? -1.0f
                                : h;
                        if (p->align == ALIGN_STRETCH && auto_cross) {
                            w = line_cross[l] - m_cs - m_ce;
                            if (w < 0.0f) {
                                w = 0.0f;
                            }
                            w = wn_layout_clamp_width(c, id, w, content_w);
                            layout_node(c, id, 0.0f, 0.0f, content_w,
                                        content_h, 0, w, forced_main);
                        } else {
                            /* Keep the used cross size: an auto width here is
                             * the measured fit-content, not the block fill
                             * rule. */
                            layout_node(c, id, 0.0f, 0.0f, content_w,
                                        content_h, 0, item_w[start + j],
                                        forced_main);
                        }
                        if (ratio_main) {
                            h = c->rects[id].h;
                        }
                        w = c->rects[id].w;
                        target_x = content_x + cross_origin +
                                   cross_offset(p->align, n, row,
                                                line_cross[l], w, m_cs, m_ce, 1) +
                                   (c->rects[id].x - n->margin[3]);
                        target_y = content_y + cursor + m_start +
                                   (c->rects[id].y - n->margin[0]);
                        translate_subtree(c, id,
                                          target_x - c->rects[id].x,
                                          target_y - c->rects[id].y);
                        cursor += m_start + h + m_end + spacing;
                    }
                }
                cross_origin += line_cross[l] + cross_gap;
                if (row) {
                    return_main += line_cross[l];
                    if (l + 1 < lines) {
                        return_main += cross_gap;
                    }
                } else if (line_main[l] > return_main) {
                    return_main = line_main[l];
                }
            }
            free(block);
            return return_main;
        }
    }
}

float wn_layout_flex_children(wn_core *c, int node, float content_x, float content_y,
                              float content_w, float content_h)
{
    return content_y + layout_flex_children(c, node, content_x, content_y, content_w, content_h);
}
