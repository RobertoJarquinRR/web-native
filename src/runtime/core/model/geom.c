/*
 * geom.c - ABI v7 runtime geometry overrides.
 *
 * Width/height and inset overrides are baked into the mutable node copy; the
 * compiled snapshot in WnNodeBase is what WN_AUTO restores. The blob and the
 * document are never modified.
 */
#include <math.h>

#include "model_internal.h"

/* ABI v7: restore one horizontal/vertical inset pair (left/right or top/bottom)
 * from the compiled snapshot, including the percentage bits. */
static void restore_inset_axis(UiNode *n, const WnNodeBase *base,
                               int side, int opposite)
{
    unsigned int pair = (1u << side) | (1u << opposite) |
                        (1u << (4 + side)) | (1u << (4 + opposite));
    n->inset[side] = base->inset[side];
    n->inset[opposite] = base->inset[opposite];
    n->inset_mask = (n->inset_mask & ~pair) | (base->inset_mask & pair);
}

/* ABI v7: declare one inset side in px and clear the opposite side plus any
 * percentage flag on that axis, matching a CSS `left`/`top` declaration. */
static void set_inset_axis(UiNode *n, int side, int opposite, float value)
{
    unsigned int clear = (1u << opposite) | (1u << (4 + opposite)) |
                         (1u << (4 + side));
    n->inset[side] = value;
    n->inset_mask = (n->inset_mask & ~clear) | (1u << side);
}

/* ABI v7: runtime width/height override. A negative size (including WN_AUTO)
 * restores the compiled value for that axis, including a compiled percentage.
 * Explicit sizes must be finite and non-negative. */
int wn_core_set_size(wn_core *core, int node, float width, float height)
{
    UiNode *n;
    const WnNodeBase *base;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(width) || !isfinite(height)) {
        return -1;
    }
    n = &core->nodes[node];
    base = &core->base[node];
    if (width < 0.0f) {
        n->width = base->width;
        n->width_pct = base->width_pct;
    } else {
        n->width = width;
        n->width_pct = 0.0f;
    }
    if (height < 0.0f) {
        n->height = base->height;
        n->height_pct = base->height_pct;
    } else {
        n->height = height;
        n->height_pct = 0.0f;
    }
    wn_model_mark_dirty(core);
    return 0;
}

/* ABI v7: runtime left/top override for a positioned node. WN_AUTO restores
 * the compiled left/right pair on the horizontal axis and top/bottom on the
 * vertical one; an explicit value clears the opposite side and its percentage
 * flag. A static node has no containing-block offset to override, so it is
 * rejected instead of silently mutating an in-flow box. */
int wn_core_set_position(wn_core *core, int node, float x, float y)
{
    UiNode *n;
    const WnNodeBase *base;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(x) || !isfinite(y)) {
        return -1;
    }
    n = &core->nodes[node];
    if (n->position == R2_POSITION_STATIC) {
        return 1;
    }
    base = &core->base[node];
    if (x == WN_AUTO) {
        restore_inset_axis(n, base, 3, 1);
    } else {
        set_inset_axis(n, 3, 1, x);
    }
    if (y == WN_AUTO) {
        restore_inset_axis(n, base, 0, 2);
    } else {
        set_inset_axis(n, 0, 2, y);
    }
    wn_model_mark_dirty(core);
    return 0;
}
