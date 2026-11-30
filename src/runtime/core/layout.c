/*
 * layout.c - layout entry points and the per-node size/scroll dispatch.
 *
 * Resolves the declared width/height, dispatches the children pass through the
 * capability table (core/kind_ops.c), applies vertical scroll and stamps the
 * node rect. The responsibility-specific passes live in core/layout/:
 * hierarchy, block, flex, grid, absolute, clip and layers.
 */
#include <math.h>

#include "core/kind_ops.h"
#include "core/layout_internal.h"
#include "wn_internal.h"

float layout_node(wn_core *c, int node, float origin_x, float origin_y,
                 float available_w, float parent_content_h,
                 int is_root, float forced_w, float forced_h)
{
    const UiNode *n = &c->nodes[node];
    const WnKindOps *ops;
    float w;
    if (!c->alive[node] || !c->visible[node]) {
        mark_subtree_hidden(c, node);
        return 0.0f;
    }
    c->visible_eff[node] = 1;

    /* Horizontal scroll is reserved: the layout pass does not compute
     * horizontal overflow yet, so the bound stays 0 for every node (leaves
     * included) and the x half of the scroll service is a no-op. */
    c->scroll_max_x[node] = 0.0f;

    /* The table only owns the auto cases: forced/declared/percentage widths are
     * the same rule for every kind and stay here. */
    ops = wn_kind_ops(n->kind);
    if (ops == NULL) {
        /* A corrupt kind keeps the historical block behaviour. */
        ops = wn_kind_ops(R2_NODE_BLOCK);
    }
    if (forced_w >= 0.0f) {
        w = forced_w;   /* already a border-box width (grid/flex added padding) */
    } else if (n->width >= 0.0f) {
        w = n->width + WN_DECL_W(n);
    } else if (n->width_pct > 0.0f) {
        w = available_w * n->width_pct * 0.01f + WN_DECL_W(n);
    } else if (ops->auto_width != NULL) {
        w = ops->auto_width(c, node, available_w, parent_content_h);
    } else {
        /* No kind-specific rule: fill the parent minus the margins. */
        w = fmaxf(available_w - n->margin[1] - n->margin[3], 0.0f);
    }

    const float pad_l = n->padding[3], pad_r = n->padding[1];
    const float pad_t = n->padding[0], pad_b = n->padding[2];
    float content_h = -1.0f;
    int definite_h = 0;
    if (forced_h >= 0.0f) {
        /* Absolute top+bottom stretch: the forced value is border-box. */
        content_h = fmaxf(forced_h - pad_t - pad_b, 0.0f);
        definite_h = 1;
    } else if (n->height >= 0.0f) {
        content_h = fmaxf(n->height - (WN_BOX_SIZING(n) ? pad_t + pad_b : 0.0f), 0.0f);
        definite_h = 1;
    } else if (n->height_pct > 0.0f && parent_content_h >= 0.0f) {
        content_h = fmaxf(parent_content_h * n->height_pct * 0.01f -
                              (WN_BOX_SIZING(n) ? pad_t + pad_b : 0.0f), 0.0f);
        definite_h = 1;
    }

    /* Leaves never run children: the kind entry owns their height and the
     * early return keeps the historical "no children" contract. Their scroll
     * state needs no write either: only the container path below (and
     * scroll.c, gated on the axis max) ever changes it, so a leaf's
     * scroll offsets and vertical max stay at the zero the arena is
     * initialised with. */
    /* One declared-height rule for every leaf, TEXT included: the percentage is
     * the content box, so WN_DECL_H adds the padding back for content-box and
     * is zero for border-box. IMAGE/INPUT always resolved this way; TEXT used
     * to stop at the clipped content_h. The HTML/CSS emitter never emits a
     * percentage height on TEXT today, but .wnui is public, so the loader can
     * (locked by tests/core/text_pct_height_test.c). */
    if (ops->is_leaf) {
        float h;
        if (forced_h >= 0.0f) {
            h = forced_h;
        } else if (n->height >= 0.0f) {
            h = n->height + WN_DECL_H(n);
        } else if (n->height_pct > 0.0f && parent_content_h >= 0.0f) {
            h = parent_content_h * n->height_pct * 0.01f + WN_DECL_H(n);
        } else {
            h = ops->auto_height(c, node, w, content_h);
        }
        c->rects[node].x = origin_x + n->margin[3];
        c->rects[node].y = origin_y + n->margin[0];
        if (is_root) {
            c->rects[node].x = 0.0f;
            c->rects[node].y = 0.0f;
        }
        c->rects[node].w = w;
        c->rects[node].h = h;
        apply_relative_offset(c, node, available_w, parent_content_h);
        return h + n->margin[2];
    }

    float x = origin_x + n->margin[3];
    float y = origin_y + n->margin[0];
    if (is_root) {
        x = 0.0f;
        y = 0.0f;
    }
    const float content_w = fmaxf(w - pad_l - pad_r, 0.0f);
    const float content_x = x + pad_l;
    const float content_y = y + pad_t;

    const float cursor = ops->layout_children(c, node, content_x, content_y,
                                              content_w, content_h);
    const float content_used = cursor - content_y;

    float h;
    if (forced_h >= 0.0f) {
        h = forced_h;
    } else if (n->height >= 0.0f) {
        h = n->height + WN_DECL_H(n);
    } else if (n->height_pct > 0.0f && parent_content_h >= 0.0f) {
        h = parent_content_h * n->height_pct * 0.01f + WN_DECL_H(n);
    } else {
        h = content_used + pad_t + pad_b;
    }
    c->rects[node].x = x;
    c->rects[node].y = y;
    c->rects[node].w = w;
    c->rects[node].h = h;

    /* Vertical scroll: fixed-height containers clip and translate their
     * children by -scroll_y. The offset is clamped to the real overflow. */
    if (n->overflow == R2_OVERFLOW_SCROLL && definite_h) {
        const float view_h = fmaxf(h - pad_t - pad_b, 0.0f);
        const float max_scroll = fmaxf(content_used - view_h, 0.0f);
        c->scroll_max_y[node] = max_scroll;
        if (c->scroll_y[node] < 0.0f) {
            c->scroll_y[node] = 0.0f;
        }
        if (c->scroll_y[node] > max_scroll) {
            c->scroll_y[node] = max_scroll;
        }
        if (c->scroll_y[node] > 0.0f) {
            int child;
            for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
                translate_subtree(c, child, 0.0f, -c->scroll_y[node]);
            }
        }
    } else {
        c->scroll_max_y[node] = 0.0f;
        if (c->scroll_y[node] != 0.0f) {
            c->scroll_y[node] = 0.0f;
        }
    }
    apply_relative_offset(c, node, available_w, parent_content_h);
    return h + n->margin[2];
}
void layout_page(wn_core *c, float viewport_w, float viewport_h)
{
    int root = -1;
    int i;
    wn_rect viewport;
    for (i = 0; i < c->node_count; ++i) {
        c->visible_eff[i] = 0;
        if (c->alive[i]) {
            c->rects[i].x = 0.0f;
            c->rects[i].y = 0.0f;
            c->rects[i].w = 0.0f;
            c->rects[i].h = 0.0f;
            c->clips[i] = c->rects[i];
        }
    }
    for (i = 0; i < c->node_count; ++i) {
        if (c->alive[i] && c->parent[i] < 0) {
            root = i;
            break;
        }
    }
    c->paint_item_count = 0;
    if (root >= 0) {
        int layered;
        layout_node(c, root, 0.0f, 0.0f, viewport_w, viewport_h, 1, -1.0f, -1.0f);
        viewport.x = 0.0f;
        viewport.y = 0.0f;
        viewport.w = viewport_w;
        viewport.h = viewport_h;
        if (c->visible_eff[root]) {
            /* Out-of-flow nodes: their containing blocks are final now. A
             * static root is not a containing block: the viewport is. */
            WnContainingBlock root_cb =
                WN_IS_POSITIONED(&c->nodes[root])
                    ? containing_block_from_node(c, root)
                    : containing_block_viewport(viewport_w, viewport_h);
            layout_absolute_children(c, root, &root_cb);
            /* Fixed nodes resolve against the viewport and ignore scroll, so
             * they run after every scroll translation has settled. Sticky is
             * in flow and shifts inside its nearest scroll container last. */
            layout_fixed_children(c, root, viewport_w, viewport_h);
            apply_sticky_positions(c, root);
            compute_clips(c, root, viewport, viewport, viewport);
        }
        layered = paint_layers_begin(c, viewport);
        if (layered) {
            /* Groups/z contexts/positioned: explicit CSS stacking order. Layer
             * order is explicit too, so the flat category sort is not used. */
            if (!build_paint_items_ordered(c, root, viewport)) {
                /* OOM for the context tables: keep the historical DFS list so
                 * a frame still comes out. */
                build_paint_items_dfs(c, root, 0);
            }
            build_paint_commands(c);
        } else {
            build_paint_items_dfs(c, root, 0);
            wn_core_sort_paint_items(c);
        }
    }
}

void wn_core_resize(wn_core *core, int width, int height)
{
    double t0;
    if (core == NULL) {
        return;
    }
    if (width < 0) width = 0;
    if (height < 0) height = 0;
    if (core->width == width && core->height == height) {
        return;
    }
    core->width = width;
    core->height = height;
    t0 = wn_now_ms();
    layout_page(core, (float)width, (float)height);
    core->last_layout_ms = wn_now_ms() - t0;
    core->needs_layout = 0;
}

void wn_core_relayout(wn_core *core)
{
    double t0;
    if (core == NULL) {
        return;
    }
    t0 = wn_now_ms();
    layout_page(core, (float)core->width, (float)core->height);
    core->last_layout_ms = wn_now_ms() - t0;
    core->needs_layout = 0;
}
