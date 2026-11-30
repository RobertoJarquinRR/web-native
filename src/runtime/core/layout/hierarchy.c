/*
 * hierarchy.c - child-list rebuild and subtree translation.
 *
 * build_hierarchy() is the initial O(n) pass over the compiled document;
 * mutations link and unlink incrementally. translate_subtree() moves a laid
 * out subtree without touching the flow cursor, which is what relative
 * offsets, auto margins and absolute placement all need.
 */
#include "core/layout_internal.h"

/* Full rebuild of first_child/next_sibling/prev_sibling/last_child from the
 * parent links. Only wn_core_create() calls it: mutations link/unlink the lists
 * incrementally, which keeps a clone/remove O(1) in the hierarchy instead of
 * rebuilding O(n) per node (O(n^3) for a list). */
void build_hierarchy(wn_core *c)
{
    int i;
    c->hierarchy_rebuilds += 1;
    for (i = 0; i < c->node_count; ++i) {
        c->first_child[i] = -1;
        c->next_sibling[i] = -1;
        c->prev_sibling[i] = -1;
        c->last_child[i] = -1;
        c->nodes[i].parent = c->parent[i];
    }
    for (i = 0; i < c->node_count; ++i) {
        int parent;
        int prev = -1;
        int walk;
        if (!c->alive[i]) {
            continue;
        }
        parent = c->parent[i];
        if (parent < 0 || parent >= c->node_count || !c->alive[parent]) {
            if (parent >= 0) {
                c->parent[i] = -1;
                c->nodes[i].parent = -1;
            }
            continue;
        }
        /* Insert sorted by order_key so append/re-parent keeps an explicit
         * child order even when arena slots are recycled. */
        walk = c->first_child[parent];
        while (walk >= 0 && c->order_key[walk] < c->order_key[i]) {
            prev = walk;
            walk = c->next_sibling[walk];
        }
        if (prev < 0) {
            if (c->first_child[parent] < 0) {
                c->last_child[parent] = i;
            }
            c->next_sibling[i] = c->first_child[parent];
            c->prev_sibling[i] = -1;
            if (c->first_child[parent] >= 0) {
                c->prev_sibling[c->first_child[parent]] = i;
            }
            c->first_child[parent] = i;
        } else {
            c->next_sibling[i] = c->next_sibling[prev];
            c->prev_sibling[i] = prev;
            if (c->next_sibling[i] >= 0) {
                c->prev_sibling[c->next_sibling[i]] = i;
            }
            c->next_sibling[prev] = i;
            if (c->next_sibling[i] < 0) {
                c->last_child[parent] = i;
            }
        }
    }
}

void translate_subtree(wn_core *c, int node, float dx, float dy)
{
    int child;
    if (!c->alive[node] || !c->visible_eff[node]) {
        return;
    }
    c->rects[node].x += dx;
    c->rects[node].y += dy;
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        translate_subtree(c, child, dx, dy);
    }
}