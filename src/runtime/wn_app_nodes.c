/*
 * wn_app_nodes.c - standalone per-node property setters.
 *
 * These are the ABI entry points that write one node: its text, image, box
 * geometry or override style. They moved out of wn_app.c unchanged so that the
 * host loop, lifecycle and media surface keep their own unit; every public
 * signature, error string and validation order is the same.
 */
#include "wn_app_internal.h"
#include "wn_internal.h"
#include "wn_view.h"

/* -------------------------------------------------------- node content */

wn_status wn_node_set_image(wn_app *app, wn_node_id node, const char *path)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_image: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_image(app->view, node, path);
}

wn_status wn_node_set_text(wn_app *app, wn_node_id node, const char *utf8)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_text: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_node_text(app->view, node, utf8);
}

wn_status wn_node_set_image_size(wn_app *app, wn_node_id node,
                                 float width, float height)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_image_size: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_image_size(app->view, node, width, height);
}

/* --------------------------------------------- layout overrides (ABI v7/v8) */

wn_status wn_node_set_size(wn_app *app, wn_node_id node,
                           float width, float height)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_size: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_size(app->view, node, width, height);
}

wn_status wn_node_set_size_pct(wn_app *app, wn_node_id node,
                               float width_pct, float height_pct)
{
    wn_core *core;
    int index;
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_size_pct: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = wn_app_node_index(app, node);
    if (index < 0) {
        wn_set_error("wn_node_set_size_pct: invalid node handle %llu",
                     (unsigned long long)node);
        return WN_ERR_INVALID_ARGUMENT;
    }
    core = (wn_core *)wn_view_core(app->view);
    if (core == NULL ||
        wn_core_set_size_pct(core, index, width_pct, height_pct) != 0) {
        wn_set_error("wn_node_set_size_pct: invalid percentage %.2f%%x%.2f%%",
                     (double)width_pct, (double)height_pct);
        return WN_ERR_INVALID_ARGUMENT;
    }
    return WN_OK;
}

wn_status wn_node_set_position(wn_app *app, wn_node_id node, float x, float y)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_position: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_position(app->view, node, x, y);
}

/* ------------------------------------------------ style overrides (ABI v7) */

wn_status wn_node_set_color(wn_app *app, wn_node_id node, uint32_t argb)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_color: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_color(app->view, node, argb);
}

wn_status wn_node_set_background(wn_app *app, wn_node_id node, uint32_t argb)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_background: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_background(app->view, node, argb);
}

wn_status wn_node_set_font_family(wn_app *app, wn_node_id node,
                                  const char *family)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_font_family: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_font_family(app->view, node, family);
}

wn_status wn_node_set_font_size(wn_app *app, wn_node_id node, float size)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_font_size: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_font_size(app->view, node, size);
}

wn_status wn_node_set_font_weight(wn_app *app, wn_node_id node, int weight)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_set_font_weight: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_font_weight(app->view, node, weight);
}

wn_status wn_node_reset_style(wn_app *app, wn_node_id node, uint32_t fields)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_reset_style: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_reset_style(app->view, node, fields);
}
