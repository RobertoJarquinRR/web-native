/*
 * nodes.c - topmost painted node and actionable ancestor resolution.
 *
 * Reverse paint-item order is reverse z-order; items already exclude invisible
 * nodes and empty clips, which can never hit. wn_core_hit_test() then bubbles
 * from that node to its nearest actionable ancestor so a click does not fall
 * through an overlay panel painted above an actionable card, and a disabled
 * hit still swallows the click.
 */
#include "core/wn_core_internal.h"

static int point_in_rect(float px, float py, const wn_rect *r)
{
    return r->w > 0.0f && r->h > 0.0f &&
           px >= r->x && px < r->x + r->w && py >= r->y && py < r->y + r->h;
}

int wn_core_node_at(const wn_core *core, float px, float py)
{
    int i;
    if (core == NULL) {
        return -1;
    }
    ensure_layout_for_hit((wn_core *)core);
    /* Reverse paint-item order is reverse z-order. Items already exclude
     * invisible nodes and empty clips, which can never hit. */
    for (i = core->paint_item_count - 1; i >= 0; --i) {
        int node = core->paint_items[i].node;
        if (point_in_rect(px, py, &core->rects[node]) &&
            point_in_rect(px, py, &core->paint_items[i].clip)) {
            return node;
        }
    }
    return -1;
}

int wn_core_hit_test(const wn_core *core, float px, float py)
{
    int node;
    if (core == NULL) {
        return -1;
    }
    /* Resolve the topmost painted node first, then bubble to its nearest
     * actionable ancestor. Skipping non-action nodes while scanning the paint
     * list would let a click fall through an overlay panel (which usually has
     * no action of its own) to an actionable card painted underneath. A
     * disabled hit still swallows the click instead of falling through. */
    node = wn_core_node_at(core, px, py);
    while (node >= 0) {
        if (core->nodes[node].action != ACTION_NONE ||
            core->nodes[node].kind == R2_NODE_INPUT) {
            return wn_core_node_disabled(core, node) ? -1 : node;
        }
        node = core->parent[node];
    }
    return -1;
}
