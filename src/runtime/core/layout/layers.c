/*
 * layers.c - the ordered paint list, stacking contexts and layer commands.
 *
 * Builds the DFS item list, the CSS 2.1 Appendix E stacking walk that allocates
 * group layers, the stable layer sort and the DRAW/BEGIN_LAYER/END_LAYER
 * command list. The flat path (no opacity, z-index or positioning) keeps the
 * historical zero-copy sort.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/layout_internal.h"

/* -------------------------------------------------------------- paint list */

static float paint_node_opacity(const wn_core *c, int node)
{
    float opacity = c->nodes[node].opacity;
    if (!(opacity > 0.0f)) {
        return 0.0f;
    }
    if (opacity > 1.0f) {
        return 1.0f;
    }
    return opacity;
}

/* Any node with `opacity < 1` is a CSS group: opacity creates a stacking
 * context, so the node's own item and its whole subtree render into an
 * offscreen layer and composite once. Leaves are groups too. A leaf can paint
 * several passes (border over background, shadow under fill, input ring/body/
 * selection/caret, text or an image over a background); fading each pass
 * separately is not the same as fading the flattened result. */
static int paint_group_root(const wn_core *c, int node)
{
    return c->nodes[node].opacity < 1.0f;
}

/* Blob v5: z-index applies to a positioned node and to a static flex/grid
 * item (CSS Flexbox §5.4 / Grid §5.4). Any other static node ignores it. */
static int paint_static_item_z_applies(const wn_core *c, int node)
{
    int parent = c->parent[node];
    const UiNode *n = &c->nodes[node];
    if (parent < 0 || WN_IS_POSITIONED(n) || WN_IS_OUT_OF_FLOW(n)) {
        return 0;
    }
    return c->nodes[parent].kind == R2_NODE_FLEX ||
           c->nodes[parent].kind == R2_NODE_GRID;
}

/* A positioned node with `z-index != auto` is a stacking context, and so is a
 * static flex/grid item with an explicit z (it paints as if positioned). The
 * root is a context too (handled by paint_context_root). */
static int paint_z_context(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    if (n->z_index == R2_Z_INDEX_AUTO) {
        return 0;
    }
    return c->parent[node] >= 0 &&
           (WN_IS_POSITIONED(n) || paint_static_item_z_applies(c, node));
}

static int paint_context_root(const wn_core *c, int node)
{
    return c->parent[node] < 0 || paint_group_root(c, node) ||
           paint_z_context(c, node);
}

/* Stacking level inside the parent context. An opacity group that is not
 * positioned is a z-auto context, so it sorts as 0; a positioned context or a
 * static flex/grid item context with an explicit z uses that integer
 * (negative included). */
static int paint_context_z(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    if (n->z_index != R2_Z_INDEX_AUTO &&
        (WN_IS_POSITIONED(n) || paint_static_item_z_applies(c, node))) {
        return n->z_index;
    }
    return 0;
}

/* True when the page needs the ordered per-item path: any visible, non-empty
 * group, z-index context or positioned node. A positioned element with
 * `z-index: auto` is not a context, but CSS paints it in step 8, above in-flow
 * content, so it needs the ordered walk too. Pages without opacity, z-index or
 * positioning keep the historical flat category path byte for byte. */
static int paint_needs_ordering(const wn_core *c)
{
    int i;
    for (i = 0; i < c->node_count; ++i) {
        if (!c->alive[i] || !c->visible_eff[i] ||
            rect_is_empty(c->clips[i])) {
            continue;
        }
        if (paint_group_root(c, i) || paint_z_context(c, i) ||
            WN_IS_POSITIONED(&c->nodes[i])) {
            return 1;
        }
    }
    return 0;
}

static int paint_layers_reserve(wn_core *c, int needed)
{
    int capacity;
    wn_paint_layer *grown;
    if (needed <= c->paint_layer_capacity) {
        return 1;
    }
    capacity = c->paint_layer_capacity > 0 ? c->paint_layer_capacity : 8;
    while (capacity < needed) {
        capacity *= 2;
    }
    if (capacity > WN_MAX_PAINT_LAYERS) {
        capacity = WN_MAX_PAINT_LAYERS;
    }
    if (needed > capacity) {
        return 0;
    }
    grown = (wn_paint_layer *)realloc(c->paint_layers,
                                      (size_t)capacity * sizeof(wn_paint_layer));
    if (grown == NULL) {
        return 0;
    }
    c->paint_layers = grown;
    c->paint_layer_capacity = capacity;
    return 1;
}

static int paint_layer_add(wn_core *c, int parent, int node, float opacity,
                           wn_rect clip, int needs_texture)
{
    wn_paint_layer *layer;
    if (c->paint_layer_count >= WN_MAX_PAINT_LAYERS ||
        !paint_layers_reserve(c, c->paint_layer_count + 1)) {
        return -1;
    }
    layer = &c->paint_layers[c->paint_layer_count];
    layer->id = c->paint_layer_count;
    layer->parent = parent;
    layer->node = node;
    layer->opacity = opacity;
    layer->clip = clip;
    layer->needs_texture = needs_texture;
    return c->paint_layer_count++;
}

/* Allocates the root layer and reports whether the page needs the ordered
 * per-item path (groups, z-index contexts or positioned nodes). Called after
 * layout/clips and before the item walk. */
int paint_layers_begin(wn_core *c, wn_rect viewport)
{
    wn_paint_layer *root;
    c->paint_layer_count = 0;
    c->paint_command_count = 0;
    if (!paint_needs_ordering(c) || !paint_layers_reserve(c, 1)) {
        return 0;
    }
    root = &c->paint_layers[0];
    root->id = 0;
    root->parent = -1;
    root->node = -1;
    root->opacity = 1.0f;
    root->clip = viewport;
    root->needs_texture = 0;
    c->paint_layer_count = 1;
    return 1;
}

static void append_paint_item(wn_core *c, int node, int layer, float opacity)
{
    WnPaintItem *item;
    if (c->paint_item_count >= c->paint_item_capacity) {
        return;
    }
    item = &c->paint_items[c->paint_item_count++];
    *item = (WnPaintItem){
        node, c->clips[node], layer, opacity, WN_TRANSFORM_IDENTITY_INIT
    };
}

/* Items are visible nodes with a non-empty inherited clip, in DFS order. The
 * clip is the intersection of the viewport with the ancestor content boxes
 * (compute_clips starts at the viewport), so it says nothing about the node's
 * own box: a node whose box is entirely outside the viewport still has a
 * non-empty clip through an overflow:visible ancestor.
 *
 * An empty clip on a node must not prune its subtree. Clips only shrink for
 * in-flow descendants, so every normal child of an empty-clip node is empty
 * too; but an absolutely positioned descendant can replace the inherited clip
 * with the child clip of its containing block (compute_clips), which lies
 * above the clipping node. CSS does not clip such a node by an `overflow`
 * ancestor that is not its containing block, so the walk keeps descending and
 * skips only the individual nodes whose own clip is empty. This is what makes
 * `root > relative > overflow:hidden(height:0) > static > absolute` paint and
 * hit-test at its placed rect. Invisible subtrees are still skipped whole,
 * exactly like the old paint_order build.
 *
 * wn_paint_item_visible() computes the second test (item AABB vs viewport),
 * but the build intentionally does not apply it. A box fully below the
 * viewport can still cast its box-shadow into the viewport, and shadows are
 * not part of the visibility test yet. Culling is computed and tested, never
 * applied; paint_list_test locks the offscreen-shadow-caster case.
 *
 * Cost note (measured on the paint-list refactor, Release/D3D11): canonical
 * page +0.4 % versus the old paint_order walk; a 1201-node synthetic page +7 %
 * layout and +10 % build, still inside the absolute budgets. The AoS stride of
 * 52 B per item (node, clip, layer, opacity, transform) is the tradeoff that
 * keeps one ordered array instead of parallel arrays. */
void build_paint_items_dfs(wn_core *c, int node, int layer)
{
    int child;
    int own_layer = layer;
    int group = 0;
    if (!c->alive[node] || !c->visible_eff[node]) {
        return;
    }
    if (!rect_is_empty(c->clips[node])) {
        group = paint_group_root(c, node);
        if (group) {
            own_layer = paint_layer_add(c, layer, node, paint_node_opacity(c, node),
                                        c->clips[node], 1);
            if (own_layer < 0) {
                /* Beyond WN_MAX_PAINT_LAYERS: fall back to direct alpha on this
                 * node's own box (deeper groups still layer below the cap). */
                group = 0;
                own_layer = layer;
            }
        }
        append_paint_item(c, node, own_layer,
                          group ? 1.0f : paint_node_opacity(c, node));
    }
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        build_paint_items_dfs(c, child, own_layer);
    }
}

/* -------------------------------------------------- stacking order (v5) */
/* CSS 2.1 Appendix E, simplified to the primitives this engine has (no floats
 * and no inline-level boxes). Inside one stacking context paint
 *
 *   1. the context root's own item (background/border/content and, when the
 *      root is an opacity group, its offscreen group);
 *   2. child contexts with negative z, ascending z (tree order breaks ties);
 *   3. in-flow content in tree order: non-positioned, non-context items,
 *      painted at their tree position;
 *   4. z 0/auto blocks in tree order: every `opacity < 1` context (positioned
 *      or not, CSS Color 3 section 3.2 puts both in the same layer), positioned
 *      `z-index: 0` contexts and positioned `z-index: auto` items emitted as
 *      atomic blocks. This is CSS step 8, which paints all of them together,
 *      above the in-flow content of step 3;
 *   5. child contexts with positive z, ascending z (tree order breaks ties).
 *
 * A step 2/4/5 block is emitted as one unit, so its descendants can never
 * escape the parent context. Treating a positioned `z-index: auto` box as an
 * atomic block is the documented simplification: CSS lets its positioned
 * descendants join the parent context instead. Nested contexts compose
 * recursively. */
typedef struct {
    int order;       /* pre-order index, the stable tie-breaker */
    int z;           /* effective stacking level inside the parent context */
    unsigned char is_context;
    unsigned char is_positioned;
} WnPaintCtxInfo;

typedef struct {
    int z;
    int order;
    int node;
} WnPaintChild;

static int paint_child_compare(const void *a, const void *b)
{
    const WnPaintChild *left = (const WnPaintChild *)a;
    const WnPaintChild *right = (const WnPaintChild *)b;
    if (left->z != right->z) {
        return left->z < right->z ? -1 : 1;
    }
    if (left->order != right->order) {
        return left->order < right->order ? -1 : 1;
    }
    return 0;
}

static void paint_ctx_info_walk(wn_core *c, WnPaintCtxInfo *info, int node,
                                int *order)
{
    int child;
    int is_context = paint_context_root(c, node);
    info[node].order = (*order)++;
    info[node].is_context = (unsigned char)is_context;
    info[node].is_positioned =
        (unsigned char)WN_IS_POSITIONED(&c->nodes[node]);
    info[node].z = is_context ? paint_context_z(c, node) : 0;
    for (child = c->first_child[node]; child >= 0;
         child = c->next_sibling[child]) {
        if (!c->alive[child]) {
            continue;
        }
        paint_ctx_info_walk(c, info, child, order);
    }
}

/* Blocks of `node` that are emitted by stacking level: every context root and
 * every positioned `z-index: auto` item of each branch, in tree order. An
 * `opacity < 1` group is a context whether or not it is positioned; CSS Color
 * 3 section 3.2 paints non-positioned opacity groups in the same layer as
 * positioned z 0, so they belong to step 8 here, not to the in-flow walk. */
static void paint_collect_step_blocks(wn_core *c, const WnPaintCtxInfo *info,
                                      int node, WnPaintChild *scratch,
                                      int *top)
{
    int child;
    for (child = c->first_child[node]; child >= 0;
         child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible_eff[child]) {
            continue;
        }
        if (info[child].is_context) {
            scratch[*top].z = info[child].z;
            scratch[*top].order = info[child].order;
            scratch[*top].node = child;
            ++(*top);
        } else if (info[child].is_positioned) {
            scratch[*top].z = 0;
            scratch[*top].order = info[child].order;
            scratch[*top].node = child;
            ++(*top);
        } else {
            paint_collect_step_blocks(c, info, child, scratch, top);
        }
    }
}

static void paint_emit_context(wn_core *c, const WnPaintCtxInfo *info, int node,
                               int parent_layer, int is_root,
                               WnPaintChild *scratch, int *top);

/* Step 3: the in-flow content of the context in tree order. Positioned nodes
 * and context roots (including every `opacity < 1` group) are skipped because
 * step 4 paints them above this content. */
static void paint_emit_in_flow(wn_core *c, const WnPaintCtxInfo *info, int node,
                               int layer, WnPaintChild *scratch, int *top)
{
    int child;
    for (child = c->first_child[node]; child >= 0;
         child = c->next_sibling[child]) {
        if (!c->alive[child] || !c->visible_eff[child]) {
            continue;
        }
        if (info[child].is_positioned || info[child].is_context) {
            continue; /* step 4 */
        }
        if (!rect_is_empty(c->clips[child])) {
            append_paint_item(c, child, layer, paint_node_opacity(c, child));
        }
        paint_emit_in_flow(c, info, child, layer, scratch, top);
    }
}

/* Emits one block: a stacking context or a positioned `z-index: auto` box. Its
 * own item comes first, then its child blocks and in-flow content in CSS
 * order. `is_root` keeps the root layer allocated by paint_layers_begin();
 * every other block adds its own layer. An empty-clip group gets no layer: its
 * own box is clipped out and an escaping absolute must keep its own non-empty
 * clip instead of being composited through an empty layer.
 *
 * The deeper limitation stays documented: an escaping absolute inside an
 * `opacity < 1` group that is entirely clipped is not faded by that group. */
static void paint_emit_context(wn_core *c, const WnPaintCtxInfo *info, int node,
                               int parent_layer, int is_root,
                               WnPaintChild *scratch, int *top)
{
    const UiNode *n = &c->nodes[node];
    int own_layer = parent_layer;
    int group = 0;
    int has_box = !rect_is_empty(c->clips[node]);
    int start;
    int count;
    int i;

    if (!is_root) {
        if (n->opacity < 1.0f) {
            if (has_box) {
                int added = paint_layer_add(c, parent_layer, node,
                                            paint_node_opacity(c, node),
                                            c->clips[node], 1);
                if (added >= 0) {
                    own_layer = added;
                    group = 1;
                }
            }
        } else if (has_box) {
            /* Ordering-only block: explicit layer, no texture. */
            int added = paint_layer_add(c, parent_layer, node, 1.0f,
                                        c->clips[node], 0);
            if (added >= 0) {
                own_layer = added;
            }
        }
    } else if (n->opacity < 1.0f) {
        /* The root layer is the surface; an opaque-root is already layer 0.
         * Root opacity still needs a real offscreen group above it. */
        int added = paint_layer_add(c, parent_layer, node,
                                    paint_node_opacity(c, node),
                                    c->clips[node], 1);
        if (added >= 0) {
            own_layer = added;
            group = 1;
        }
    }

    /* Step 1: the block's own box (and its group, if it is one). */
    if (has_box) {
        append_paint_item(c, node, own_layer,
                          group ? 1.0f : paint_node_opacity(c, node));
    }

    start = *top;
    paint_collect_step_blocks(c, info, node, scratch, top);
    count = *top - start;
    qsort(&scratch[start], (size_t)count, sizeof(scratch[0]),
          paint_child_compare);

    /* Step 2: negative contexts, from most negative to least. */
    for (i = 0; i < count; ++i) {
        if (scratch[start + i].z < 0) {
            paint_emit_context(c, info, scratch[start + i].node, own_layer, 0,
                               scratch, top);
        }
    }

    /* Step 3: in-flow content of this context in tree order. */
    paint_emit_in_flow(c, info, node, own_layer, scratch, top);

    /* Step 4: z 0/auto blocks in tree order (CSS step 8): every opacity
     * group (positioned or not), positioned z 0 contexts and positioned
     * z auto items. */
    for (i = 0; i < count; ++i) {
        if (scratch[start + i].z == 0) {
            paint_emit_context(c, info, scratch[start + i].node, own_layer, 0,
                               scratch, top);
        }
    }

    /* Step 5: positive contexts, ascending. */
    for (i = 0; i < count; ++i) {
        if (scratch[start + i].z > 0) {
            paint_emit_context(c, info, scratch[start + i].node, own_layer, 0,
                               scratch, top);
        }
    }

    *top = start;
}

/* Ordered build used whenever the page has at least one group, z-index
 * context or positioned node. It allocates the per-node context tables for the
 * duration of the walk, so a flat page never pays for them. Returns 0 on
 * allocation failure, in which case layout_page falls back to the historical
 * DFS list. */
int build_paint_items_ordered(wn_core *c, int root, wn_rect viewport)
{
    WnPaintCtxInfo *info;
    WnPaintChild *scratch;
    int order = 0;
    int top = 0;
    info = (WnPaintCtxInfo *)calloc((size_t)c->node_count, sizeof(*info));
    scratch = (WnPaintChild *)calloc((size_t)c->node_count, sizeof(*scratch));
    if (info == NULL || scratch == NULL) {
        free(info);
        free(scratch);
        return 0;
    }
    (void)viewport;
    paint_ctx_info_walk(c, info, root, &order);
    paint_emit_context(c, info, root, 0, 1, scratch, &top);
    free(info);
    free(scratch);
    return 1;
}

/* True when `ancestor` is `layer` or one of its ancestors. */
static int paint_layer_ancestor(const wn_core *c, int ancestor, int layer)
{
    int walk = layer;
    int guard = 0;
    while (walk >= 0 && guard++ <= WN_MAX_PAINT_LAYER_DEPTH) {
        if (walk == ancestor) {
            return 1;
        }
        walk = c->paint_layers[walk].parent;
    }
    return 0;
}

static int paint_commands_reserve(wn_core *c, int needed)
{
    int capacity;
    wn_paint_command *grown;
    if (needed <= c->paint_command_capacity) {
        return 1;
    }
    capacity = c->paint_command_capacity > 0 ? c->paint_command_capacity : 64;
    while (capacity < needed) {
        capacity *= 2;
    }
    grown = (wn_paint_command *)realloc(
        c->paint_commands, (size_t)capacity * sizeof(wn_paint_command));
    if (grown == NULL) {
        return 0;
    }
    c->paint_commands = grown;
    c->paint_command_capacity = capacity;
    return 1;
}

static int paint_commands_emit(wn_core *c, int kind, int item, int layer)
{
    wn_paint_command *command;
    if (!paint_commands_reserve(c, c->paint_command_count + 1)) {
        return 0;
    }
    command = &c->paint_commands[c->paint_command_count++];
    command->kind = kind;
    command->item = item;
    command->layer = layer;
    return 1;
}

/* Replays the ordered item list as DRAW/BEGIN_LAYER/END_LAYER commands. A
 * layer's own items need not be contiguous: a parent layer stays open while
 * the blocks of its children are emitted, so a stack walk opens and closes
 * exactly the layers between the previous item and the next one. */
void build_paint_commands(wn_core *c)
{
    int stack[WN_MAX_PAINT_LAYER_DEPTH];
    int top = 0;
    int i;
    c->paint_command_count = 0;
    if (c->paint_layer_count <= 0) {
        return;
    }
    if (!paint_commands_reserve(c, c->paint_item_count * 2 +
                                       c->paint_layer_count * 2)) {
        c->paint_layer_count = 0;
        return;
    }
    stack[0] = 0;
    for (i = 0; i < c->paint_item_count; ++i) {
        int target = c->paint_items[i].layer;
        while (top > 0 && !paint_layer_ancestor(c, stack[top], target)) {
            paint_commands_emit(c, WN_PAINT_CMD_END_LAYER, -1, stack[top]);
            --top;
        }
        if (stack[top] != target) {
            int chain[WN_MAX_PAINT_LAYER_DEPTH];
            int count = 0;
            int walk = target;
            while (walk >= 0 && walk != stack[top] &&
                   count < WN_MAX_PAINT_LAYER_DEPTH) {
                chain[count++] = walk;
                walk = c->paint_layers[walk].parent;
            }
            while (count > 0) {
                --count;
                if (top + 1 >= WN_MAX_PAINT_LAYER_DEPTH) {
                    break;
                }
                stack[++top] = chain[count];
                paint_commands_emit(c, WN_PAINT_CMD_BEGIN_LAYER, -1,
                                    chain[count]);
            }
        }
        paint_commands_emit(c, WN_PAINT_CMD_DRAW, i, -1);
    }
    while (top > 0) {
        paint_commands_emit(c, WN_PAINT_CMD_END_LAYER, -1, stack[top]);
        --top;
    }
}

/* Stable bottom-up merge sort by layer. Every layer is 0 in production, so the
 * first scan returns before any allocation or element copy (O(n), order
 * untouched, 0 moves). A distinct-layer list pays one malloc plus O(n log n)
 * merge passes. Ties take the left run, preserving the DFS order of equal
 * layers. Returns the number of element copies performed (0 on the all-equal
 * fast path) so the test can prove the fast path; layout ignores the result. */
int wn_core_sort_paint_items(wn_core *c)
{
    int n, i, width, copies = 0;
    WnPaintItem *src, *dst, *tmp;

    if (c == NULL || c->paint_item_count < 2) {
        return 0;
    }
    n = c->paint_item_count;
    for (i = 1; i < n; ++i) {
        if (c->paint_items[i].layer != c->paint_items[0].layer) {
            break;
        }
    }
    if (i == n) {
        return 0; /* all-equal fast path: O(n) scan, no allocation, no copies */
    }

    tmp = (WnPaintItem *)malloc((size_t)n * sizeof(*tmp));
    if (tmp == NULL) {
        /* Out of memory: stable insertion sort keeps the contract. */
        for (i = 1; i < n; ++i) {
            WnPaintItem item = c->paint_items[i];
            int j = i - 1;
            while (j >= 0 && c->paint_items[j].layer > item.layer) {
                c->paint_items[j + 1] = c->paint_items[j];
                --j;
                ++copies;
            }
            if (j + 1 != i) {
                c->paint_items[j + 1] = item;
                ++copies;
            }
        }
        return copies;
    }

    src = c->paint_items;
    dst = tmp;
    for (width = 1; width < n; width *= 2) {
        int left;
        for (left = 0; left < n; left += width * 2) {
            int mid = left + width < n ? left + width : n;
            int right = left + width * 2 < n ? left + width * 2 : n;
            int a = left, b = mid, k = left;
            while (a < mid && b < right) {
                if (src[a].layer <= src[b].layer) {
                    dst[k++] = src[a++]; /* ties keep the left (DFS) run */
                } else {
                    dst[k++] = src[b++];
                }
            }
            while (a < mid) {
                dst[k++] = src[a++];
            }
            while (b < right) {
                dst[k++] = src[b++];
            }
            copies += right - left;
        }
        {
            WnPaintItem *swap = src;
            src = dst;
            dst = swap;
        }
    }
    if (src != c->paint_items) {
        memcpy(c->paint_items, src, (size_t)n * sizeof(*src));
    }
    free(tmp);
    return copies;
}

static int transform_is_identity(const wn_transform *t)
{
    return t->m0 == 1.0f && t->m1 == 0.0f && t->m2 == 0.0f &&
           t->m3 == 1.0f && t->m4 == 0.0f && t->m5 == 0.0f;
}

/* AABB of a rect after the 2x3 matrix. The clip stays the parent's
 * axis-aligned screen rect; only the item geometry is transformed. */
static wn_rect transform_rect_aabb(const wn_transform *t, wn_rect r)
{
    wn_rect out;
    float x0, x1, x2, x3;
    float y0, y1, y2, y3;
    if (transform_is_identity(t)) {
        return r;
    }
    x0 = t->m0 * r.x + t->m2 * r.y + t->m4;
    y0 = t->m1 * r.x + t->m3 * r.y + t->m5;
    x1 = t->m0 * (r.x + r.w) + t->m2 * r.y + t->m4;
    y1 = t->m1 * (r.x + r.w) + t->m3 * r.y + t->m5;
    x2 = t->m0 * (r.x + r.w) + t->m2 * (r.y + r.h) + t->m4;
    y2 = t->m1 * (r.x + r.w) + t->m3 * (r.y + r.h) + t->m5;
    x3 = t->m0 * r.x + t->m2 * (r.y + r.h) + t->m4;
    y3 = t->m1 * r.x + t->m3 * (r.y + r.h) + t->m5;
    out.x = fminf(fminf(x0, x1), fminf(x2, x3));
    out.y = fminf(fminf(y0, y1), fminf(y2, y3));
    out.w = fmaxf(fmaxf(x0, x1), fmaxf(x2, x3)) - out.x;
    out.h = fmaxf(fmaxf(y0, y1), fmaxf(y2, y3)) - out.y;
    return out;
}

int wn_paint_item_visible(const wn_core *c, const WnPaintItem *item)
{
    wn_rect viewport;
    wn_rect box;
    if (c == NULL || item == NULL || rect_is_empty(item->clip)) {
        return 0;
    }
    if (item->node < 0 || item->node >= c->node_count || !c->alive[item->node]) {
        return 0;
    }
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.w = (float)c->width;
    viewport.h = (float)c->height;
    if (rect_is_empty(viewport)) {
        return 0;
    }
    box = transform_rect_aabb(&item->transform, c->rects[item->node]);
    return !rect_is_empty(rect_intersection(box, viewport));
}