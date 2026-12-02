/*
 * handles.c - bounds-checked node access, lookup and derived interaction bits.
 *
 * Handles are slot indexes plus a generation. Every read validates the slot is
 * alive, so a host holding a stale id gets an empty result instead of a stale
 * node. Names are borrowed from the document for compiled nodes and owned by
 * the arena for clones.
 */
#include <string.h>

#include "model_internal.h"

int wn_core_node_count(const wn_core *core)
{
    return core != NULL ? core->node_count : 0;
}

int wn_core_live_node_count(const wn_core *core)
{
    return core != NULL ? core->live_count : 0;
}

const char *wn_core_node_name(const wn_core *core, int node)
{
    if (core == NULL || node < 0 || node >= core->node_count ||
        !core->alive[node]) {
        return NULL;
    }
    return core->names[node];
}

const char *wn_core_node_text(const wn_core *core, int node)
{
    if (core == NULL || wn_model_node_at(core, node) == NULL) {
        return NULL;
    }
    if (core->text_override[node] != NULL) {
        return core->text_override[node];
    }
    return core->nodes[node].text;
}

const char *wn_core_node_image_src(const wn_core *core, int node)
{
    if (core == NULL || wn_model_node_at(core, node) == NULL) {
        return NULL;
    }
    if (core->image_override[node] != NULL) {
        return core->image_override[node];
    }
    return core->nodes[node].image_src;
}

int wn_core_node_is_text(const wn_core *core, int node)
{
    const UiNode *n = core != NULL ? wn_model_node_at(core, node) : NULL;
    return n != NULL && n->kind == R2_NODE_TEXT;
}

int wn_core_node_is_alive(const wn_core *core, int node)
{
    return core != NULL && node >= 0 && node < core->node_count &&
           core->alive[node] != 0;
}

int wn_core_node_is_visible(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return 0;
    }
    return core->visible[node] != 0;
}

int wn_core_node_is_dynamic(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return 0;
    }
    return core->dynamic_node[node] != 0;
}

uint32_t wn_core_node_generation(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return 0;
    }
    return core->generation[node];
}

int wn_core_node_parent(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return -1;
    }
    return core->parent[node];
}

int wn_core_node_first_child(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return -1;
    }
    return core->first_child[node];
}

int wn_core_node_next_sibling(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return -1;
    }
    return core->next_sibling[node];
}

int wn_core_node_action(const wn_core *core, int node)
{
    const UiNode *n = core != NULL ? wn_model_node_at(core, node) : NULL;
    return n != NULL ? n->action : 0;
}

static int name_matches_id(const char *name, const char *id)
{
    const char *base;
    if (name == NULL || id == NULL) {
        return 0;
    }
    if (strcmp(name, id) == 0) {
        return 1;
    }
    if (id[0] == '#') {
        ++id;
    }
    base = strrchr(name, '/');
    base = base != NULL ? base + 1 : name;
    return strcmp(base, id) == 0;
}

int wn_core_find_node(const wn_core *core, const char *id)
{
    int i;
    int match = -1;
    int matches = 0;
    if (core == NULL || id == NULL || id[0] == '\0') {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && strcmp(core->names[i], id) == 0) {
            return i;
        }
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && name_matches_id(core->names[i], id)) {
            match = i;
            ++matches;
        }
    }
    return matches == 1 ? match : -1;
}

int wn_core_hover(const wn_core *core)
{
    return core != NULL ? core->hover : -1;
}

int wn_core_press(const wn_core *core)
{
    return core != NULL ? core->press : -1;
}

int wn_core_selected(const wn_core *core)
{
    int i;
    if (core == NULL || core->state == NULL) {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && (core->state[i] & WN_STATE_SELECTED) != 0u) {
            return i;
        }
    }
    return -1;
}

unsigned wn_core_node_state(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node) || core->state == NULL) {
        return 0;
    }
    return core->state[node];
}

/* A disabled node makes its whole subtree inert, like a disabled form control.
 * wn_core_node_at() (diagnostic hit test) still reports the node; the
 * interactive hit test and the focus path call this helper first. */
int wn_core_node_disabled(const wn_core *core, int node)
{
    if (core == NULL || core->state == NULL || node < 0 ||
        node >= core->node_count || !core->alive[node]) {
        return 0;
    }
    while (node >= 0) {
        if ((core->state[node] & WN_STATE_DISABLED) != 0u) {
            return 1;
        }
        node = core->parent[node];
    }
    return 0;
}

/* Rebuilds `WN_STATE_FOCUS_WITHIN` from the current FOCUSED bits: clear every
 * derived bit, then mark the focused node and all its ancestors. Focus changes
 * are rare, so the O(n) scan keeps the invariant simple and exact. */
void wn_core_refresh_focus_within(wn_core *c)
{
    int i;
    if (c == NULL || c->state == NULL) {
        return;
    }
    for (i = 0; i < c->node_count; ++i) {
        if (c->alive[i]) {
            c->state[i] = WN_STATE_CLEAR(c->state[i], WN_STATE_FOCUS_WITHIN);
        }
    }
    for (i = 0; i < c->node_count; ++i) {
        int walk;
        if (!c->alive[i] || (c->state[i] & WN_STATE_FOCUSED) == 0u) {
            continue;
        }
        walk = i;
        while (walk >= 0) {
            c->state[walk] |= (unsigned char)WN_STATE_FOCUS_WITHIN;
            walk = c->parent[walk];
        }
    }
}
