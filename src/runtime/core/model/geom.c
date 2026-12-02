/*
 * geom.c - ABI v7 runtime geometry overrides.
 *
 * Width/height and inset overrides are baked into the mutable node copy; the
 * compiled snapshot in WnNodeBase is what WN_AUTO restores. The blob and the
 * document are never modified.
 *
 * Blob v8 adds one wrinkle: when a runtime class is active, the node fields
 * are rebuilt from base + class on every toggle, so the inline override must
 * be recorded in WnNodeClass.geom and re-applied by the recompute. With no
 * class active the historical direct-write path is kept (no snapshot, no
 * allocation).
 */
#include <math.h>

#include "model_internal.h"

#define WN_GEOM_INSET_X_BITS ((1u << 1) | (1u << 3) | (1u << 5) | (1u << 7))
#define WN_GEOM_INSET_Y_BITS ((1u << 0) | (1u << 2) | (1u << 4) | (1u << 6))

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
 * percentage flag on that axis, matching a CSS left/top declaration. */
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
    WnNodeClass *state;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    if (!isfinite(width) || !isfinite(height)) {
        return -1;
    }
    n = &core->nodes[node];
    base = &core->base[node];
    state = &core->class_state[node];
    if (width < 0.0f) {
        state->geom &= ~(uint32_t)WN_CLASS_GEOM_WIDTH;
    } else {
        state->geom |= WN_CLASS_GEOM_WIDTH;
        state->width = width;
    }
    if (height < 0.0f) {
        state->geom &= ~(uint32_t)WN_CLASS_GEOM_HEIGHT;
    } else {
        state->geom |= WN_CLASS_GEOM_HEIGHT;
        state->height = height;
    }
    if (wn_core_class_overlay_active(core, node)) {
        wn_core_class_recompute(core, node);
        return 0;
    }
    if ((state->geom & WN_CLASS_GEOM_WIDTH) != 0u) {
        n->width = state->width;
        n->width_pct = 0.0f;
        n->calc_flags &= (unsigned char)(0xFFu ^ WN_BLOB_CALC_WIDTH);
    } else {
        n->width = base->width;
        n->width_pct = base->width_pct;
        n->calc_flags = (unsigned char)
            ((n->calc_flags & (0xFFu ^ WN_BLOB_CALC_WIDTH)) |
             (base->calc_flags & WN_BLOB_CALC_WIDTH));
    }
    if ((state->geom & WN_CLASS_GEOM_HEIGHT) != 0u) {
        n->height = state->height;
        n->height_pct = 0.0f;
        n->calc_flags &= (unsigned char)(0xFFu ^ WN_BLOB_CALC_HEIGHT);
    } else {
        n->height = base->height;
        n->height_pct = base->height_pct;
        n->calc_flags = (unsigned char)
            ((n->calc_flags & (0xFFu ^ WN_BLOB_CALC_HEIGHT)) |
             (base->calc_flags & WN_BLOB_CALC_HEIGHT));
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
    WnNodeClass *state;
    int overlay;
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
    state = &core->class_state[node];
    overlay = wn_core_class_overlay_active(core, node);
    if (x == WN_AUTO) {
        state->geom &= ~(uint32_t)WN_CLASS_GEOM_INSET_X;
    } else {
        state->geom |= WN_CLASS_GEOM_INSET_X;
        state->inset[3] = x;
        state->inset[1] = 0.0f;
        state->inset_mask = (state->inset_mask & ~WN_GEOM_INSET_X_BITS) |
                            (1u << 3);
    }
    if (y == WN_AUTO) {
        state->geom &= ~(uint32_t)WN_CLASS_GEOM_INSET_Y;
    } else {
        state->geom |= WN_CLASS_GEOM_INSET_Y;
        state->inset[0] = y;
        state->inset[2] = 0.0f;
        state->inset_mask = (state->inset_mask & ~WN_GEOM_INSET_Y_BITS) |
                            (1u << 0);
    }
    if (overlay) {
        wn_core_class_recompute(core, node);
        return 0;
    }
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
