/*
 * node.c - per-handle node property surface of the embedded view.
 *
 * Visibility, image and text replacement, tree mutation, geometry, the style
 * overrides and the read-only node queries. Every entry resolves the opaque
 * handle through view_node_index() before touching the core.
 */

#include "view_internal.h"


wn_status wn_view_set_visible(wn_view *view, wn_node_id node, int visible)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_visible: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_visible: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (wn_core_set_visible(view->core, index, visible) != 0) {
        wn_set_error("wn_node_set_visible: node handle %llu is not alive",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_image(wn_view *view, wn_node_id node, const char *path)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_image: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_image: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (path == NULL || path[0] == '\0') {
        wn_set_error("wn_node_set_image: path is NULL or empty");
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_image(view->core, index, path);
    if (result == 1) {
        wn_set_error("wn_node_set_image: node handle %llu is not an image node",
                     (unsigned long long)node);
        return WN_ERR_UNSUPPORTED;
    }
    if (result == -2) {
        wn_set_error("wn_node_set_image: out of memory copying '%s'", path);
        return WN_ERR_OUT_OF_MEMORY;
    }
    if (result != 0) {
        wn_set_error("wn_node_set_image: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_node_text(wn_view *view, wn_node_id node, const char *utf8)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_text: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_text: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (utf8 == NULL) {
        wn_set_error("wn_node_set_text: utf8 is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (!wn_core_node_is_text(view->core, index)) {
        wn_set_error("wn_node_set_text: node handle %llu is not a text node",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_text(view->core, index, utf8);
    if (result == 1) {
        wn_set_error("wn_node_set_text: '%s' cannot be rendered with the pre-shaped "
                     "glyphs of node %llu (runtime shaping is out of v0)",
                     utf8, (unsigned long long)node);
        return WN_ERR_UNSUPPORTED;
    }
    if (result != 0) {
        wn_set_error("wn_node_set_text: invalid text node %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_node_id wn_view_clone(wn_view *view, wn_node_id template_node, wn_node_id parent)
{
    int template_index;
    int parent_index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_clone: view is NULL");
        return WN_NODE_INVALID;
    }
    template_index = view_node_index(view, template_node);
    if (template_index < 0) {
        wn_set_error("wn_node_clone: invalid template handle %llu",
                     (unsigned long long)template_node);
        return WN_NODE_INVALID;
    }
    parent_index = view_node_index(view, parent);
    if (parent_index < 0) {
        wn_set_error("wn_node_clone: invalid parent handle %llu",
                     (unsigned long long)parent);
        return WN_NODE_INVALID;
    }
    result = wn_core_clone(view->core, template_index, parent_index);
    if (result == -2) {
        wn_set_error("wn_node_clone: cannot grow the node arena (%d slots)",
                     wn_core_node_count(view->core));
        return WN_NODE_INVALID;
    }
    if (result < 0) {
        wn_set_error("wn_node_clone: cannot clone handle %llu under %llu",
                     (unsigned long long)template_node,
                     (unsigned long long)parent);
        return WN_NODE_INVALID;
    }
    view_mark_geometry(view);
    return view_node_handle(view, result);
}

wn_status wn_view_remove(wn_view *view, wn_node_id node)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_remove: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_remove: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_remove(view->core, index);
    if (result == -2) {
        wn_set_error("wn_node_remove: out of memory");
        return WN_ERR_OUT_OF_MEMORY;
    }
    if (result != 0) {
        wn_set_error("wn_node_remove: cannot remove handle %llu (root or invalid)",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_clear_children(wn_view *view, wn_node_id node)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_clear_children: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_clear_children: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_clear_children(view->core, index);
    if (result != 0) {
        wn_set_error("wn_node_clear_children: cannot clear handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_append(wn_view *view, wn_node_id parent, wn_node_id child)
{
    int parent_index;
    int child_index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_append: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    parent_index = view_node_index(view, parent);
    if (parent_index < 0) {
        wn_set_error("wn_node_append: invalid parent handle %llu",
                     (unsigned long long)parent);
        return WN_ERR_INVALID_ARGUMENT;
    }
    child_index = view_node_index(view, child);
    if (child_index < 0) {
        wn_set_error("wn_node_append: invalid child handle %llu",
                     (unsigned long long)child);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (wn_core_append(view->core, parent_index, child_index) != 0) {
        wn_set_error("wn_node_append: cannot append handle %llu to %llu "
                     "(root, self or cycle)",
                     (unsigned long long)child, (unsigned long long)parent);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

/* ---------------------------------------------------- node reads (ABI v6) */

const char *wn_view_get_text(wn_view *view, wn_node_id node)
{
    int index;
    const char *text;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_get_text: view is NULL");
        return NULL;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_get_text: invalid node handle %llu",
                     (unsigned long long)node);
        return NULL;
    }
    text = wn_core_node_text(view->core, index);
    if (text == NULL) {
        wn_set_error("wn_node_get_text: node handle %llu has no text",
                     (unsigned long long)node);
        return NULL;
    }
    wn_free_(view->text_scratch);
    view->text_scratch = wn_strdup_(text);
    if (view->text_scratch == NULL) {
        wn_set_error("wn_node_get_text: out of memory");
        return NULL;
    }
    return view->text_scratch;
}

wn_status wn_view_get_rect(wn_view *view, wn_node_id node, wn_rect *out)
{
    int index;
    wn_clear_error();
    if (view == NULL || out == NULL) {
        wn_set_error("wn_node_get_rect: view and out are required");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_get_rect: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (wn_core_node_rect(view->core, index, out) != 0) {
        wn_set_error("wn_node_get_rect: cannot lay out node %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    return WN_OK;
}

wn_status wn_view_scroll_into_view(wn_view *view, wn_node_id node, float margin)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_scroll_into_view: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_scroll_into_view: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (wn_core_scroll_node_into_view(view->core, index, margin) != 0) {
        wn_set_error("wn_node_scroll_into_view: cannot scroll node %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_image_size(wn_view *view, wn_node_id node,
                                 float width, float height)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_image_size: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_image_size: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_image_size(view->core, index, width, height);
    if (result == 1) {
        wn_set_error("wn_node_set_image_size: node handle %llu is not an image node",
                     (unsigned long long)node);
        return WN_ERR_UNSUPPORTED;
    }
    if (result != 0) {
        wn_set_error("wn_node_set_image_size: invalid size %.2fx%.2f",
                     (double)width, (double)height);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_size(wn_view *view, wn_node_id node,
                           float width, float height)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_size: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_size: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (wn_core_set_size(view->core, index, width, height) != 0) {
        wn_set_error("wn_node_set_size: invalid size %.2fx%.2f",
                     (double)width, (double)height);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_position(wn_view *view, wn_node_id node, float x, float y)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_position: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_position: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_position(view->core, index, x, y);
    if (result == 1) {
        wn_set_error("wn_node_set_position: node handle %llu is not positioned",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (result != 0) {
        wn_set_error("wn_node_set_position: invalid offset %.2f,%.2f",
                     (double)x, (double)y);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_mark_geometry(view);
    return WN_OK;
}

/* ------------------------------------------------ style overrides (ABI v7) */

static wn_status view_style_status(int result, const char *call, wn_node_id node)
{
    if (result == -2) {
        wn_set_error("%s: out of memory for node %llu", call,
                     (unsigned long long)node);
        return WN_ERR_OUT_OF_MEMORY;
    }
    wn_set_error("%s: invalid node or value for handle %llu", call,
                 (unsigned long long)node);
    return WN_ERR_INVALID_ARGUMENT;
}

wn_status wn_view_set_color(wn_view *view, wn_node_id node, uint32_t argb)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_color: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0 || wn_core_set_color(view->core, index, argb) != 0) {
        return view_style_status(-1, "wn_node_set_color", node);
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_background(wn_view *view, wn_node_id node, uint32_t argb)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_background: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0 || wn_core_set_background(view->core, index, argb) != 0) {
        return view_style_status(-1, "wn_node_set_background", node);
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_font_family(wn_view *view, wn_node_id node,
                                  const char *family)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_font_family: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        return view_style_status(-1, "wn_node_set_font_family", node);
    }
    result = wn_core_set_font_family(view->core, index, family);
    if (result != 0) {
        return view_style_status(result, "wn_node_set_font_family", node);
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_font_size(wn_view *view, wn_node_id node, float size)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_font_size: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        return view_style_status(-1, "wn_node_set_font_size", node);
    }
    result = wn_core_set_font_size(view->core, index, size);
    if (result != 0) {
        return view_style_status(result, "wn_node_set_font_size", node);
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_font_weight(wn_view *view, wn_node_id node, int weight)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_font_weight: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        return view_style_status(-1, "wn_node_set_font_weight", node);
    }
    result = wn_core_set_font_weight(view->core, index, weight);
    if (result != 0) {
        return view_style_status(result, "wn_node_set_font_weight", node);
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_reset_style(wn_view *view, wn_node_id node, uint32_t fields)
{
    int index;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_reset_style: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_node_index(view, node);
    if (index < 0 ||
        wn_core_reset_style(view->core, index, (unsigned int)fields) != 0) {
        return view_style_status(-1, "wn_node_reset_style", node);
    }
    view_mark_geometry(view);
    return WN_OK;
}

wn_status wn_view_set_font_family_tree(wn_view *view, const char *family,
                                       int recursive)
{
    int root = -1;
    int i;
    int result;
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_app_set_font_family: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < wn_core_node_count(view->core); ++i) {
        if (wn_core_node_is_alive(view->core, i) &&
            wn_core_node_parent(view->core, i) < 0) {
            root = i;
            break;
        }
    }
    if (root < 0) {
        wn_set_error("wn_app_set_font_family: the document has no root");
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_font_family_tree(view->core, root, family, recursive);
    if (result != 0) {
        return view_style_status(result, "wn_app_set_font_family",
                                 WN_NODE_INVALID);
    }
    view_mark_geometry(view);
    return WN_OK;
}
