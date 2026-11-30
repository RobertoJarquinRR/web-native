/*
 * block.c - normal-flow block container.
 *
 * A block stacks its in-flow children at the content origin, advances the
 * cursor by each child's outer height and centres auto-margin boxes. Invisible
 * children are zeroed whole so the paint list and hit tests see an empty rect.
 */
#include "core/layout_internal.h"

void mark_subtree_hidden(wn_core *c, int node)
{
    int child;
    if (!c->alive[node]) {
        return;
    }
    c->visible_eff[node] = 0;
    c->rects[node].x = 0.0f;
    c->rects[node].y = 0.0f;
    c->rects[node].w = 0.0f;
    c->rects[node].h = 0.0f;
    c->clips[node] = c->rects[node];
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        mark_subtree_hidden(c, child);
    }
}
/* Children algorithms behind the capability table. They return the y cursor
 * after the last child, so layout_node derives `content_used` with the same
 * float operations the old inline chains used. */

float wn_layout_block_children(wn_core *c, int node, float content_x, float content_y,
                               float content_w, float content_h)
{
    float cursor = content_y;
    int child;
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        float used;
        if (!c->alive[child] || !c->visible[child]) {
            mark_subtree_hidden(c, child);
            continue;
        }
        /* Out-of-flow children (absolute/fixed) leave the flow: no cursor
         * advance, no size contribution. Their own pass lays them out once the
         * containing block is final. */
        if (WN_IS_OUT_OF_FLOW(&c->nodes[child])) {
            continue;
        }
        used = layout_node(c, child, content_x, cursor, content_w, content_h, 0, -1.0f, -1.0f);
        /* `margin-left/right:auto` in a block container. Both auto margins
         * centre the box; only left pushes it to the right. */
        {
            int auto_left = WN_MARGIN_AUTO(&c->nodes[child], 3);
            int auto_right = WN_MARGIN_AUTO(&c->nodes[child], 1);
            if (auto_left || auto_right) {
                float dx = 0.0f;
                float room = content_w - c->rects[child].w;
                if (room > 0.0f) {
                    if (auto_left && auto_right) {
                        dx = room * 0.5f;
                    } else if (auto_left) {
                        dx = room;
                    }
                }
                if (dx > 0.0f) {
                    translate_subtree(c, child, dx, 0.0f);
                }
            }
        }
        /* The child was placed at cursor + its top margin, so the flow must
         * advance by both; skipping margin[0] made every following sibling
         * sit one margin too high. */
        cursor += c->nodes[child].margin[0] + used;
    }
    return cursor;
}