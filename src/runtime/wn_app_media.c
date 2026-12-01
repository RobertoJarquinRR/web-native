/*
 * wn_app_media.c - standalone app forwards for the E7b subtitle surface.
 *
 * wn_node_media_* is the public ABI; this unit maps it to the embedded view,
 * which owns the parsed sidecars, the selection and the delay. Kept out of
 * wn_app.c so that file stays inside its reviewed file-size ceiling.
 */
#include "webnative.h"
#include "wn_app_internal.h"
#include "wn_internal.h"
#include "wn_view.h"

wn_status wn_node_media_add_subtitle(wn_app *app, wn_node_id node,
                                     const char *path_utf8, const char *lang,
                                     const char *label, int is_default)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_add_subtitle: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_add_subtitle(app->view, node, path_utf8, lang, label,
                                      is_default);
}

wn_status wn_node_media_clear_subtitles(wn_app *app, wn_node_id node)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_clear_subtitles: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_clear_subtitles(app->view, node);
}

int wn_node_media_subtitle_count(wn_app *app, wn_node_id node)
{
    if (app == NULL || app->view == NULL) {
        return -1;
    }
    return wn_view_media_subtitle_count(app->view, node);
}

wn_status wn_node_media_select_subtitle(wn_app *app, wn_node_id node,
                                        int32_t stream_index)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_select_subtitle: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_select_subtitle(app->view, node, (int)stream_index);
}

int wn_node_media_subtitle_selected(wn_app *app, wn_node_id node)
{
    if (app == NULL || app->view == NULL) {
        return -2;
    }
    return wn_view_media_subtitle_selected(app->view, node);
}

wn_status wn_node_media_set_subtitle_delay(wn_app *app, wn_node_id node,
                                           int32_t delay_ms)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_set_subtitle_delay: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_set_subtitle_delay(app->view, node, delay_ms);
}
