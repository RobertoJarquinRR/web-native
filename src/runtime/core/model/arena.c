/*
 * arena.c - node slots, payload ownership and child links.
 *
 * The arena is a set of parallel arrays indexed by slot id. [0, compiled_count)
 * are copies of the compiled document; later slots are cloned at runtime and
 * recycled through the free list. generation[i] invalidates handles issued
 * before a slot was reused. Allocation never publishes a partially grown arena:
 * the logical capacity is updated only after every array grew.
 */
#include <stdlib.h>
#include <string.h>

#include "model_internal.h"
#include "wn_internal.h"

const UiNode *wn_model_node_at(const wn_core *c, int node)
{
    if (node < 0 || node >= c->node_count || !c->alive[node]) {
        return NULL;
    }
    return &c->nodes[node];
}

UiNode *wn_model_node_mut(wn_core *c, int node)
{
    if (node < 0 || node >= c->node_count || !c->alive[node]) {
        return NULL;
    }
    return &c->nodes[node];
}

/* ---------------------------------------------------------- dynamic arena */

void wn_model_free_payload(wn_core *c, int node)
{
    int i;
    if (c->dynamic_node != NULL && c->dynamic_node[node]) {
        wn_free_((void *)c->names[node]);
        c->names[node] = NULL;
    }
    if (c->text_override != NULL) {
        wn_free_(c->text_override[node]);
        c->text_override[node] = NULL;
    }
    if (c->image_override != NULL) {
        wn_free_(c->image_override[node]);
        c->image_override[node] = NULL;
    }
    if (c->input_value != NULL && c->input_value[node] != NULL) {
        wn_free_(c->input_value[node]);
        c->input_value[node] = NULL;
    }
    if (c->input_map != NULL) {
        c->input_map[node] = -1;
    }
    if (c->input_focus == node) {
        c->input_focus = -1;
        wn_core_ime_abort(c);
    }
    if (c->classes != NULL && c->class_count != NULL) {
        for (i = 0; i < c->class_count[node] && i < WN_MAX_CLASSES; ++i) {
            wn_free_(c->classes[node * WN_MAX_CLASSES + i]);
            c->classes[node * WN_MAX_CLASSES + i] = NULL;
        }
        c->class_count[node] = 0;
    }
    if (c->class_state != NULL) {
        wn_core_class_free_slot(c, node);
    }
    if (c->style != NULL) {
        wn_free_(c->style[node].font_family);
        memset(&c->style[node], 0, sizeof(c->style[node]));
    }
    if (c->media != NULL) {
        /* Drop the provider session, decoded frames and texture before the
         * source string is released. */
        wn_core_media_close(c, node);
        wn_free_(c->media[node].source_override);
        memset(&c->media[node], 0, sizeof(c->media[node]));
        c->media[node].state = WN_MEDIA_STATE_IDLE;
        c->media[node].volume = 1.0f;
    }
}

/* realloc one parallel array. On failure the previous block stays valid: the
 * logical capacity is only published after every array grew, so a partially
 * grown arena is still consistent (the extra capacity is simply unused). */
#define WN_GROW_ARRAY(c, field, elements)                                    \
    do {                                                                     \
        void *grown_ = realloc((c)->field,                                   \
                               (size_t)(elements) * sizeof(*(c)->field));    \
        if (grown_ == NULL) {                                                \
            return -1;                                                       \
        }                                                                    \
        (c)->field = grown_;                                                 \
    } while (0)

/* Grow the arena to at least `minimum` slots. New slots are uninitialised by
 * design: arena_alloc() writes every parallel array for a slot before it can
 * be observed. */
int wn_model_arena_reserve(wn_core *c, int minimum)
{
    int capacity;
    if (minimum <= c->node_capacity) {
        return 0;
    }
    if (minimum > WN_NODE_MAX_CAPACITY) {
        return -1;
    }
    capacity = c->node_capacity > 0 ? c->node_capacity : WN_NODE_MIN_CAPACITY;
    while (capacity < minimum) {
        int next = capacity + capacity / 2;
        if (next <= capacity) {
            capacity = minimum;
            break;
        }
        capacity = next;
    }
    if (capacity > WN_NODE_MAX_CAPACITY) {
        capacity = WN_NODE_MAX_CAPACITY;
    }

    WN_GROW_ARRAY(c, nodes, capacity);
    WN_GROW_ARRAY(c, base, capacity);
    WN_GROW_ARRAY(c, style, capacity);
    WN_GROW_ARRAY(c, media, capacity);
    WN_GROW_ARRAY(c, names, capacity);
    WN_GROW_ARRAY(c, generation, capacity);
    WN_GROW_ARRAY(c, alive, capacity);
    WN_GROW_ARRAY(c, dynamic_node, capacity);
    WN_GROW_ARRAY(c, visible, capacity);
    WN_GROW_ARRAY(c, visible_eff, capacity);
    WN_GROW_ARRAY(c, state, capacity);
    WN_GROW_ARRAY(c, parent, capacity);
    WN_GROW_ARRAY(c, order_key, capacity);
    WN_GROW_ARRAY(c, free_list, capacity);
    WN_GROW_ARRAY(c, rects, capacity);
    WN_GROW_ARRAY(c, clips, capacity);
    WN_GROW_ARRAY(c, scroll_y, capacity);
    WN_GROW_ARRAY(c, scroll_max_y, capacity);
    WN_GROW_ARRAY(c, first_child, capacity);
    WN_GROW_ARRAY(c, next_sibling, capacity);
    WN_GROW_ARRAY(c, prev_sibling, capacity);
    WN_GROW_ARRAY(c, last_child, capacity);
    WN_GROW_ARRAY(c, paint_items, capacity);
    c->paint_item_capacity = capacity;
    WN_GROW_ARRAY(c, text_override, capacity);
    WN_GROW_ARRAY(c, image_override, capacity);
    WN_GROW_ARRAY(c, input_map, capacity);
    WN_GROW_ARRAY(c, input_value, capacity);
    WN_GROW_ARRAY(c, input_cursor, capacity);
    WN_GROW_ARRAY(c, input_anchor, capacity);
    WN_GROW_ARRAY(c, input_scroll, capacity);
    WN_GROW_ARRAY(c, class_count, capacity);
    WN_GROW_ARRAY(c, classes, (size_t)capacity * WN_MAX_CLASSES);
    WN_GROW_ARRAY(c, class_state, capacity);
    WN_GROW_ARRAY(c, class_base, capacity);
    WN_GROW_ARRAY(c, scroll_x, capacity);
    WN_GROW_ARRAY(c, scroll_max_x, capacity);

    c->node_capacity = capacity;
    return 0;
}

#undef WN_GROW_ARRAY

int wn_model_arena_alloc(wn_core *c)
{
    int id;
    int i;
    if (c->free_count > 0) {
        id = c->free_list[--c->free_count];
    } else {
        if (c->node_count >= c->node_capacity &&
            wn_model_arena_reserve(c, c->node_count + 1) != 0) {
            return -1;
        }
        id = c->node_count++;
        c->generation[id] = 0;
    }
    /* Bumped for every allocation, reused slot or not: handles issued before
     * the previous tenant was released stop resolving. */
    c->generation[id] = c->generation[id] == UINT32_MAX
                            ? 1u
                            : c->generation[id] + 1u;
    memset(&c->nodes[id], 0, sizeof(UiNode));
    c->nodes[id].parent = -1;
    c->nodes[id].object_fit = R2_OBJECT_FIT_FILL;
    memset(&c->base[id], 0, sizeof(WnNodeBase));
    memset(&c->style[id], 0, sizeof(WnNodeStyle));
    memset(&c->media[id], 0, sizeof(WnMediaNode));
    c->media[id].state = WN_MEDIA_STATE_IDLE;
    c->media[id].volume = 1.0f;
    c->names[id] = NULL;
    c->alive[id] = 1;
    c->dynamic_node[id] = 1;
    c->visible[id] = 1;
    c->visible_eff[id] = 1;
    c->state[id] = 0;
    c->parent[id] = -1;
    c->order_key[id] = c->next_order++;
    c->rects[id].x = c->rects[id].y = 0.0f;
    c->rects[id].w = c->rects[id].h = 0.0f;
    c->clips[id] = c->rects[id];
    c->scroll_x[id] = 0.0f;
    c->scroll_y[id] = 0.0f;
    c->scroll_max_x[id] = 0.0f;
    c->scroll_max_y[id] = 0.0f;
    c->first_child[id] = -1;
    c->next_sibling[id] = -1;
    c->prev_sibling[id] = -1;
    c->last_child[id] = -1;
    c->text_override[id] = NULL;
    c->image_override[id] = NULL;
    c->input_map[id] = -1;
    c->input_value[id] = NULL;
    c->input_cursor[id] = 0;
    c->input_anchor[id] = -1;
    c->input_scroll[id] = 0.0f;
    c->class_count[id] = 0;
    if (c->class_state != NULL) {
        memset(&c->class_state[id], 0, sizeof(c->class_state[id]));
    }
    if (c->class_base != NULL) {
        c->class_base[id] = NULL;
    }
    for (i = 0; i < WN_MAX_CLASSES; ++i) {
        c->classes[id * WN_MAX_CLASSES + i] = NULL;
    }
    ++c->live_count;
    return id;
}

void wn_model_arena_release(wn_core *c, int node)
{
    if (!c->alive[node]) {
        return;
    }
    wn_model_free_payload(c, node);
    c->alive[node] = 0;
    c->dynamic_node[node] = 0;
    c->names[node] = NULL;
    c->parent[node] = -1;
    c->nodes[node].parent = -1;
    c->first_child[node] = -1;
    c->next_sibling[node] = -1;
    c->prev_sibling[node] = -1;
    c->last_child[node] = -1;
    c->visible[node] = 0;
    c->visible_eff[node] = 0;
    c->state[node] = 0;
    c->rects[node].x = c->rects[node].y = 0.0f;
    c->rects[node].w = c->rects[node].h = 0.0f;
    c->clips[node] = c->rects[node];
    c->scroll_x[node] = 0.0f;
    c->scroll_y[node] = 0.0f;
    c->scroll_max_x[node] = 0.0f;
    c->scroll_max_y[node] = 0.0f;
    if (c->free_count < c->node_capacity) {
        c->free_list[c->free_count++] = node;
    }
    --c->live_count;
}

/* O(1) child-list maintenance. Structural mutations always append at the tail
 * (order_key is monotonically increasing), so the sorted walk of the initial
 * rebuild is never needed at runtime. */
void wn_model_link_child(wn_core *c, int parent, int child)
{
    int tail = c->last_child[parent];
    c->parent[child] = parent;
    c->nodes[child].parent = parent;
    c->prev_sibling[child] = tail;
    c->next_sibling[child] = -1;
    if (tail >= 0) {
        c->next_sibling[tail] = child;
    } else {
        c->first_child[parent] = child;
    }
    c->last_child[parent] = child;
}

void wn_model_unlink_child(wn_core *c, int child)
{
    int parent = c->parent[child];
    int prev = c->prev_sibling[child];
    int next = c->next_sibling[child];
    if (parent >= 0) {
        if (prev >= 0) {
            c->next_sibling[prev] = next;
        } else {
            c->first_child[parent] = next;
        }
        if (next >= 0) {
            c->prev_sibling[next] = prev;
        } else {
            c->last_child[parent] = prev;
        }
    }
    c->prev_sibling[child] = -1;
    c->next_sibling[child] = -1;
}

void wn_model_collect_subtree(wn_core *c, int node, int *out, int *count)
{
    int child;
    if (!c->alive[node]) {
        return;
    }
    out[(*count)++] = node;
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        wn_model_collect_subtree(c, child, out, count);
    }
}
