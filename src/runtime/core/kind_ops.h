/*
 * kind_ops.h - per-node-kind capability table for layout.
 *
 * layout.c never branches on UiNode.kind: every R2_NODE_* owns one entry here
 * with its auto-size rules, its max-content width and the algorithm that lays
 * out its children. Adding a kind means adding an entry, not another `if`.
 *
 * Internal header: no ABI, no exported symbol, no public include.
 */
#ifndef WN_KIND_OPS_H
#define WN_KIND_OPS_H

#include "wn_core_internal.h"

#if defined(__cplusplus)
extern "C" {
#endif

typedef struct WnKindOps {
    const char *name;
    int is_leaf;
    /* Border-box width used only when the node has no forced/declared width.
     * NULL means the default rule: fill the parent minus the margins (every
     * kind except TEXT and IMAGE). `available` is the parent content width the
     * node is resolved against. */
    float (*auto_width)(wn_core *c, int node, float available, float parent_content_h);
    /* Border-box height of a leaf when neither a declared px height nor a
     * percentage height applies. `width` is the resolved border-box width and
     * `content_h` the inner height already resolved by the caller (-1 when the
     * node is auto-sized); NULL for containers, which use layout_children. */
    float (*auto_height)(wn_core *c, int node, float width, float content_h);
    /* Max-content border-box width. Declared px/% widths are handled by the
     * caller before the hook runs. */
    float (*intrinsic_width)(wn_core *c, int node, float available);
    /* Lay out the children and return the y cursor after the last one (the
     * caller derives the used content height from it). NULL for leaves. */
    float (*layout_children)(wn_core *c, int node, float content_x, float content_y,
                             float content_w, float content_h);
} WnKindOps;

/* One entry per R2_NODE_*, in enum order; core/kind_ops.c defines it. */
enum { WN_KIND_COUNT = R2_NODE_VIDEO + 1 };
extern const WnKindOps wn_kind_table[WN_KIND_COUNT];

/* Entry for `kind`, or NULL outside R2_NODE_BLOCK..R2_NODE_VIDEO. Inline
 * because layout_node asks once per node and the cost is visible in the pilot.
 * Callers that need to keep the historical behaviour for a corrupt kind fall
 * back to R2_NODE_BLOCK (see layout_node). */
static inline const WnKindOps *wn_kind_ops(int kind)
{
    if (kind < R2_NODE_BLOCK || kind > R2_NODE_VIDEO) {
        return NULL;
    }
    return &wn_kind_table[kind];
}

/* Max-content width: the caller's declared px/% rule, then the kind hook.
 * Recursive so parent hooks ask their children the same question. Inline for
 * the same reason as wn_kind_ops: flex measurement asks it per item. */
static inline float wn_intrinsic_width(wn_core *c, int node, float available)
{
    const UiNode *n = &c->nodes[node];
    const WnKindOps *ops;
    if (n->width >= 0.0f && !WN_WIDTH_CALC(n)) {
        return n->width + WN_DECL_W(n);
    }
    if (n->width_pct > 0.0f) {
        return (WN_WIDTH_CALC(n) ? n->width : 0.0f) +
               available * n->width_pct * 0.01f + WN_DECL_W(n);
    }
    ops = wn_kind_ops(n->kind);
    /* A corrupt kind keeps the historical block behaviour. */
    if (ops == NULL) {
        ops = wn_kind_ops(R2_NODE_BLOCK);
    }
    {
        float width = ops->intrinsic_width(c, node, available);
        /* Blob v9: intrinsic contributions include the node's own min/max.
         * Flex base measurement suspends it (layout_no_bounds) so the base is
         * the content size and the flex algorithm clamps the hypothetical. */
        if (!c->layout_no_bounds) {
            width = wn_layout_clamp_width(c, node, width, available);
        }
        return width;
    }
}

/* Children algorithms exposed for the table. All return the y cursor after the
 * last child; the flex/grid wrappers reproduce the exact cursor arithmetic
 * layout_node used before the table existed. core/layout.c owns them. */
float wn_layout_block_children(wn_core *c, int node, float content_x, float content_y,
                               float content_w, float content_h);
float wn_layout_flex_children(wn_core *c, int node, float content_x, float content_y,
                              float content_w, float content_h);
float wn_layout_grid_children(wn_core *c, int node, float content_x, float content_y,
                              float content_w, float content_h);

#if defined(__cplusplus)
}
#endif

#endif /* WN_KIND_OPS_H */
