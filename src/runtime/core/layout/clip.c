/*
 * clip.c - screen-space scissor computation and rect helpers.
 *
 * clips[node] is the scissor used when painting the node itself; overflow
 * containers also clip their children to the content box. Absolute nodes take
 * their containing block's child clip and fixed nodes take the viewport clip.
 */
#include <math.h>

#include "core/layout_internal.h"

/* --------------------------------------------------------------- clipping */

wn_rect rect_intersection(wn_rect a, wn_rect b)
{
    wn_rect out;
    float x0 = a.x > b.x ? a.x : b.x;
    float y0 = a.y > b.y ? a.y : b.y;
    float x1 = (a.x + a.w) < (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    float y1 = (a.y + a.h) < (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    out.x = x0;
    out.y = y0;
    out.w = x1 > x0 ? x1 - x0 : 0.0f;
    out.h = y1 > y0 ? y1 - y0 : 0.0f;
    return out;
}

int rect_is_empty(wn_rect r)
{
    return r.w <= 0.0f || r.h <= 0.0f;
}

/* clips[node] is the scissor applied when painting the node itself; children
 * of an overflow container are additionally clipped to its content box.
 *
 * Absolute nodes use the clip of their containing block's children instead of
 * the DOM parent's clip: CSS does not clip an out-of-flow descendant by an
 * `overflow` ancestor that is not its containing block (or inside it). Fixed
 * nodes ignore every ancestor clip and use the viewport clip: CSS fixes them
 * to the viewport (the subset has no transforms that would change that). The
 * fallback root acts as a containing block too, so a static overflow ancestor
 * below the root does not clip an absolute node whose containing block is the
 * root. `cb_child_clip` is the child clip of the nearest positioned ancestor
 * (or the root), passed down through static ancestors. */
void compute_clips(wn_core *c, int node, wn_rect inherited_clip,
                  wn_rect cb_child_clip, wn_rect viewport_clip)
{
    const UiNode *n = &c->nodes[node];
    wn_rect clip = inherited_clip;
    wn_rect child_clip;
    int child;
    const int is_containing_block = c->parent[node] < 0 || WN_IS_POSITIONED(n);

    if (WN_IS_FIXED(n)) {
        clip = viewport_clip;
    } else if (WN_IS_ABSOLUTE(n)) {
        clip = cb_child_clip;
    }
    child_clip = clip;

    c->clips[node] = clip;
    if (n->overflow != R2_OVERFLOW_VISIBLE) {
        const wn_rect *r = &c->rects[node];
        wn_rect content;
        content.x = r->x + n->padding[3];
        content.y = r->y + n->padding[0];
        content.w = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
        content.h = fmaxf(r->h - n->padding[0] - n->padding[2], 0.0f);
        child_clip = rect_intersection(clip, content);
    }
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible_eff[child]) {
            continue;
        }
        compute_clips(c, child, child_clip,
                      is_containing_block ? child_clip : cb_child_clip,
                      viewport_clip);
    }
}