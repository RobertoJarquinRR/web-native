/*
 * absolute.c - relative offsets, absolute/fixed placement and sticky shifts.
 *
 * Relative offsets run inside layout_node; the absolute, fixed and sticky
 * passes run after normal flow has settled every containing block. The
 * WnContainingBlock contract lives in core/layout_internal.h.
 */
#include <math.h>

#include "core/kind_ops.h"
#include "core/layout_internal.h"

/* Resolves one declared inset side against a basis (px stays px, a
 * percentage is applied to the containing block). Only called when the side is
 * marked as set in `inset_mask`. */
static float inset_value(const UiNode *n, int side, float basis)
{
    if (!WN_INSET_SET(n, side)) {
        return 0.0f;
    }
    if (WN_INSET_PCT(n, side)) {
        return basis * n->inset[side] * 0.01f;
    }
    return n->inset[side];
}

/* `position: relative`: the node was laid out in normal flow; shift it and its
 * subtree afterwards. Left/top win over right/bottom when both are present.
 * The flow cursor is untouched, so siblings stay where they were. */
void apply_relative_offset(wn_core *c, int node, float available_w,
                          float parent_content_h)
{
    const UiNode *n = &c->nodes[node];
    float dx = 0.0f;
    float dy = 0.0f;
    float height_basis;
    if (n->position != R2_POSITION_RELATIVE) {
        return;
    }
    if (WN_INSET_SET(n, 3)) {
        dx = inset_value(n, 3, available_w);
    } else if (WN_INSET_SET(n, 1)) {
        dx = -inset_value(n, 1, available_w);
    }
    /* A percentage top/bottom needs a definite containing block height; with
     * an auto-height flow containing block the offset resolves to 0. */
    height_basis = parent_content_h >= 0.0f ? parent_content_h : 0.0f;
    if (WN_INSET_SET(n, 0)) {
        dy = inset_value(n, 0, height_basis);
    } else if (WN_INSET_SET(n, 2)) {
        dy = -inset_value(n, 2, height_basis);
    }
    if (dx != 0.0f || dy != 0.0f) {
        translate_subtree(c, node, dx, dy);
    }
}
/* ------------------------------------------------- absolute positioning */
WnContainingBlock containing_block_from_node(wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    const wn_rect *r = &c->rects[node];
    WnContainingBlock cb;
    cb.node = node;
    cb.padding = *r;
    cb.content_x = r->x + n->padding[3];
    cb.content_y = r->y + n->padding[0];
    return cb;
}

/* The initial containing block is the viewport, even when the root node is
 * smaller than it. `node == -1` makes absolute_scroll_offset apply every
 * ancestor scroller (there is no containing-block node to stop at). */
WnContainingBlock containing_block_viewport(float width, float height)
{
    WnContainingBlock cb;
    cb.node = -1;
    cb.padding.x = 0.0f;
    cb.padding.y = 0.0f;
    cb.padding.w = width;
    cb.padding.h = height;
    cb.content_x = 0.0f;
    cb.content_y = 0.0f;
    return cb;
}

/* Absolute width auto is shrink-to-fit in this lane: intrinsic max-content,
 * clamped to the containing block width. */
static float absolute_auto_width(wn_core *c, int node, float cb_w)
{
    /* Shrink-to-fit = max(min-content, min(max-content, available)), then the
     * v9 min/max clamp: a min-width larger than the containing block still
     * wins, as in CSS. */
    float width = wn_intrinsic_width(c, node, cb_w);
    if (!(width > 0.0f)) {
        width = 0.0f;
    }
    width = fminf(width, cb_w);
    return wn_layout_clamp_width(c, node, width, cb_w);
}

/* Scroll offsets accumulated from the absolute node's parent up to (and
 * including) its containing block node. Scrollers above the containing block
 * already moved the containing block rect and must not be applied twice.
 * `cb_node` is -1 for the viewport fallback, where every ancestor scroller
 * applies. */
static void absolute_scroll_offset(const wn_core *c, int node, int cb_node,
                                   float *dx, float *dy)
{
    int walk;
    *dx = 0.0f;
    *dy = 0.0f;
    for (walk = c->parent[node]; walk >= 0; walk = c->parent[walk]) {
        if (c->nodes[walk].overflow == R2_OVERFLOW_SCROLL) {
            *dx -= c->scroll_x[walk];
            *dy -= c->scroll_y[walk];
        }
        if (walk == cb_node) {
            break;
        }
    }
}

/* Scroll translation already baked into `node`'s rect by the scrollers
 * above it, up to and including the containing block. A static position read
 * from that rect carries it, so it must be undone before
 * absolute_scroll_offset applies the same translation again. */
static void absolute_baked_scroll(const wn_core *c, int node, int cb_node,
                                  float *dx, float *dy)
{
    int walk;
    *dx = 0.0f;
    *dy = 0.0f;
    if (node == cb_node) {
        return;
    }
    for (walk = c->parent[node]; walk >= 0; walk = c->parent[walk]) {
        if (c->nodes[walk].overflow == R2_OVERFLOW_SCROLL) {
            *dx -= c->scroll_x[walk];
            *dy -= c->scroll_y[walk];
        }
        if (walk == cb_node) {
            break;
        }
    }
}

/* CSS Flexbox 4.1: the static position of an absolutely positioned child of a
 * flex container is the position it would have as the sole flex item, so the
 * parent's justify-content and align-items decide it. Every other parent keeps
 * the historical content-origin rule. The used border-box size is already in
 * the node's rect when this runs. */
static int absolute_static_position(wn_core *c, int node,
                                    float *out_x, float *out_y)
{
    int parent = c->parent[node];
    const UiNode *p;
    const wn_rect *r;
    float pad_l;
    float pad_t;
    if (parent < 0 || c->nodes[parent].kind != R2_NODE_FLEX) {
        return 0;
    }
    p = &c->nodes[parent];
    r = &c->rects[parent];
    pad_l = p->padding[3];
    pad_t = p->padding[0];
    wn_layout_flex_static_position(
        c, parent, node, r->x + pad_l, r->y + pad_t,
        fmaxf(r->w - pad_l - p->padding[1], 0.0f),
        fmaxf(r->h - pad_t - p->padding[2], 0.0f),
        c->rects[node].w, c->rects[node].h, out_x, out_y);
    return 1;
}

static void layout_absolute_node(wn_core *c, int node, const WnContainingBlock *cb,
                                 int apply_scroll)
{
    const UiNode *n = &c->nodes[node];
    const float cb_w = cb->padding.w;
    const float cb_h = cb->padding.h;
    const int has_left = WN_INSET_SET(n, 3);
    const int has_right = WN_INSET_SET(n, 1);
    const int has_top = WN_INSET_SET(n, 0);
    const int has_bottom = WN_INSET_SET(n, 2);
    const float left = inset_value(n, 3, cb_w);
    const float right = inset_value(n, 1, cb_w);
    const float top = inset_value(n, 0, cb_h);
    const float bottom = inset_value(n, 2, cb_h);
    const int width_auto = n->width < 0.0f && n->width_pct == 0.0f;
    const int height_auto = n->height < 0.0f && n->height_pct == 0.0f;
    /* Blob v10: `aspect-ratio` participates in the absolute sizing equations.
     * A definite width decides an auto height; an auto width with no
     * left+right stretch transfers from a definite height (a declared
     * percentage or the top+bottom equation). With both axes definite the
     * ratio is ignored, as in CSS. */
    const float ratio = n->aspect_declared ? n->aspect_ratio : 0.0f;
    const int width_stretch = width_auto && has_left && has_right;
    const int width_definite = !width_auto || width_stretch;
    float w_outer;
    float forced_h = -1.0f;
    float height_bbox = -1.0f;
    float bx;
    float by;
    float scroll_dx = 0.0f;
    float scroll_dy = 0.0f;
    int position_by_bottom = 0;

    if (!height_auto) {
        height_bbox = n->height >= 0.0f && !WN_HEIGHT_CALC(n)
                          ? n->height + WN_DECL_H(n)
                          : cb_h * n->height_pct * 0.01f +
                                (WN_HEIGHT_CALC(n) ? n->height : 0.0f) + WN_DECL_H(n);
    } else if (has_top && has_bottom &&
               !(ratio > 0.0f && width_definite)) {
        /* Top+bottom stretch resolves an auto height, unless a declared ratio
         * makes the height follow the definite width (the over-constrained
         * bottom is then ignored, as CSS does). */
        forced_h = fmaxf(cb_h - top - bottom - n->margin[0] - n->margin[2], 0.0f);
        height_bbox = forced_h;
    }

    if (width_stretch) {
        w_outer = fmaxf(cb_w - left - right - n->margin[1] - n->margin[3], 0.0f);
    } else if (width_auto && ratio > 0.0f && height_bbox >= 0.0f) {
        w_outer = height_bbox * ratio;
    } else if (width_auto) {
        w_outer = absolute_auto_width(c, node, cb_w);
        if (ratio > 0.0f && w_outer <= 0.0f) {
            /* Both axes auto with no content width: a min-height floor
             * transfers to the width (CSS Sizing 4, transferred size). */
            float min_h = wn_layout_min_height(c, node, cb_h);
            if (min_h >= 0.0f) {
                w_outer = (min_h + WN_DECL_H(n)) * ratio;
            }
        }
    } else if (n->width >= 0.0f && !WN_WIDTH_CALC(n)) {
        w_outer = n->width + WN_DECL_W(n);
    } else {
        w_outer = (WN_WIDTH_CALC(n) ? n->width : 0.0f) +
                  cb_w * n->width_pct * 0.01f + WN_DECL_W(n);
    }
    /* Blob v9: the used border-box width is clamped before a right/bottom
     * anchor derives its x, so max-width/min-width place the box correctly. */
    w_outer = wn_layout_clamp_width(c, node, w_outer, cb_w);

    /* Insets place the margin edge; margins move the border box inside it. */
    if (has_left) {
        bx = cb->padding.x + left + n->margin[3];
    } else if (has_right) {
        bx = cb->padding.x + cb_w - right - n->margin[1] - w_outer;
    } else {
        bx = cb->content_x + n->margin[3];
    }

    if (has_top) {
        by = cb->padding.y + top + n->margin[0];
    } else {
        /* Auto top: content origin when both are auto; a bottom-only box needs
         * its final height before it can be placed, so it is translated after
         * layout. */
        by = cb->content_y + n->margin[0];
        position_by_bottom = !has_top && has_bottom;
    }

    if (apply_scroll) {
        absolute_scroll_offset(c, node, cb->node, &scroll_dx, &scroll_dy);
    }

    layout_node(c, node, bx - n->margin[3], by - n->margin[0], cb_w, cb_h, 0,
                w_outer, forced_h);

    if (position_by_bottom) {
        float target_y = cb->padding.y + cb_h - bottom - n->margin[2] -
                         c->rects[node].h;
        translate_subtree(c, node, 0.0f, target_y - c->rects[node].y);
    }
    /* No inset on an axis: an out-of-flow child of a flex container takes its
     * static position there; other parents keep the content origin. The size
     * is final now, so both axes can be resolved together. */
    if (WN_IS_ABSOLUTE(n) &&
        ((!has_left && !has_right) || (!has_top && !has_bottom))) {
        float sx = 0.0f;
        float sy = 0.0f;
        if (absolute_static_position(c, node, &sx, &sy)) {
            int parent = c->parent[node];
            float baked_dx = 0.0f;
            float baked_dy = 0.0f;
            float tx;
            float ty;
            absolute_baked_scroll(c, parent, cb->node, &baked_dx, &baked_dy);
            tx = (!has_left && !has_right)
                     ? sx + n->margin[3] - baked_dx - c->rects[node].x
                     : 0.0f;
            ty = (!has_top && !has_bottom)
                     ? sy + n->margin[0] - baked_dy - c->rects[node].y
                     : 0.0f;
            if (tx != 0.0f || ty != 0.0f) {
                translate_subtree(c, node, tx, ty);
            }
        }
    }
    if (scroll_dx != 0.0f || scroll_dy != 0.0f) {
        translate_subtree(c, node, scroll_dx, scroll_dy);
    }
}

/* Recursive second pass: lay out absolute nodes in tree order once normal flow
 * (and relative offsets) has settled every containing block. Nested absolute
 * children use the absolute node itself as their containing block. Fixed
 * subtrees are a boundary: the fixed pass owns them, so an absolute inside a
 * fixed node is laid out once that fixed node has its viewport rect. */
void layout_absolute_children(wn_core *c, int node,
                             const WnContainingBlock *inherited)
{
    WnContainingBlock cb = *inherited;
    int child;

    if (WN_IS_POSITIONED(&c->nodes[node])) {
        cb = containing_block_from_node(c, node);
    }
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible[child]) {
            continue;
        }
        if (WN_IS_FIXED(&c->nodes[child])) {
            continue;
        }
        if (WN_IS_ABSOLUTE(&c->nodes[child])) {
            layout_absolute_node(c, child, &cb, 1);
        }
        layout_absolute_children(c, child, &cb);
    }
}

/* ----------------------------------------------------- fixed positioning */

/* A fixed node leaves normal flow, always resolves its insets against the
 * viewport and ignores every ancestor scroll offset. It is laid out after the
 * absolute pass so a scrolled document has already settled; an absolute
 * descendant inside it uses the fixed node as its containing block. */
void layout_fixed_children(wn_core *c, int node, float viewport_w,
                          float viewport_h)
{
    int child;
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible[child]) {
            continue;
        }
        if (WN_IS_FIXED(&c->nodes[child])) {
            WnContainingBlock cb = containing_block_viewport(viewport_w, viewport_h);
            WnContainingBlock fixed_cb;
            layout_absolute_node(c, child, &cb, 0);
            fixed_cb = containing_block_from_node(c, child);
            layout_absolute_children(c, child, &fixed_cb);
        }
        layout_fixed_children(c, child, viewport_w, viewport_h);
    }
}

/* ------------------------------------------------------ sticky positioning */

/* Content box of a node: its padding box (layout ignores borders, so this is
 * the rect the engine uses for both). */
static wn_rect content_box(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    const wn_rect *r = &c->rects[node];
    wn_rect out;
    out.x = r->x + n->padding[3];
    out.y = r->y + n->padding[0];
    out.w = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
    out.h = fmaxf(r->h - n->padding[0] - n->padding[2], 0.0f);
    return out;
}

static int nearest_scroll_ancestor(const wn_core *c, int node)
{
    int walk;
    for (walk = c->parent[node]; walk >= 0; walk = c->parent[walk]) {
        if (c->nodes[walk].overflow == R2_OVERFLOW_SCROLL) {
            return walk;
        }
    }
    return -1;
}

/* A sticky shift moves the node and its normal-flow subtree. Fixed descendants
 * ignore ancestor offsets in CSS, and the fixed pass already gave them their
 * viewport rect, so they (and their subtrees) stay put. */
static void translate_subtree_flow(wn_core *c, int node, float dx, float dy)
{
    int child;
    if (!c->alive[node] || !c->visible_eff[node] || WN_IS_FIXED(&c->nodes[node])) {
        return;
    }
    c->rects[node].x += dx;
    c->rects[node].y += dy;
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        translate_subtree_flow(c, child, dx, dy);
    }
}

/* Simplified vertical sticky:
 *   - `top` pins the sticky box to the scrollport top + inset when normal flow
 *     has scrolled it above that threshold; `bottom` pins it to the scrollport
 *     bottom - inset when it would fall below. `top` wins when both are set.
 *   - The shift is clamped so the box never leaves its containing block (the
 *     parent's content box), which is how a sticky item scrolls away with its
 *     parent at the end.
 *   - Horizontal left/right follow the same rule. Horizontal page scroll is
 *     reserved (scroll_max_x is always 0), so the x half is inert today.
 *   - No scroll container above means no shift (the root does not scroll). */
static void apply_sticky_node(wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    int scroller = nearest_scroll_ancestor(c, node);
    int parent = c->parent[node];
    wn_rect scrollport;
    wn_rect cb;
    const wn_rect *r = &c->rects[node];
    float dx = 0.0f;
    float dy = 0.0f;

    if (scroller < 0 || parent < 0) {
        return;
    }
    scrollport = content_box(c, scroller);
    cb = content_box(c, parent);

    if (WN_INSET_SET(n, 0)) {
        float threshold = scrollport.y + inset_value(n, 0, scrollport.h);
        if (r->y < threshold) {
            dy = threshold - r->y;
        }
    } else if (WN_INSET_SET(n, 2)) {
        float threshold = scrollport.y + scrollport.h -
                          inset_value(n, 2, scrollport.h);
        if (r->y + r->h > threshold) {
            dy = threshold - (r->y + r->h);
        }
    }
    if (WN_INSET_SET(n, 3)) {
        float threshold = scrollport.x + inset_value(n, 3, scrollport.w);
        if (r->x < threshold) {
            dx = threshold - r->x;
        }
    } else if (WN_INSET_SET(n, 1)) {
        float threshold = scrollport.x + scrollport.w -
                          inset_value(n, 1, scrollport.w);
        if (r->x + r->w > threshold) {
            dx = threshold - (r->x + r->w);
        }
    }

    if (dy != 0.0f) {
        float min_dy = cb.y - r->y;
        float max_dy = cb.y + cb.h - r->h - r->y;
        if (min_dy <= max_dy) {
            if (dy < min_dy) {
                dy = min_dy;
            } else if (dy > max_dy) {
                dy = max_dy;
            }
        } else {
            dy = 0.0f;
        }
    }
    if (dx != 0.0f) {
        float min_dx = cb.x - r->x;
        float max_dx = cb.x + cb.w - r->w - r->x;
        if (min_dx <= max_dx) {
            if (dx < min_dx) {
                dx = min_dx;
            } else if (dx > max_dx) {
                dx = max_dx;
            }
        } else {
            dx = 0.0f;
        }
    }
    if (dx != 0.0f || dy != 0.0f) {
        translate_subtree_flow(c, node, dx, dy);
    }
}

/* Pre-order so an outer sticky shifts an inner sticky before the inner one is
 * resolved against the same scrollport. */
void apply_sticky_positions(wn_core *c, int node)
{
    int child;
    if (!c->alive[node] || !c->visible_eff[node]) {
        return;
    }
    if (WN_IS_STICKY(&c->nodes[node])) {
        apply_sticky_node(c, node);
    }
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        apply_sticky_positions(c, child);
    }
}