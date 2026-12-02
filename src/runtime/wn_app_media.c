/*
 * wn_app_media.c - standalone app forwards for the wn_node_media_* ABI.
 *
 * The transport calls (open/play/pause/seek/volume/mute/loop/source/state)
 * and the E7b subtitle surface are the public ABI; this unit maps them to the
 * embedded view, which owns the session, the parsed sidecars, the selection
 * and the delay. Kept out of wn_app.c so that file stays inside its reviewed
 * file-size ceiling.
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

/* ------------------------------------------- transport (wn_node_media_*) */

#define APP_MEDIA_FORWARD(name, view_name)                                  \
    wn_status name(wn_app *app, wn_node_id node)                            \
    {                                                                       \
        wn_clear_error();                                                   \
        if (app == NULL || app->view == NULL) {                             \
            wn_set_error(#name ": app is NULL");                            \
            return WN_ERR_INVALID_ARGUMENT;                                 \
        }                                                                   \
        return view_name(app->view, node);                                  \
    }

APP_MEDIA_FORWARD(wn_node_media_open, wn_view_media_open)
APP_MEDIA_FORWARD(wn_node_media_play, wn_view_media_play)
APP_MEDIA_FORWARD(wn_node_media_pause, wn_view_media_pause)

#undef APP_MEDIA_FORWARD

wn_status wn_node_media_seek(wn_app *app, wn_node_id node,
                             int64_t position_us)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_seek: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_seek(app->view, node, position_us);
}

wn_status wn_node_media_set_volume(wn_app *app, wn_node_id node, float gain)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_set_volume: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_set_volume(app->view, node, gain);
}

wn_status wn_node_media_set_muted(wn_app *app, wn_node_id node, int muted)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_set_muted: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_set_muted(app->view, node, muted);
}

wn_status wn_node_media_set_loop(wn_app *app, wn_node_id node, int loop)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_set_loop: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_set_loop(app->view, node, loop);
}

wn_status wn_node_media_set_source(wn_app *app, wn_node_id node,
                                   const char *path_utf8)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_set_source: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_set_source(app->view, node, path_utf8);
}

wn_status wn_node_media_get_state(wn_app *app, wn_node_id node,
                                  wn_media_state_info *out)
{
    wn_clear_error();
    if (app == NULL || app->view == NULL) {
        wn_set_error("wn_node_media_get_state: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_media_get_state(app->view, node, out);
}
