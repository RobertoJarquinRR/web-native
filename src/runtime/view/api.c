/*
 * api.c - public view identity, state and name-based surface.
 *
 * Owns the handle encoding (generation << 32 | index + 1), the node lookup by
 * name and root, the host-settable state bits and the platform IME
 * installation. The per-handle property surface lives in node.c.
 */

#include "view_internal.h"


/* Tooling/test surface: host-settable states on the view's own core. */
wn_status wn_view_set_state(wn_view *view, int node, int state, int enabled)
{
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_view_set_state: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (state <= 0 || ((unsigned)state & ~(WN_STATE_HOVER | WN_STATE_PRESS |
                                 WN_STATE_SELECTED | WN_STATE_FOCUSED |
                                 WN_STATE_DISABLED | WN_STATE_FOCUS_VISIBLE |
                                 WN_STATE_FOCUS_WITHIN)) != 0) {
        wn_set_error("wn_view_set_state: unknown state 0x%X", (unsigned)state);
        return WN_ERR_INVALID_ARGUMENT;
    }
    unsigned mask = (unsigned)state;
    /* Derived, not host-settable: the core recomputes it from FOCUSED on every
     * focus, disable and tree change. Accepting it here would let a host leave
     * a stale 0x40 bit behind the next recompute. Fixtures use the internal
     * wn_core_force_state_mask hook instead. */
    if ((mask & WN_STATE_FOCUS_WITHIN) != 0) {
        wn_set_error("wn_view_set_state: WN_STATE_FOCUS_WITHIN (0x40) is derived "
                     "from WN_STATE_FOCUSED and cannot be set by the host");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (!wn_core_node_is_alive(view->core, node)) {
        wn_set_error("wn_view_set_state: node %d is not alive", node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if ((mask & WN_STATE_HOVER) != 0) {
        wn_core_set_state(view->core, node, WN_STATE_HOVER, enabled);
    }
    if ((mask & WN_STATE_PRESS) != 0) {
        wn_core_set_state(view->core, node, WN_STATE_PRESS, enabled);
    }
    if ((mask & WN_STATE_SELECTED) != 0) {
        wn_core_set_state(view->core, node, WN_STATE_SELECTED, enabled);
    }
    if ((mask & WN_STATE_FOCUSED) != 0) {
        wn_core_set_state(view->core, node, WN_STATE_FOCUSED, enabled);
    }
    if ((mask & WN_STATE_FOCUS_VISIBLE) != 0) {
        wn_core_set_state(view->core, node, WN_STATE_FOCUS_VISIBLE, enabled);
    }
    if ((mask & WN_STATE_DISABLED) != 0) {
        wn_core_set_state(view->core, node, WN_STATE_DISABLED, enabled);
    }
    view->geometry_dirty = 1;
    view->upload_dirty = 1;
    return WN_OK;
}

wn_status wn_view_set_state_handle(wn_view *view, wn_node_id node, uint32_t state,
                                   int enabled)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_state: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_state: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_state(view, index, (int)state, enabled);
}

uint32_t wn_view_get_state_handle(const wn_view *view, wn_node_id node)
{
    int index;
    if (view == NULL) {
        return 0;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        return 0;
    }
    return (uint32_t)wn_core_node_state(view->core, index);
}

wn_status wn_view_set_text(wn_view *view, const char *id, const char *text_utf8)
{
    int node;
    int result;
    wn_clear_error();
    if (view == NULL || id == NULL || text_utf8 == NULL) {
        wn_set_error("wn_view_set_text: view, id and text are required");
        return WN_ERR_INVALID_ARGUMENT;
    }
    node = wn_core_find_node(view->core, id);
    if (node < 0) {
        wn_set_error("wn_view_set_text: node '%s' not found", id);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (!wn_core_node_is_text(view->core, node)) {
        wn_set_error("wn_view_set_text: node '%s' is not a text node", id);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_text(view->core, node, text_utf8);
    if (result == 1) {
        wn_set_error("wn_view_set_text: '%s' cannot be rendered with the pre-shaped "
                     "glyphs of '%s' (runtime shaping is out of v0)", text_utf8, id);
        return WN_ERR_UNSUPPORTED;
    }
    if (result != 0) {
        wn_set_error("wn_view_set_text: invalid text node '%s'", id);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_class(wn_view *view, const char *id, const char *class_name,
                            int enabled)
{
    int node;
    int result;
    wn_clear_error();
    if (view == NULL || id == NULL || class_name == NULL || class_name[0] == '\0') {
        wn_set_error("wn_view_set_class: view, id and class_name are required");
        return WN_ERR_INVALID_ARGUMENT;
    }
    node = wn_core_find_node(view->core, id);
    if (node < 0) {
        wn_set_error("wn_view_set_class: node '%s' not found", id);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_class(view->core, node, class_name, enabled);
    if (result != 0) {
        wn_set_error("wn_view_set_class: cannot %s class '%s' on '%s'",
                     enabled ? "add" : "remove", class_name, id);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

/* ---------------------------------------------------- dynamic UI (ABI v3) */
/*
 * wn_node_id = (generation << 32) | (index + 1). The generation comes from the
 * arena slot, so a handle kept across a removal does not resolve once the slot
 * is reused. Both halves are required: 0 is WN_NODE_INVALID.
 */
wn_node_id wn_view_handle(const wn_view *view, int index)
{
    uint32_t generation;
    if (view == NULL || view->core == NULL || index < 0) {
        return WN_NODE_INVALID;
    }
    generation = wn_core_node_generation(view->core, index);
    if (generation == 0) {
        return WN_NODE_INVALID;
    }
    return ((wn_node_id)generation << 32) |
           (wn_node_id)(uint32_t)(index + 1);
}

int wn_view_resolve_handle(const wn_view *view, wn_node_id node)
{
    uint32_t generation;
    uint32_t index;
    if (view == NULL || view->core == NULL || node == WN_NODE_INVALID) {
        return -1;
    }
    index = (uint32_t)(node & 0xFFFFFFFFu);
    generation = (uint32_t)(node >> 32);
    if (index == 0 || index > (uint32_t)INT32_MAX || generation == 0) {
        return -1;
    }
    if (!wn_core_node_is_alive(view->core, (int)(index - 1))) {
        return -1;
    }
    if (wn_core_node_generation(view->core, (int)(index - 1)) != generation) {
        return -1;
    }
    return (int)(index - 1);
}

int view_node_index(const wn_view *view, wn_node_id node)
{
    return wn_view_resolve_handle(view, node);
}

wn_node_id view_node_handle(const wn_view *view, int index)
{
    return wn_view_handle(view, index);
}

wn_node_id wn_view_find(wn_view *view, const char *name)
{
    int node;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_app_find: view is NULL");
        return WN_NODE_INVALID;
    }
    if (name == NULL || name[0] == '\0') {
        wn_set_error("wn_app_find: name is NULL or empty");
        return WN_NODE_INVALID;
    }
    node = wn_core_find_node(view->core, name);
    if (node < 0) {
        wn_set_error("wn_app_find: node '%s' not found", name);
        return WN_NODE_INVALID;
    }
    return view_node_handle(view, node);
}

wn_node_id wn_view_root(wn_view *view)
{
    int i;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_app_root: view is NULL");
        return WN_NODE_INVALID;
    }
    for (i = 0; i < wn_core_node_count(view->core); ++i) {
        if (wn_core_node_is_alive(view->core, i) &&
            wn_core_node_parent(view->core, i) < 0) {
            return view_node_handle(view, i);
        }
    }
    wn_set_error("wn_app_root: the document has no root");
    return WN_NODE_INVALID;
}

int32_t wn_view_node_count(wn_view *view)
{
    if (view == NULL) {
        return 0;
    }
    return (int32_t)wn_core_live_node_count(view->core);
}

const wn_core *wn_view_core(const wn_view *view)
{
    return view != NULL ? view->core : NULL;
}

void wn_view_set_clipboard(wn_view *view, const wn_clipboard_ops *ops)
{
    if (view == NULL) {
        return;
    }
    /* NULL restores the desktop backend; the core never touches the clipboard,
     * so this changes no input semantics, only where the text lands. */
    view->clipboard = ops;
}

void wn_view_set_ime(wn_view *view, const wn_ime_ops *ops, void *context)
{
    if (view == NULL) {
        return;
    }
    /* Persist first: a later document replacement must install the same backend
     * on the new core (wn_view_replace_document). */
    view->ime_ops = ops;
    view->ime_context = context;
    if (view->core != NULL) {
        wn_core_set_ime(view->core, ops, context);
    }
}
