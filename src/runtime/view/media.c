/*
 * media.c - compiled provider chain and the per-node media glue of the view.
 *
 * The view mirrors explicit provider registrations so a document replacement
 * keeps them, installs the backend video sink and the injected clock on every
 * core it owns, drains typed media events on the UI thread and forwards the
 * wn_view_media_* transport surface to the core.
 */

#include <stdlib.h>
#include <string.h>

#include "media/media_subtitles.h"
#include "media_composition.h"

#include "view_internal.h"


static int view_media_provider_find(const wn_view *view,
                                    const wn_media_provider_ops *ops,
                                    void *context)
{
    int i;
    for (i = 0; i < view->media_provider_count; ++i) {
        if (view->media_providers[i].ops == ops &&
            view->media_providers[i].context == context) {
            return i;
        }
    }
    return -1;
}

static int view_media_provider_remember(wn_view *view,
                                        const wn_media_provider_ops *ops,
                                        void *context, int32_t priority)
{
    int capacity;
    if (view_media_provider_find(view, ops, context) >= 0) {
        return 0;
    }
    if (view->media_provider_count == view->media_provider_capacity) {
        void *grown;
        capacity = view->media_provider_capacity > 0
                       ? view->media_provider_capacity * 2
                       : 4;
        grown = realloc(view->media_providers,
                        (size_t)capacity * sizeof(*view->media_providers));
        if (grown == NULL) {
            return -1;
        }
        view->media_providers = grown;
        view->media_provider_capacity = capacity;
    }
    view->media_providers[view->media_provider_count].ops = ops;
    view->media_providers[view->media_provider_count].context = context;
    view->media_providers[view->media_provider_count].priority = priority;
    view->media_provider_count += 1;
    return 0;
}

static void view_media_provider_forget(wn_view *view,
                                       const wn_media_provider_ops *ops,
                                       void *context)
{
    int index = view_media_provider_find(view, ops, context);
    if (index >= 0) {
        view->media_providers[index] =
            view->media_providers[view->media_provider_count - 1];
        view->media_provider_count -= 1;
    }
}

void view_media_provider_restore(wn_view *view)
{
    int i;
    if (view == NULL || view->core == NULL) {
        return;
    }
    for (i = 0; i < view->media_provider_count; ++i) {
        (void)wn_core_register_media_provider(
            view->core, view->media_providers[i].ops,
            view->media_providers[i].context,
            view->media_providers[i].priority);
    }
}

/* Installs the backend video sink and the (optionally injected) media clock on
 * a core. The sink context is the renderer: only the UI thread touches it. */
void view_install_media(wn_view *view, wn_core *core)
{
    const wn_video_sink_ops *sink = NULL;
    if (view == NULL || core == NULL) {
        return;
    }
    if (view->ops != NULL && view->renderer != NULL &&
        view->ops->video_sink != NULL) {
        sink = view->ops->video_sink(view->renderer);
    }
    wn_core_set_media_sink(core, sink,
                           sink != NULL ? view->renderer : NULL);
    wn_core_set_media_clock(core, view->media_now_us, view->media_now_context);
    (void)wn_media_composition_apply(core);
}

/* ABI v8: drain queued media events on the UI thread. The callback may destroy
 * the view, so it runs inside the same dispatch guard as wn_view_event(). */
void view_flush_media_events(wn_view *view)
{
    int node;
    int type;
    int state;
    int error;
    int64_t position_us;
    int64_t duration_us;
    const char *detail;
    while (view != NULL && view->core != NULL &&
           wn_core_media_take_event(view->core, &node, &type, &state, &error,
                                    &position_us, &duration_us, &detail)) {
        wn_media_event event;
        wn_media_event_cb callback = view->media_callback;
        void *userdata = view->media_userdata;
        if (callback == NULL) {
            continue; /* no consumer: discard instead of growing the ring */
        }
        memset(&event, 0, sizeof(event));
        event.struct_size = (uint32_t)sizeof(event);
        event.type = (uint32_t)type;
        event.node = wn_view_handle(view, node);
        event.state = state;
        event.error = error;
        event.position_us = position_us;
        event.duration_us = duration_us;
        event.detail = detail;
        view->dispatch_depth += 1;
        callback(userdata, &event);
        view->dispatch_depth -= 1;
        if (view->dispatch_depth == 0 && view->destroy_pending) {
            view_free(view);
            return;
        }
        if (view->dispatch_destroyed) {
            return;
        }
    }
}

/* ---------------------------------------------------------- media (v8) */

static int view_media_index(wn_view *view, wn_node_id node, const char *label)
{
    int index;
    if (view == NULL || view->core == NULL) {
        wn_set_error("%s: view is NULL", label);
        return -1;
    }
    index = view_node_index(view, node);
    if (index < 0) {
        wn_set_error("%s: node handle is not alive", label);
        return -1;
    }
    if (!wn_core_node_is_video(view->core, index)) {
        wn_set_error("%s: node is not a video node", label);
        return -2;
    }
    return index;
}

static wn_status view_media_status(int result, const char *label)
{
    if (result == 0) {
        return WN_OK;
    }
    if (result == -2) {
        return WN_ERR_STATE;
    }
    if (result == -1) {
        wn_set_error("%s: invalid node or value", label);
    }
    return WN_ERR_INVALID_ARGUMENT;
}

wn_status wn_view_register_media_provider(wn_view *view,
        const wn_media_provider_ops *ops, void *context, int32_t priority)
{
    int result;
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_view_register_media_provider: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_register_media_provider(view->core, ops, context, priority);
    if (result == -2) {
        return WN_ERR_OUT_OF_MEMORY;
    }
    if (result != 0) {
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (view_media_provider_remember(view, ops, context, priority) != 0) {
        (void)wn_core_unregister_media_provider(view->core, ops, context);
        return WN_ERR_OUT_OF_MEMORY;
    }
    return WN_OK;
}

wn_status wn_view_unregister_media_provider(wn_view *view,
        const wn_media_provider_ops *ops, void *context)
{
    int result;
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_view_unregister_media_provider: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_unregister_media_provider(view->core, ops, context);
    if (result == 1) {
        wn_set_error("wn_view_unregister_media_provider: provider is not "
                     "registered");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (result != 0) {
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_media_provider_forget(view, ops, context);
    return WN_OK;
}

wn_status wn_view_load_media_provider(wn_view *view, const char *dll_path)
{
    int result;
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_view_load_media_provider: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_load_media_provider(view->core, dll_path);
    if (result != 0) {
        return WN_ERR_IO;
    }
    /* Mirror the plugin so a document replacement keeps it. */
    {
        int count = wn_core_media_provider_count(view->core);
        int i;
        for (i = 0; i < count; ++i) {
            const wn_media_provider_ops *ops;
            void *context = NULL;
            int32_t priority = 0;
            if (wn_core_media_provider_is_null(view->core, i)) {
                break;
            }
            ops = wn_core_media_provider_at(view->core, i, &context, &priority);
            if (ops != NULL &&
                view_media_provider_find(view, ops, context) < 0) {
                if (view_media_provider_remember(view, ops, context, priority) !=
                    0) {
                    return WN_ERR_OUT_OF_MEMORY;
                }
            }
        }
    }
    return WN_OK;
}

wn_status wn_view_on_media_event(wn_view *view, wn_media_event_cb cb,
                                 void *userdata)
{
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_view_on_media_event: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    view->media_callback = cb;
    view->media_userdata = userdata;
    return WN_OK;
}

wn_status wn_view_media_open(wn_view *view, wn_node_id node)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_open");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return view_media_status(wn_core_media_open(view->core, index),
                             "wn_node_media_open");
}

wn_status wn_view_media_play(wn_view *view, wn_node_id node)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_play");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return view_media_status(wn_core_media_play(view->core, index),
                             "wn_node_media_play");
}

wn_status wn_view_media_pause(wn_view *view, wn_node_id node)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_pause");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return view_media_status(wn_core_media_pause(view->core, index),
                             "wn_node_media_pause");
}

wn_status wn_view_media_seek(wn_view *view, wn_node_id node,
                             int64_t position_us)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_seek");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return view_media_status(wn_core_media_seek(view->core, index, position_us),
                             "wn_node_media_seek");
}

wn_status wn_view_media_set_volume(wn_view *view, wn_node_id node, float gain)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_set_volume");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return view_media_status(wn_core_media_set_volume(view->core, index, gain),
                             "wn_node_media_set_volume");
}

wn_status wn_view_media_set_muted(wn_view *view, wn_node_id node, int muted)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_set_muted");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return view_media_status(wn_core_media_set_muted(view->core, index, muted),
                             "wn_node_media_set_muted");
}

wn_status wn_view_media_set_loop(wn_view *view, wn_node_id node, int loop)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_set_loop");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return view_media_status(wn_core_media_set_loop(view->core, index, loop),
                             "wn_node_media_set_loop");
}

wn_status wn_view_media_set_source(wn_view *view, wn_node_id node,
                                   const char *path_utf8)
{
    int index;
    int result;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_set_source");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_media_set_source(view->core, index, path_utf8);
    if (result == -2) {
        return WN_ERR_OUT_OF_MEMORY;
    }
    return view_media_status(result, "wn_node_media_set_source");
}

wn_status wn_view_media_get_state(wn_view *view, wn_node_id node,
                                  wn_media_state_info *out)
{
    int index;
    wn_clear_error();
    if (out == NULL) {
        wn_set_error("wn_node_media_get_state: out is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = view_media_index(view, node, "wn_node_media_get_state");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    return wn_core_media_get_state(view->core, index, out) == 0
               ? WN_OK
               : WN_ERR_INVALID_ARGUMENT;
}

/* ------------------------------------------------- E7b subtitle sidecars */

static wn_status view_subtitle_load_status(wn_subtitle_load_status status)
{
    switch (status) {
    case WN_SUBTITLE_LOAD_OK:
        return WN_OK;
    case WN_SUBTITLE_LOAD_INVALID:
        return WN_ERR_INVALID_ARGUMENT;
    case WN_SUBTITLE_LOAD_IO:
        return WN_ERR_IO;
    case WN_SUBTITLE_LOAD_PARSE:
        return WN_ERR_PARSE;
    case WN_SUBTITLE_LOAD_MEMORY:
        return WN_ERR_OUT_OF_MEMORY;
    default:
        return WN_ERR_INTERNAL;
    }
}

wn_status wn_view_media_add_subtitle(wn_view *view, wn_node_id node,
                                     const char *path_utf8, const char *lang,
                                     const char *label, int is_default)
{
    wn_subtitles *parsed = NULL;
    wn_subtitle_load_status load;
    int index;
    int result;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_add_subtitle");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        wn_set_error("wn_node_media_add_subtitle: path is empty");
        return WN_ERR_INVALID_ARGUMENT;
    }
    load = wn_subtitles_load_file_ex(path_utf8, &parsed);
    if (load != WN_SUBTITLE_LOAD_OK) {
        return view_subtitle_load_status(load);
    }
    result = view_subtitles_add(view, index, parsed, lang, label, is_default);
    if (result != 0) {
        wn_subtitles_free(parsed);
        if (result == -2) {
            wn_set_error("wn_node_media_add_subtitle: out of memory");
            return WN_ERR_OUT_OF_MEMORY;
        }
        wn_set_error("wn_node_media_add_subtitle: the node has the maximum of "
                     "%d subtitle tracks", WN_SUBTITLE_MAX_TRACKS);
        return WN_ERR_STATE;
    }
    return WN_OK;
}

wn_status wn_view_media_clear_subtitles(wn_view *view, wn_node_id node)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_clear_subtitles");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    view_subtitles_clear(view, index);
    return WN_OK;
}

int wn_view_media_subtitle_count(wn_view *view, wn_node_id node)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_subtitle_count");
    if (index < 0) {
        return -1;
    }
    return view_subtitles_count(view, index);
}

wn_status wn_view_media_select_subtitle(wn_view *view, wn_node_id node,
                                        int index_value)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_select_subtitle");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    if (view_subtitles_select(view, index, index_value) != 0) {
        wn_set_error("wn_node_media_select_subtitle: index %d is out of range "
                     "(-1 turns subtitles off)", index_value);
        return WN_ERR_INVALID_ARGUMENT;
    }
    return WN_OK;
}

int wn_view_media_subtitle_selected(wn_view *view, wn_node_id node)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_subtitle_selected");
    if (index < 0) {
        return -2;
    }
    return view_subtitles_selected(view, index);
}

wn_status wn_view_media_set_subtitle_delay(wn_view *view, wn_node_id node,
                                           int32_t delay_ms)
{
    int index;
    wn_clear_error();
    index = view_media_index(view, node, "wn_node_media_set_subtitle_delay");
    if (index < 0) {
        return index == -2 ? WN_ERR_UNSUPPORTED : WN_ERR_INVALID_ARGUMENT;
    }
    if (view_subtitles_set_delay(view, index,
                                 WN_SUBTITLE_MS_TO_US(delay_ms)) != 0) {
        wn_set_error("wn_node_media_set_subtitle_delay: out of memory");
        return WN_ERR_OUT_OF_MEMORY;
    }
    return WN_OK;
}

void wn_view_on_subtitle_change(wn_view *view, wn_subtitle_change_cb cb,
                                void *userdata)
{
    if (view == NULL) {
        return;
    }
    view->subtitle_callback = cb;
    view->subtitle_userdata = userdata;
}

wn_status wn_view_tick(wn_view *view)
{
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_view_tick: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    wn_core_mark_dirty(view->core);
    view->geometry_dirty = 1;
    wn_core_media_tick(view->core);
    /* E7b: the tick is also a resolve point, so a host that only ticks still
     * receives cue changes and the next render paints the right block. */
    view_subtitles_refresh(view);
    view_flush_media_events(view);
    return WN_OK;
}

void wn_view_set_media_clock(wn_view *view, int64_t (*now_us)(void *context),
                             void *context)
{
    if (view == NULL) {
        return;
    }
    view->media_now_us = now_us;
    view->media_now_context = context;
    if (view->core != NULL) {
        wn_core_set_media_clock(view->core, now_us, context);
    }
}
