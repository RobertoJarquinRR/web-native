/*
 * layout_internal.h - private seam between the core layout modules.
 *
 * The split keeps one translation unit per responsibility: hierarchy.c,
 * block.c, flex.c, grid.c, absolute.c, clip.c and layers.c. core/layout.c owns
 * the per-node dispatch and the page pass. Nothing here is exported from the
 * engine and nothing lives under include/.
 */
#ifndef WN_LAYOUT_INTERNAL_H
#define WN_LAYOUT_INTERNAL_H

#include "core/wn_core_internal.h"

/* hierarchy.c: move a laid out subtree, keeping the flow cursor untouched. */
void translate_subtree(wn_core *c, int node, float dx, float dy);

/* block.c: zero an invisible subtree (rects and clips) in one walk. */
void mark_subtree_hidden(wn_core *c, int node);

/* layout.c: per-node dispatch. Every children algorithm and every positioning
 * pass calls back into it; returns the child's outer (margin) contribution. */
float layout_node(wn_core *c, int node, float origin_x, float origin_y,
                  float available_w, float parent_content_h,
                  int is_root, float forced_w, float forced_h);

/* absolute.c: containing block and the out-of-flow passes. */
/* Containing block for an absolute node. `padding` is the reference rect used
 * by the insets: the border box of the nearest positioned ancestor. Layout
 * ignores borders, so that rect is also the padding box CSS specifies.
 * `content_x/y` are its content-box origin, used by the simplified all-auto
 * rule. The viewport is the initial containing block when no ancestor is
 * positioned (`node == -1`), not the root node's box. */
typedef struct {
    int node;
    wn_rect padding;
    float content_x;
    float content_y;
} WnContainingBlock;

void apply_relative_offset(wn_core *c, int node, float available_w,
                           float parent_content_h);
WnContainingBlock containing_block_from_node(wn_core *c, int node);
WnContainingBlock containing_block_viewport(float width, float height);
void layout_absolute_children(wn_core *c, int node,
                              const WnContainingBlock *inherited);
void layout_fixed_children(wn_core *c, int node, float viewport_w,
                           float viewport_h);
void apply_sticky_positions(wn_core *c, int node);

/* flex.c: static position of an absolutely positioned child of a flex
 * container (CSS Flexbox 4.1: it is placed as if it were the sole flex item).
 * `content_*` is the parent's content box and `outer_w/outer_h` the child's
 * used border-box size. Writes the child's margin-box origin inside that
 * content box. Only call when `parent` is a flex container. */
void wn_layout_flex_static_position(wn_core *c, int parent, int node,
                                    float content_x, float content_y,
                                    float content_w, float content_h,
                                    float outer_w, float outer_h,
                                    float *out_x, float *out_y);

/* clip.c */
void compute_clips(wn_core *c, int node, wn_rect inherited_clip,
                   wn_rect cb_child_clip, wn_rect viewport_clip);

/* layers.c */
int paint_layers_begin(wn_core *c, wn_rect viewport);
void build_paint_items_dfs(wn_core *c, int node, int layer);
int build_paint_items_ordered(wn_core *c, int root, wn_rect viewport);
void build_paint_commands(wn_core *c);

#endif /* WN_LAYOUT_INTERNAL_H */
