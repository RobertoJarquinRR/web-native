/*
 * media_core.c - the core-facing media API.
 *
 * Everything the core calls lives here: the per-node queries, the provider
 * registry passthrough, the typed event ring, the transport
 * (open/play/pause/seek/close), the E5a2 one-shot snapshot and the accessors
 * the session engine uses instead of the core internals. The session modules
 * in media/session/ hold the state machine, the worker, the clock and the
 * frame path; this translation unit is the only media file that includes
 * core/wn_core_internal.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "media/audio/audio_internal.h"
#include "media/session/session_internal.h"
#include "wn_internal.h"
#include "wn_media.h"
#include "wn_media_session.h"

#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
#  include "media_mf.h"
#endif

/* ------------------------------------------------------- node queries */

int wn_core_node_is_video(const wn_core *core, int node)
{
    return core != NULL && wn_core_node_is_alive(core, node) &&
           core->nodes[node].kind == R2_NODE_VIDEO;
}

const char *wn_core_node_media_src(const wn_core *core, int node)
{
    if (!wn_core_node_is_video(core, node)) {
        return NULL;
    }
    if (core->media[node].source_override != NULL) {
        return core->media[node].source_override;
    }
    return core->nodes[node].media_src;
}

const char *wn_core_node_media_poster(const wn_core *core, int node)
{
    if (!wn_core_node_is_video(core, node)) {
        return NULL;
    }
    return core->nodes[node].media_poster;
}

/* -------------------------------------------------------------- config */

void wn_core_set_media_sink(wn_core *core, const wn_video_sink_ops *ops,
                            void *context)
{
    if (core == NULL) {
        return;
    }
    core->media_sink = ops;
    core->media_sink_context = context;
}

/* -------------------------------------------------------- core accessors */

/* The session engine (media/session/*.c) never includes the core internals:
 * these accessors are its only door to struct wn_core, and this translation
 * unit is the one media file that keeps the known core_internal edge listed in
 * tools/quality/boundary-exceptions.txt. */

int wn_media_core_node_count(const wn_core *core)
{
    return core != NULL ? core->node_count : 0;
}

WnMediaNode *wn_media_core_media(wn_core *core, int node)
{
    if (core == NULL || core->media == NULL) {
        return NULL;
    }
    return &core->media[node];
}

const WnMediaNode *wn_media_core_media_const(const wn_core *core, int node)
{
    if (core == NULL || core->media == NULL) {
        return NULL;
    }
    return &core->media[node];
}

int wn_media_core_autoplay(const wn_core *core, int node)
{
    if (core == NULL || core->nodes == NULL) {
        return 0;
    }
    return (core->nodes[node].media_flags & WN_MEDIA_FLAG_AUTOPLAY) != 0u;
}

int wn_media_core_preload_auto(const wn_core *core, int node)
{
    if (core == NULL || core->nodes == NULL) {
        return 0;
    }
    return core->nodes[node].media_preload == WN_MEDIA_PRELOAD_AUTO;
}

int wn_media_core_preload_metadata(const wn_core *core, int node)
{
    if (core == NULL || core->nodes == NULL) {
        return 0;
    }
    return core->nodes[node].media_preload >= WN_MEDIA_PRELOAD_METADATA;
}

const wn_video_sink_ops *wn_media_core_sink(const wn_core *core)
{
    return core != NULL ? core->media_sink : NULL;
}

void *wn_media_core_sink_context(const wn_core *core)
{
    return core != NULL ? core->media_sink_context : NULL;
}

const wn_audio_backend *wn_media_core_audio_backend(const wn_core *core)
{
    return core != NULL ? core->media_audio_backend : NULL;
}

void wn_media_core_set_audio_backend(wn_core *core,
                                     const wn_audio_backend *backend)
{
    if (core != NULL) {
        core->media_audio_backend = backend;
    }
}

int wn_media_core_threads(const wn_core *core)
{
    return core != NULL ? core->media_threads : 0;
}

void wn_media_core_set_threads(wn_core *core, int enabled)
{
    if (core != NULL) {
        core->media_threads = enabled ? 1 : 0;
    }
}

int wn_media_core_thread_leaks(const wn_core *core)
{
    return core != NULL ? core->media_thread_leaks : 0;
}

void wn_media_core_add_thread_leak(wn_core *core)
{
    if (core != NULL) {
        core->media_thread_leaks += 1;
    }
}

void wn_core_set_display_period(wn_core *core, int64_t period_us)
{
    if (core != NULL && period_us > 0) {
        core->display_period_us = period_us;
    }
}

int64_t wn_core_display_period(const wn_core *core)
{
    return core != NULL ? core->display_period_us : 0;
}

void wn_media_core_dirty(wn_core *core)
{
    if (core != NULL) {
        core->dirty = 1;
    }
}

/* The frame path: a new frame is available or the sink still needs its current
 * one. The display list only has to swap the batch texture id, so this never
 * invalidates the geometry. */
void wn_media_core_want_frame(wn_core *core)
{
    if (core != NULL) {
        core->media_dirty = 1;
    }
}

void wn_media_core_need_layout(wn_core *core)
{
    if (core != NULL) {
        core->needs_layout = 1;
    }
}

void wn_media_core_clock(const wn_core *core, int64_t (**now_us)(void *),
                         void **context)
{
    if (now_us != NULL) {
        *now_us = core != NULL ? core->media_now_us : NULL;
    }
    if (context != NULL) {
        *context = core != NULL ? core->media_now_context : NULL;
    }
}

void wn_media_core_set_clock(wn_core *core, int64_t (*now_us)(void *),
                             void *context)
{
    if (core == NULL) {
        return;
    }
    core->media_now_us = now_us;
    core->media_now_context = context;
}

/* --------------------------------------------------------- event ring */

void wn_media_event_push(wn_core *core, int node, int type, int state,
                         int error, int64_t position_us, int64_t duration_us,
                         const char *detail)
{
    WnMediaPendingEvent *slot;
    int index;
    if (core == NULL) {
        return;
    }
    if (core->media_event_count == WN_MEDIA_EVENT_QUEUE) {
        /* Drop the oldest, matching the event-ring policy in the contract. */
        core->media_event_head =
            (core->media_event_head + 1) % WN_MEDIA_EVENT_QUEUE;
        core->media_event_count -= 1;
    }
    index = core->media_event_tail;
    slot = &core->media_events[index];
    memset(slot, 0, sizeof(*slot));
    slot->node = node;
    slot->type = type;
    slot->state = state;
    slot->error = error;
    slot->position_us = position_us;
    slot->duration_us = duration_us;
    if (detail != NULL) {
        snprintf(slot->detail, sizeof(slot->detail), "%s", detail);
    }
    core->media_event_tail = (index + 1) % WN_MEDIA_EVENT_QUEUE;
    core->media_event_count += 1;
}

int wn_core_media_take_event(wn_core *core, int *node_index, int *type,
                             int *state, int *error, int64_t *position_us,
                             int64_t *duration_us, const char **detail)
{
    WnMediaPendingEvent *slot;
    int index;
    if (core == NULL || core->media_event_count == 0) {
        return 0;
    }
    index = core->media_event_head;
    slot = &core->media_events[index];
    if (node_index != NULL) {
        *node_index = slot->node;
    }
    if (type != NULL) {
        *type = slot->type;
    }
    if (state != NULL) {
        *state = slot->state;
    }
    if (error != NULL) {
        *error = slot->error;
    }
    if (position_us != NULL) {
        *position_us = slot->position_us;
    }
    if (duration_us != NULL) {
        *duration_us = slot->duration_us;
    }
    if (detail != NULL) {
        *detail = slot->detail;
    }
    core->media_event_head = (index + 1) % WN_MEDIA_EVENT_QUEUE;
    core->media_event_count -= 1;
    return 1;
}

/* Drops the events still queued for one node. A closed/source-replaced session
 * must not deliver a stale PROGRESS or FIRST_FRAME after close (§3.8). */
void wn_media_event_purge(wn_core *core, int node)
{
    WnMediaPendingEvent kept[WN_MEDIA_EVENT_QUEUE];
    int count = 0;
    int i;
    if (core == NULL || core->media_event_count == 0) {
        return;
    }
    for (i = 0; i < core->media_event_count; ++i) {
        int index = (core->media_event_head + i) % WN_MEDIA_EVENT_QUEUE;
        if (core->media_events[index].node == node) {
            continue;
        }
        kept[count++] = core->media_events[index];
    }
    for (i = 0; i < count; ++i) {
        int index = (core->media_event_head + i) % WN_MEDIA_EVENT_QUEUE;
        core->media_events[index] = kept[i];
    }
    core->media_event_tail = (core->media_event_head + count) %
                             WN_MEDIA_EVENT_QUEUE;
    core->media_event_count = count;
}

/* ----------------------------------------------------------- registry */

int wn_core_register_media_provider(wn_core *core,
                                    const wn_media_provider_ops *ops,
                                    void *context, int32_t priority)
{
    if (core == NULL || core->media_registry == NULL) {
        wn_set_error("media: no live core registry");
        return -1;
    }
    return wn_media_registry_add(core->media_registry, ops, context, priority);
}

int wn_core_unregister_media_provider(wn_core *core,
                                      const wn_media_provider_ops *ops,
                                      void *context)
{
    if (core == NULL || core->media_registry == NULL) {
        wn_set_error("media: no live core registry");
        return -1;
    }
    return wn_media_registry_remove(core->media_registry, ops, context);
}

int wn_core_load_media_provider(wn_core *core, const char *dll_path)
{
    if (core == NULL || core->media_registry == NULL) {
        wn_set_error("media: no live core registry");
        return -1;
    }
    return wn_media_registry_load(core->media_registry, dll_path);
}

int wn_core_media_provider_count(const wn_core *core)
{
    if (core == NULL || core->media_registry == NULL) {
        return 0;
    }
    return wn_media_registry_count(core->media_registry);
}

const wn_media_provider_ops *wn_core_media_provider_at(
    const wn_core *core, int index, void **context, int32_t *priority)
{
    if (core == NULL || core->media_registry == NULL) {
        return NULL;
    }
    return wn_media_registry_at(core->media_registry, index, context, priority);
}

int wn_core_media_provider_is_null(const wn_core *core, int index)
{
    if (core == NULL || core->media_registry == NULL) {
        return 0;
    }
    return wn_media_registry_is_null(core->media_registry, index);
}

struct wn_media_registry *wn_core_detach_media_registry(wn_core *core)
{
    struct wn_media_registry *registry;
    if (core == NULL) {
        return NULL;
    }
    registry = core->media_registry;
    core->media_registry = NULL;
    return registry;
}

void wn_core_attach_media_registry(wn_core *core,
                                   struct wn_media_registry *registry)
{
    if (core == NULL) {
        return;
    }
    if (core->media_registry != NULL && core->media_registry != registry) {
        wn_media_registry_destroy(core->media_registry);
    }
    core->media_registry = registry;
}

/* ----------------------------------------------------------- transport */

int wn_core_media_open(wn_core *core, int node)
{
    WnMediaNode *m = wn_media_node(core, node);
    const char *src;
    if (m == NULL || core->media_registry == NULL) {
        return -1;
    }
    src = wn_core_node_media_src(core, node);
    if (src == NULL || src[0] == '\0') {
        /* Source-less host-bound player node: typed ERROR, never a crash. */
        wn_media_session_destroy(core, m);
        wn_media_release_texture(core, m);
        wn_media_event_purge(core, node);
        m->state = WN_MEDIA_STATE_ERROR;
        m->error = WN_MEDIA_UNSUPPORTED_CONTAINER;
        m->position_us = 0;
        m->auto_open = 0;
        wn_media_event_push(core, node, WN_MEDIA_EVENT_ERROR,
                            WN_MEDIA_STATE_ERROR,
                            WN_MEDIA_UNSUPPORTED_CONTAINER, 0, 0,
                            "video node has no source "
                            "(host-bound player node)");
        core->dirty = 1;
        return -2;
    }
    wn_media_begin_open(core, node, m);
    /* `open` is asynchronous by contract: the request was accepted even when
     * the provider chain fails inline; the result is the queued ERROR event. */
    return 0;
}

int wn_core_media_play(wn_core *core, int node)
{
    WnMediaNode *m = wn_media_node(core, node);
    WnMediaSession *s;
    int64_t now_us;
    if (m == NULL) {
        return -1;
    }
    if (m->state == WN_MEDIA_STATE_ERROR) {
        return -2;
    }
    if (m->state == WN_MEDIA_STATE_IDLE) {
        if (wn_core_media_open(core, node) != 0) {
            return -2;
        }
        if (m->state == WN_MEDIA_STATE_ERROR) {
            return -2;
        }
    }
    s = m->session;
    if (s == NULL) {
        return -2;
    }
    now_us = wn_core_media_now_us(core);
    if (m->state == WN_MEDIA_STATE_PLAYING) {
        return 0;
    }
    if (s->threaded && m->state == WN_MEDIA_STATE_OPENING) {
        s->play_after_open = 1;
        return 0;
    }
    if (m->state == WN_MEDIA_STATE_SEEKING) {
        s->resume_playing = 1;
        if (s->threaded) {
            wn_media_thread_want(s, m, m->position_us);
        }
        return 0;
    }
    if (m->state == WN_MEDIA_STATE_ENDED) {
        /* play() from ENDED restarts at 0 without a new session. */
        if (s->threaded) {
            wn_media_thread_request_seek(m, s, 0, 1);
        } else {
            if (s->ops != NULL && s->ops->flush != NULL) {
                s->ops->flush(s->context, s->session);
            }
            if (s->ops != NULL && s->ops->seek != NULL) {
                s->ops->seek(s->context, s->session, 0, 0);
            }
            wn_media_clear_queue(s);
            s->worker_pending_valid = 0;
            s->serial += 1;
            s->eof = 0;
            s->seek_target_us = 0;
            wn_media_audio_flush(s);
        }
        m->position_us = 0;
    }
    wn_media_session_start_playing(core, node, m, s, now_us);
    if (s->threaded) {
        wn_media_thread_want(s, m, m->position_us);
    }
    wn_media_session_state_event(core, node, m);
    core->dirty = 1;
    return 0;
}

int wn_core_media_pause(wn_core *core, int node)
{
    WnMediaNode *m = wn_media_node(core, node);
    int64_t now_us;
    if (m == NULL) {
        return -1;
    }
    if (m->state == WN_MEDIA_STATE_PLAYING ||
        m->state == WN_MEDIA_STATE_BUFFERING) {
        now_us = wn_core_media_now_us(core);
        m->position_us = wn_media_clock_us(core, m, m->session, now_us);
        m->state = WN_MEDIA_STATE_PAUSED;
        if (m->session != NULL) {
            WnMediaSession *s = m->session;
            s->resume_playing = 0;
            s->decode_one = 0;
            wn_media_audio_play(s, 0);
            if (s->threaded) {
                wn_media_lock(s);
                s->worker_decode_one = 0;
                s->worker_needs_frames = 0;
                wn_media_clear_queue_nolock(s);
                wn_media_unlock(s);
                wn_media_wake(s);
            } else {
                /* Frames decoded ahead are not presented while paused: the
                 * last presented frame stays frozen and the position does not
                 * move. */
                wn_media_clear_queue(s);
            }
        }
        wn_media_session_state_event(core, node, m);
        core->dirty = 1;
    }
    return 0;
}

int wn_core_media_seek(wn_core *core, int node, int64_t position_us)
{
    WnMediaNode *m = wn_media_node(core, node);
    WnMediaSession *s;
    if (m == NULL || position_us < 0) {
        return -1;
    }
    if (m->state == WN_MEDIA_STATE_ERROR) {
        return -2;
    }
    if (m->duration_us > 0 && position_us > m->duration_us) {
        position_us = m->duration_us;
    }
    m->position_us = position_us;
    s = m->session;
    if (m->state == WN_MEDIA_STATE_IDLE || s == NULL) {
        if (m->state == WN_MEDIA_STATE_IDLE) {
            /* 3.9: a seek in IDLE only fixes the start position. open()
             * resets position_us, so the explicit request is recorded here
             * and consumed by the next open; a leftover position from a
             * closed session never sets this flag. */
            m->pending_start_us = position_us;
            m->has_pending_start = 1;
        }
        core->dirty = 1;
        return 0;
    }
    if (s->threaded && m->state == WN_MEDIA_STATE_OPENING) {
        /* The OPENING seek is the latest request and supersedes an IDLE
         * start; seek_after_open applies it once the provider is open. */
        m->has_pending_start = 0;
        m->pending_start_us = 0;
        s->seek_after_open = 1;
        s->seek_after_open_target = position_us;
        s->seek_start_wall_us = wn_core_media_now_us(core);
        s->seek_pending = 1;
        core->dirty = 1;
        return 0;
    }
    s->resume_playing = (m->state == WN_MEDIA_STATE_PLAYING ||
                         m->state == WN_MEDIA_STATE_BUFFERING)
                            ? 1
                            : 0;
    if (s->threaded) {
        int64_t now_us = wn_core_media_now_us(core);
        s->seek_target_us = position_us;
        s->anchor_position_us = position_us;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = position_us;
        s->seek_start_wall_us = now_us;
        s->seek_pending = 1;
        wn_media_audio_flush(s);
        wn_media_thread_request_seek(m, s, position_us, s->resume_playing);
        m->state = WN_MEDIA_STATE_SEEKING;
        wn_media_session_state_event(core, node, m);
        core->dirty = 1;
        return 0;
    }
    if (s->ops != NULL && s->ops->flush != NULL) {
        s->ops->flush(s->context, s->session);
    }
    if (s->ops != NULL && s->ops->seek != NULL) {
        wn_media_status status =
            s->ops->seek(s->context, s->session, position_us, 0);
        if (status != WN_MEDIA_OK && status != WN_MEDIA_AGAIN &&
            status != WN_MEDIA_CANCELLED) {
            wn_media_session_fail(core, node, m, (int)status,
                                  "media seek failed");
            return -2;
        }
    }
    wn_media_clear_queue(s);
    /* Inline mode holds one read packet across pump calls; it belongs to the
     * pre-seek timeline and must not become the first post-seek frame. */
    s->worker_pending_valid = 0;
    s->serial += 1;
    s->eof = 0;
    s->seek_target_us = position_us;
    wn_media_audio_flush(s);
    s->anchor_position_us = position_us;
    s->anchor_wall_us = wn_core_media_now_us(core);
    s->last_progress_position_us = position_us;
    s->seek_start_wall_us = s->anchor_wall_us;
    s->seek_pending = 1;
    m->state = WN_MEDIA_STATE_SEEKING;
    wn_media_session_state_event(core, node, m);
    core->dirty = 1;
    return 0;
}

/* ---------------------------------------------------------- lifecycle */

void wn_core_media_close(wn_core *core, int node)
{
    WnMediaNode *m;
    if (core == NULL || !wn_core_node_is_video(core, node)) {
        return;
    }
    m = &core->media[node];
    wn_media_event_purge(core, node);
    wn_media_node_reset(core, m);
    core->dirty = 1;
    core->needs_layout = 1;
}

void wn_core_media_shutdown(wn_core *core)
{
    int index;
    if (core == NULL) {
        return;
    }
    for (index = 0; index < core->node_count; ++index) {
        if (!core->alive[index] ||
            core->nodes[index].kind != R2_NODE_VIDEO) {
            continue;
        }
        wn_media_node_reset(core, &core->media[index]);
    }
}

/* ------------------------------------------------------- E5a1 metrics */

static volatile int g_media_diag_hardware = 0;

void wn_media_diag_set_hardware(int hardware)
{
    g_media_diag_hardware = hardware != 0 ? 1 : 0;
}

int wn_media_diag_hardware(void)
{
    return g_media_diag_hardware;
}

/* ------------------------------------------------------ E5a2 snapshot */

static const char *media_status_label(wn_media_status status)
{
    switch (status) {
    case WN_MEDIA_AGAIN:
        return "WN_MEDIA_AGAIN";
    case WN_MEDIA_EOF:
        return "WN_MEDIA_EOF";
    case WN_MEDIA_UNSUPPORTED_CONTAINER:
        return "WN_MEDIA_UNSUPPORTED_CONTAINER";
    case WN_MEDIA_UNSUPPORTED_CODEC:
        return "WN_MEDIA_UNSUPPORTED_CODEC";
    case WN_MEDIA_IO:
        return "WN_MEDIA_IO";
    case WN_MEDIA_CORRUPT:
        return "WN_MEDIA_CORRUPT";
    case WN_MEDIA_OOM:
        return "WN_MEDIA_OOM";
    case WN_MEDIA_CANCELLED:
        return "WN_MEDIA_CANCELLED";
    case WN_MEDIA_GPU:
        return "WN_MEDIA_GPU";
    case WN_MEDIA_INTERNAL:
        return "WN_MEDIA_INTERNAL";
    case WN_MEDIA_OK:
    default:
        return "WN_MEDIA_OK";
    }
}

/* wn_status cannot carry WN_MEDIA_* values: the public surface is wn_status.
 * The mapping is deterministic and wn_last_error() keeps the precise provider
 * cause, e.g. "wn_media_snapshot_file: WN_MEDIA_UNSUPPORTED_CONTAINER". */
static wn_status media_snapshot_status(wn_media_status status)
{
    switch (status) {
    case WN_MEDIA_OK:
        return WN_OK;
    case WN_MEDIA_IO:
        return WN_ERR_IO;
    case WN_MEDIA_UNSUPPORTED_CONTAINER:
    case WN_MEDIA_UNSUPPORTED_CODEC:
        return WN_ERR_UNSUPPORTED;
    case WN_MEDIA_CORRUPT:
        return WN_ERR_PARSE;
    case WN_MEDIA_OOM:
        return WN_ERR_OUT_OF_MEMORY;
    case WN_MEDIA_GPU:
        return WN_ERR_GPU;
    case WN_MEDIA_CANCELLED:
    case WN_MEDIA_AGAIN:
    case WN_MEDIA_EOF:
    case WN_MEDIA_INTERNAL:
    default:
        return WN_ERR_INTERNAL;
    }
}

WN_API wn_status wn_media_snapshot_file(const char *path_utf8,
                                        int64_t position_us,
                                        int32_t max_width, int32_t max_height,
                                        wn_video_frame *out_frame)
{
    wn_media_status media;

    if (out_frame == NULL) {
        wn_clear_error();
        wn_set_error("wn_media_snapshot_file: out_frame is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    memset(out_frame, 0, sizeof(*out_frame));
    wn_clear_error();
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        wn_set_error("wn_media_snapshot_file: path is NULL or empty");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (strstr(path_utf8, "://") != NULL) {
        wn_set_error("wn_media_snapshot_file: local files only");
        return WN_ERR_UNSUPPORTED;
    }
    if (max_width < 0 || max_height < 0) {
        wn_set_error("wn_media_snapshot_file: negative max_width/max_height");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (position_us < 0) {
        position_us = 0;
    }
#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
    media = wn_media_mf_snapshot_file(path_utf8, position_us, max_width,
                                      max_height, out_frame);
#else
    media = WN_MEDIA_UNSUPPORTED_CONTAINER;
#endif
    if (media != WN_MEDIA_OK) {
        memset(out_frame, 0, sizeof(*out_frame));
        wn_set_error("wn_media_snapshot_file: %s", media_status_label(media));
    }
    return media_snapshot_status(media);
}

/* ---------------------------------------------------- E7b overlay snapshot */
/* The view resolves the active cues on the UI thread and stores the composed
 * UTF-8 block on the node; paint reads it back through the same accessor. The
 * pointer is borrowed from the view and replaced on the next resolve. */
void wn_core_media_set_subtitle_text(wn_core *core, int node, const char *text,
                                     uint32_t length, int active)
{
    WnMediaNode *m;
    if (core == NULL || !wn_core_node_is_video(core, node)) {
        return;
    }
    m = wn_media_core_media(core, node);
    if (m == NULL) {
        return;
    }
    if (!active || text == NULL || length == 0u) {
        m->subtitle_text = NULL;
        m->subtitle_text_length = 0;
        m->subtitle_active = 0;
        return;
    }
    m->subtitle_text = text;
    m->subtitle_text_length = length;
    m->subtitle_active = 1;
}

int wn_core_media_subtitle_text(const wn_core *core, int node,
                                const char **text, uint32_t *length)
{
    const WnMediaNode *m;
    if (text != NULL) {
        *text = NULL;
    }
    if (length != NULL) {
        *length = 0;
    }
    if (core == NULL || !wn_core_node_is_video(core, node)) {
        return 0;
    }
    m = wn_media_core_media_const(core, node);
    if (m == NULL || !m->subtitle_active || m->subtitle_text == NULL) {
        return 0;
    }
    if (text != NULL) {
        *text = m->subtitle_text;
    }
    if (length != NULL) {
        *length = m->subtitle_text_length;
    }
    return 1;
}
