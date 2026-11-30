/*
 * media_core.c - the per-node media session driver.
 *
 * E4 of docs/media-v1.md: one session per live `video` node, the documented
 * state machine (IDLE -> OPENING -> PAUSED/PLAYING -> BUFFERING -> SEEKING ->
 * ENDED/ERROR), an inline media loop and the decoded-frame path to the
 * renderer's video sink. The gate is the inline mode (WN_MEDIA_THREADS=0):
 * every provider call happens from `wn_core_media_tick` on the UI thread, so
 * playback is deterministic and no locks exist on the UI path.
 *
 * The renderer sink is optional: a core without one still drives the clock and
 * the state machine, it simply cannot turn a decoded RGBA frame into a texture.
 * media_null remains the ordinary "no provider installed" path.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "wn_internal.h"
#include "wn_media.h"

#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
#  include "media_mf.h"
#endif

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

/* Worker mode default lives in wn_core.h so every TU sees the same value. */

/* 250 ms: at most four PROGRESS events per second of media time (§3.8). */
#define WN_MEDIA_PROGRESS_US 250000
/* 6 decoded frames, drop the oldest (§3.6). The byte budget lowers this for
 * large frames so a 4K session cannot pin 100+ MB per node. */
#define WN_MEDIA_VIDEO_QUEUE WN_MEDIA_VIDEO_RING
#define WN_MEDIA_QUEUE_BYTE_BUDGET ((size_t)64 * 1024 * 1024)
#define WN_MEDIA_QUEUE_MIN 2
/* Default vsync interval while the renderer does not publish one (§3.7). */
#define WN_MEDIA_DEFAULT_VSYNC_US 16667
#define WN_MEDIA_MAX_DIM 4096
/* The worker decodes at most this far ahead of the presentation clock so a
 * fast decoder cannot race to EOF and drop every frame the UI still needs. */
#define WN_MEDIA_DECODE_LEAD_US 500000
/* close() budget before the worker is detached (§3.6 rule 4). */
#define WN_MEDIA_CLOSE_WAIT_MS 500

static WnMediaNode *media_node(wn_core *core, int node)
{
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return NULL;
    }
    if (core->nodes[node].kind != R2_NODE_VIDEO) {
        return NULL;
    }
    return &core->media[node];
}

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

/* ------------------------------------------------------- thread plumbing */

/* The mutex/cond are only entered in worker mode; inline sessions keep the E4
 * no-lock path. Provider calls never happen while these are held. */
static void media_lock(WnMediaSession *s)
{
    if (s != NULL && s->threaded && s->thread_mutex != NULL) {
#if defined(_WIN32)
        EnterCriticalSection((CRITICAL_SECTION *)s->thread_mutex);
#endif
    }
}

static void media_unlock(WnMediaSession *s)
{
    if (s != NULL && s->threaded && s->thread_mutex != NULL) {
#if defined(_WIN32)
        LeaveCriticalSection((CRITICAL_SECTION *)s->thread_mutex);
#endif
    }
}

static void media_wake(WnMediaSession *s)
{
#if defined(_WIN32)
    if (s != NULL && s->threaded && s->thread_cond != NULL) {
        WakeAllConditionVariable((CONDITION_VARIABLE *)s->thread_cond);
    }
#else
    (void)s;
#endif
}

/* Media -> UI event ring, capacity 64, oldest dropped when full (§3.6). */
static void media_worker_post(WnMediaSession *s, int type, int state, int error,
                              int64_t position_us, int64_t duration_us,
                              const char *detail)
{
    WnMediaWorkerEvent *slot;
    int index;
    if (s == NULL) {
        return;
    }
    media_lock(s);
    if (s->worker_event_count == WN_MEDIA_WORKER_EVENT_QUEUE) {
        s->worker_event_head =
            (s->worker_event_head + 1) % WN_MEDIA_WORKER_EVENT_QUEUE;
        s->worker_event_count -= 1;
    }
    index = s->worker_event_tail;
    slot = &s->worker_events[index];
    memset(slot, 0, sizeof(*slot));
    slot->type = type;
    slot->state = state;
    slot->error = error;
    slot->position_us = position_us;
    slot->duration_us = duration_us;
    if (detail != NULL) {
        snprintf(slot->detail, sizeof(slot->detail), "%s", detail);
    }
    s->worker_event_tail = (index + 1) % WN_MEDIA_WORKER_EVENT_QUEUE;
    s->worker_event_count += 1;
    media_unlock(s);
}

static int media_worker_take(WnMediaSession *s, WnMediaWorkerEvent *out)
{
    int index;
    if (s == NULL || out == NULL) {
        return 0;
    }
    media_lock(s);
    if (s->worker_event_count == 0) {
        media_unlock(s);
        return 0;
    }
    index = s->worker_event_head;
    *out = s->worker_events[index];
    s->worker_event_head = (index + 1) % WN_MEDIA_WORKER_EVENT_QUEUE;
    s->worker_event_count -= 1;
    media_unlock(s);
    return 1;
}

static int media_frame_count_locked(WnMediaSession *s)
{
    int count;
    media_lock(s);
    count = s->frame_count;
    media_unlock(s);
    return count;
}


/* ------------------------------------------------------------- clock */

int64_t wn_core_media_now_us(const wn_core *core)
{
    if (core != NULL && core->media_now_us != NULL) {
        return core->media_now_us(core->media_now_context);
    }
    return (int64_t)(wn_now_ms() * 1000.0);
}

void wn_core_set_media_clock(wn_core *core, int64_t (*now_us)(void *context),
                             void *context)
{
    if (core == NULL) {
        return;
    }
    core->media_now_us = now_us;
    core->media_now_context = context;
}

void wn_core_set_media_sink(wn_core *core, const wn_video_sink_ops *ops,
                            void *context)
{
    if (core == NULL) {
        return;
    }
    core->media_sink = ops;
    core->media_sink_context = context;
}

int wn_core_set_media_threads(wn_core *core, int enabled)
{
    if (core == NULL) {
        return -1;
    }
#if defined(_WIN32)
    core->media_threads = enabled ? 1 : 0;
#else
    (void)enabled;
    core->media_threads = 0;
#endif
    return core->media_threads;
}

int wn_core_media_threads(const wn_core *core)
{
    return core != NULL ? core->media_threads : 0;
}

int wn_core_media_thread_leaks(const wn_core *core)
{
    return core != NULL ? core->media_thread_leaks : 0;
}

/* ------------------------------------------------------------- events */

static void media_queue_event(wn_core *core, int node, int type, int state,
                              int error, int64_t position_us,
                              int64_t duration_us, const char *detail)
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

/* ------------------------------------------------------- session state */

static void media_frame_release(WnMediaFrameSlot *slot)
{
    if (slot->frame.lease.release != NULL) {
        slot->frame.lease.release(slot->frame.lease.context,
                                  slot->frame.lease.object);
    }
    memset(&slot->frame, 0, sizeof(slot->frame));
    slot->serial = 0;
    slot->used = 0;
}

static void media_release_texture(wn_core *core, WnMediaNode *m)
{
    if (m->frame_texture != 0 && core->media_sink != NULL &&
        core->media_sink->release_texture != NULL) {
        core->media_sink->release_texture(core->media_sink_context,
                                          m->frame_texture);
    }
    m->frame_texture = 0;
    m->frame_format = 0;
    m->frame_color = 0;
    m->frame_rotation = 0;
    m->frame_width = 0;
    m->frame_height = 0;
    m->frame_pts_us = 0;
    m->frame_duration_us = 0;
    m->frame_interval_us = 0;
    m->first_frame_seen = 0;
}

static void media_clear_queue_nolock(WnMediaSession *s)
{
    int i;
    for (i = 0; i < s->frame_count; ++i) {
        media_frame_release(&s->frames[i]);
    }
    s->frame_count = 0;
}

static void media_clear_queue(WnMediaSession *s)
{
    if (s == NULL) {
        return;
    }
    media_lock(s);
    media_clear_queue_nolock(s);
    media_unlock(s);
}

static void media_session_destroy(wn_core *core, WnMediaNode *m)
{
    WnMediaSession *s = m->session;
    if (s == NULL) {
        return;
    }
#if defined(_WIN32)
    if (s->threaded && s->thread_running) {
        int joined = 0;
        media_lock(s);
        s->thread_stop = 1;
        media_wake(s);
        media_unlock(s);
        if (s->thread_handle != NULL &&
            WaitForSingleObject((HANDLE)s->thread_handle,
                                WN_MEDIA_CLOSE_WAIT_MS) == WAIT_OBJECT_0) {
            CloseHandle((HANDLE)s->thread_handle);
            s->thread_handle = NULL;
            joined = 1;
        }
        if (!joined) {
            /* The provider blocked past the budget. Detach: leaking the
             * session is the only alternative to a UI hang/UAF (§3.6 r4). */
            if (core != NULL) {
                core->media_thread_leaks += 1;
            }
            m->session = NULL;
            return;
        }
        s->thread_running = 0;
        s->threaded = 0;
    }
#endif
    /* Release every queued lease before the provider goes away: a provider may
     * recycle decoded buffers per session, so frames must not outlive close. */
    media_clear_queue(s);
    if (s->session != NULL && s->ops != NULL && s->ops->close != NULL) {
        s->ops->close(s->context, s->session);
        s->session = NULL;
    }
#if defined(_WIN32)
    if (s->thread_cond != NULL) {
        free(s->thread_cond);
        s->thread_cond = NULL;
    }
    if (s->thread_mutex != NULL) {
        DeleteCriticalSection((CRITICAL_SECTION *)s->thread_mutex);
        free(s->thread_mutex);
        s->thread_mutex = NULL;
    }
#endif
    free(s->thread_src);
    free(s->thread_providers);
    s->thread_src = NULL;
    s->thread_providers = NULL;
    free(s);
    m->session = NULL;
}

/* Silent close: IDLE and no frame. Used by close/set_source/teardown. */
static void media_reset_node(wn_core *core, WnMediaNode *m)
{
    media_session_destroy(core, m);
    media_release_texture(core, m);
    m->state = WN_MEDIA_STATE_IDLE;
    m->error = WN_MEDIA_OK;
    m->position_us = 0;
    m->duration_us = 0;
    m->stream_flags = 0;
    m->auto_open = 0;
    m->intrinsic_w = 0.0f;
    m->intrinsic_h = 0.0f;
    m->presented = 0;
    m->dropped = 0;
    m->control_drag = 0;   /* close cancels a native-controls drag */
}

static void media_fail(wn_core *core, int node, WnMediaNode *m, int status,
                       const char *detail)
{
    media_session_destroy(core, m);
    m->state = WN_MEDIA_STATE_ERROR;
    m->error = status;
    m->auto_open = 0;
    m->position_us = 0;
    m->control_drag = 0;
    media_queue_event(core, node, WN_MEDIA_EVENT_ERROR, WN_MEDIA_STATE_ERROR,
                      status, m->position_us, m->duration_us, detail);
    core->dirty = 1;
}

static void media_state_event(wn_core *core, int node, WnMediaNode *m)
{
    media_queue_event(core, node, WN_MEDIA_EVENT_STATE, m->state, WN_MEDIA_OK,
                      m->position_us, m->duration_us, NULL);
}

/* Drops the events still queued for one node. A closed/source-replaced session
 * must not deliver a stale PROGRESS or FIRST_FRAME after close (§3.8). */
static void media_purge_events(wn_core *core, int node)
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

static int64_t media_clock_us(const wn_core *core, WnMediaNode *m,
                              WnMediaSession *s, int64_t now_us)
{
    int64_t position;
    (void)core;
    if (s == NULL) {
        return m->position_us;
    }
    if (m->state != WN_MEDIA_STATE_PLAYING) {
        return m->position_us;
    }
    position = s->anchor_position_us + (now_us - s->anchor_wall_us);
    if (position < 0) {
        position = 0;
    }
    if (m->duration_us > 0 && position > m->duration_us) {
        position = m->duration_us;
    }
    return position;
}

int64_t wn_core_media_position_us(const wn_core *core, int node)
{
    const WnMediaNode *m;
    WnMediaSession *s;
    if (!wn_core_node_is_video(core, node)) {
        return 0;
    }
    m = &core->media[node];
    s = m->session;
    return media_clock_us(core, (WnMediaNode *)m, s, wn_core_media_now_us(core));
}

/* ------------------------------------------------------- provider open */

static void media_apply_open_info(wn_core *core, WnMediaNode *m,
                                  const wn_media_info *info)
{
    float iw, ih;
    m->duration_us = info != NULL ? info->duration_us : 0;
    m->stream_flags = info != NULL ? info->flags : 0;
    if (info == NULL || info->video.type != WN_STREAM_VIDEO) {
        return;
    }
    iw = (float)(info->video.display_width > 0 ? info->video.display_width
                                               : info->video.width);
    ih = (float)(info->video.display_height > 0 ? info->video.display_height
                                                : info->video.height);
    if (iw <= 0.0f || ih <= 0.0f) {
        return;
    }
    if (iw != m->intrinsic_w || ih != m->intrinsic_h) {
        m->intrinsic_w = iw;
        m->intrinsic_h = ih;
        /* Intrinsic size is layout input: dirty once per new value (§4.1). */
        core->needs_layout = 1;
        core->dirty = 1;
    }
}

/* Walks the deterministic chain. Only UNSUPPORTED_* moves to the next provider;
 * IO/CORRUPT/OOM are the same file and are reported immediately (§3.10). The
 * entries are a per-session snapshot so the worker never touches the registry. */
static int media_open_chain_refs(const WnMediaProviderRef *refs, int count,
                                 const char *src, int loop,
                                 WnMediaSession *s, wn_media_info *info_out,
                                 char *detail, size_t detail_cap,
                                 int *status_out)
{
    int index;
    int saw_error = 0;
    int error_status = WN_MEDIA_UNSUPPORTED_CONTAINER;

    for (index = 0; index < count; ++index) {
        void *context = refs[index].context;
        const wn_media_provider_ops *ops = refs[index].ops;
        wn_media_info info;
        wn_media_open_desc desc;
        wn_media_status status;
        if (ops == NULL || ops->probe == NULL || ops->open == NULL) {
            continue;
        }
        memset(&info, 0, sizeof(info));
        info.struct_size = (uint32_t)sizeof(info);
        status = ops->probe(context, src, &info);
        if (status == WN_MEDIA_UNSUPPORTED_CONTAINER ||
            status == WN_MEDIA_UNSUPPORTED_CODEC) {
            continue;
        }
        if (status == WN_MEDIA_AGAIN) {
            continue;
        }
        if (status != WN_MEDIA_OK) {
            saw_error = 1;
            error_status = (int)status;
            snprintf(detail, detail_cap, "media probe failed for %s (%s)",
                     src, ops->name != NULL ? ops->name : "provider");
            *status_out = error_status;
            return -1;
        }
        memset(&desc, 0, sizeof(desc));
        desc.struct_size = (uint32_t)sizeof(desc);
        desc.path_utf8 = src;
        desc.flags = WN_MEDIA_OPEN_AUDIO_OFF |
                     (loop ? WN_MEDIA_OPEN_LOOP : 0u);
        if (s->allowed_formats != 0) {
            desc.allowed_formats = s->allowed_formats;
        }
        /* E5c: the sink advertises whether it can import a decoder surface
         * and, if so, hands over its D3D11 device. The provider falls back to
         * system-memory NV12/P010 when the hardware path is not available. */
        desc.native_kind = s->native_kind;
        desc.native_device = s->native_device;
        desc.max_width = WN_MEDIA_MAX_DIM;
        desc.max_height = WN_MEDIA_MAX_DIM;
        desc.audio_sample_rate = 0;
        desc.audio_channels = 0;
        status = ops->open(context, &desc, &s->session);
        if (status == WN_MEDIA_OK && s->session != NULL) {
            s->ops = ops;
            s->context = context;
            if (info_out != NULL) {
                *info_out = info;
            }
            snprintf(detail, detail_cap, "%s",
                     ops->name != NULL ? ops->name : "provider");
            *status_out = WN_MEDIA_OK;
            return 0;
        }
        s->session = NULL;
        if (status == WN_MEDIA_UNSUPPORTED_CONTAINER ||
            status == WN_MEDIA_UNSUPPORTED_CODEC) {
            continue;
        }
        saw_error = 1;
        error_status = (int)status;
        snprintf(detail, detail_cap, "media open failed for %s (%s, status %d)",
                 src, ops->name != NULL ? ops->name : "provider", (int)status);
        *status_out = error_status;
        return -1;
    }
    if (saw_error) {
        *status_out = error_status;
        return -1;
    }
    snprintf(detail, detail_cap, "no media provider claims %s", src);
    *status_out = WN_MEDIA_UNSUPPORTED_CONTAINER;
    return -1;
}

static void media_start_playing(wn_core *core, int node, WnMediaNode *m,
                                WnMediaSession *s, int64_t now_us)
{
    (void)core;
    (void)node;
    s->anchor_position_us = m->position_us;
    s->anchor_wall_us = now_us;
    s->last_progress_position_us = m->position_us;
    m->state = WN_MEDIA_STATE_PLAYING;
}

#if defined(_WIN32)
static DWORD WINAPI media_thread_main(LPVOID arg);
#endif

/* Copies the deterministic provider chain into the session. Returns 0 on
 * success. The final media_null entry is included: its typed error is the
 * documented fallback and it runs on the same thread as the real providers. */
static int media_snapshot_providers(wn_core *core, WnMediaSession *s)
{
    int count = wn_core_media_provider_count(core);
    int i;
    if (count <= 0) {
        return 0;
    }
    s->thread_providers = (WnMediaProviderRef *)calloc(
        (size_t)count, sizeof(*s->thread_providers));
    if (s->thread_providers == NULL) {
        return -1;
    }
    for (i = 0; i < count; ++i) {
        void *context = NULL;
        int32_t priority = 0;
        const wn_media_provider_ops *ops =
            wn_core_media_provider_at(core, i, &context, &priority);
        (void)priority;
        s->thread_providers[i].ops = ops;
        s->thread_providers[i].context = context;
    }
    s->thread_provider_count = count;
    return 0;
}

static void media_begin_open(wn_core *core, int node, WnMediaNode *m)
{
    const char *src = wn_core_node_media_src(core, node);
    WnMediaSession *s;
    wn_media_info info;
    char detail[WN_MEDIA_EVENT_DETAIL];
    int status = 0;
    int64_t now_us;

    m->auto_open = 0;
    if (src == NULL || src[0] == '\0') {
        media_fail(core, node, m, WN_MEDIA_UNSUPPORTED_CONTAINER,
                   "video node has no source (host-bound player node)");
        return;
    }
    media_purge_events(core, node);
    /* A fresh request drops the previous frame; the poster is painted again. */
    media_session_destroy(core, m);
    media_release_texture(core, m);
    m->state = WN_MEDIA_STATE_OPENING;
    m->error = WN_MEDIA_OK;
    m->position_us = 0;
    m->duration_us = 0;
    m->stream_flags = 0;
    m->intrinsic_w = 0.0f;
    m->intrinsic_h = 0.0f;
    m->presented = 0;
    m->dropped = 0;

    s = (WnMediaSession *)calloc(1, sizeof(*s));
    if (s == NULL) {
        media_fail(core, node, m, WN_MEDIA_OOM,
                   "out of memory allocating the media session");
        return;
    }
    m->session = s;
    s->queue_capacity = WN_MEDIA_VIDEO_QUEUE;
    s->first_frame_wall_us = wn_core_media_now_us(core);
    s->thread_src = wn_strdup_(src);
    s->thread_loop = m->loop;
    if (core->media_sink != NULL && core->media_sink->formats != NULL) {
        s->allowed_formats = core->media_sink->formats(core->media_sink_context);
    }
    if (core->media_sink != NULL && core->media_sink->native_kind != NULL) {
        s->native_kind = core->media_sink->native_kind(core->media_sink_context);
    }
    if (s->native_kind == WN_NATIVE_D3D11 && core->media_sink->device != NULL &&
        !core->media_sink->device(core->media_sink_context, &s->native_device)) {
        s->native_device = NULL;
    }
    if (s->thread_src == NULL || media_snapshot_providers(core, s) != 0) {
        media_fail(core, node, m, WN_MEDIA_OOM,
                   "out of memory allocating the media session");
        return;
    }

    if (core->media_threads) {
#if defined(_WIN32)
        CRITICAL_SECTION *cs = (CRITICAL_SECTION *)calloc(1, sizeof(*cs));
        CONDITION_VARIABLE *cond =
            (CONDITION_VARIABLE *)calloc(1, sizeof(*cond));
        if (cs == NULL || cond == NULL) {
            free(cs);
            free(cond);
            media_fail(core, node, m, WN_MEDIA_OOM,
                       "out of memory allocating the media thread");
            return;
        }
        InitializeCriticalSection(cs);
        InitializeConditionVariable(cond);
        s->thread_mutex = cs;
        s->thread_cond = cond;
        s->threaded = 1;
        s->thread_running = 1;
        s->thread_handle = CreateThread(NULL, 0, media_thread_main, s, 0, NULL);
        if (s->thread_handle == NULL) {
            s->threaded = 0;
            s->thread_running = 0;
            DeleteCriticalSection(cs);
            free(cs);
            free(cond);
            s->thread_mutex = NULL;
            s->thread_cond = NULL;
            media_fail(core, node, m, WN_MEDIA_INTERNAL,
                       "could not start the media thread");
            return;
        }
        core->dirty = 1;
        return;
#else
        /* The product target is Windows; other builds keep the inline loop. */
        core->media_threads = 0;
#endif
    }

    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    if (media_open_chain_refs(s->thread_providers, s->thread_provider_count,
                              src, m->loop, s, &info, detail, sizeof(detail),
                              &status) != 0) {
        media_fail(core, node, m, status, detail);
        return;
    }
    media_apply_open_info(core, m, &info);
    s->hardware_decode = wn_media_diag_hardware();
    m->state = WN_MEDIA_STATE_PAUSED;
    now_us = wn_core_media_now_us(core);
    s->anchor_position_us = 0;
    s->anchor_wall_us = now_us;
    s->last_progress_position_us = 0;
    media_queue_event(core, node, WN_MEDIA_EVENT_OPENED, m->state, WN_MEDIA_OK,
                      0, m->duration_us, detail);
    core->dirty = 1;

    if ((core->nodes[node].media_flags & WN_MEDIA_FLAG_AUTOPLAY) != 0u) {
        media_start_playing(core, node, m, s, now_us);
        media_state_event(core, node, m);
    } else if (core->nodes[node].media_preload == WN_MEDIA_PRELOAD_AUTO) {
        s->decode_one = 1;
    }
}

/* ----------------------------------------------------------- worker thread */

#if defined(_WIN32)
static void media_worker_wait(WnMediaSession *s, int wait_ms)
{
    media_lock(s);
    if (wait_ms <= 0) {
        SleepConditionVariableCS((CONDITION_VARIABLE *)s->thread_cond,
                                 (CRITICAL_SECTION *)s->thread_mutex, INFINITE);
    } else {
        SleepConditionVariableCS((CONDITION_VARIABLE *)s->thread_cond,
                                 (CRITICAL_SECTION *)s->thread_mutex,
                                 (DWORD)wait_ms);
    }
    media_unlock(s);
}

/* Caps the ring so one large frame cannot pin the whole byte budget. The first
 * frame of a session fixes the capacity; later frames only lower it. */
static void media_note_frame_bytes(WnMediaSession *s, const wn_video_frame *f)
{
    size_t bytes;
    int cap;
    if (f == NULL) {
        return;
    }
    if (f->format == WN_PIXEL_NATIVE) {
        /* Imported surfaces have no CPU planes; estimate NV12/P010 (1.5
         * bytes/pixel) so a 4K decoder cannot pin the whole budget. */
        if (f->coded_width <= 0 || f->coded_height <= 0) {
            return;
        }
        bytes = (size_t)f->coded_width * (size_t)f->coded_height * 3u / 2u;
        cap = (int)(WN_MEDIA_QUEUE_BYTE_BUDGET / bytes);
        if (cap < WN_MEDIA_QUEUE_MIN) {
            cap = WN_MEDIA_QUEUE_MIN;
        }
        if (cap > WN_MEDIA_VIDEO_QUEUE) {
            cap = WN_MEDIA_VIDEO_QUEUE;
        }
        if (cap < s->queue_capacity) {
            s->queue_capacity = cap;
        }
        return;
    }
    if (f->planes < 1 || f->plane[0].stride <= 0 ||
        f->plane[0].height <= 0) {
        return;
    }
    bytes = (size_t)f->plane[0].stride * (size_t)f->plane[0].height;
    if (f->planes > 1 && f->plane[1].stride > 0 && f->plane[1].height > 0) {
        bytes += (size_t)f->plane[1].stride * (size_t)f->plane[1].height;
    }
    if (bytes == 0) {
        return;
    }
    cap = (int)(WN_MEDIA_QUEUE_BYTE_BUDGET / bytes);
    if (cap < WN_MEDIA_QUEUE_MIN) {
        cap = WN_MEDIA_QUEUE_MIN;
    }
    if (cap > WN_MEDIA_VIDEO_QUEUE) {
        cap = WN_MEDIA_VIDEO_QUEUE;
    }
    if (cap < s->queue_capacity) {
        s->queue_capacity = cap;
    }
}

/* Pushes one decoded frame. Frames decoded for an older serial, or after the
 * UI asked the worker to stop decoding, are released and counted. The oldest
 * frame is dropped when the ring is full (§3.6). */
static void media_worker_push(WnMediaSession *s, const wn_video_frame *frame,
                              int serial, int one_shot)
{
    WnMediaFrameSlot *slot;
    int accept;
    media_lock(s);
    media_note_frame_bytes(s, frame);
    accept = !s->thread_stop && (serial == s->serial) &&
             (s->worker_needs_frames || one_shot || s->worker_seeking);
    if (accept && s->frame_count >= s->queue_capacity) {
        media_frame_release(&s->frames[0]);
        if (s->frame_count > 1) {
            memmove(&s->frames[0], &s->frames[1],
                    (size_t)(s->frame_count - 1) * sizeof(s->frames[0]));
        }
        memset(&s->frames[s->frame_count - 1], 0, sizeof(s->frames[0]));
        s->frame_count -= 1;
        s->worker_dropped += 1;
    }
    if (!accept) {
        s->worker_dropped += 1;
        media_unlock(s);
        if (frame->lease.release != NULL) {
            frame->lease.release(frame->lease.context, frame->lease.object);
        }
        return;
    }
    slot = &s->frames[s->frame_count];
    slot->frame = *frame;
    slot->serial = serial;
    slot->used = 1;
    s->frame_count += 1;
    media_unlock(s);
}

/* One read/decode/receive step, entirely on the media thread. Returns 0 when
 * it produced something (or is pacing), -1 on a terminal provider error. */
static int media_worker_step(WnMediaSession *s, int one_shot)
{
    wn_media_status status;
    int serial;
    int seeking;
    int64_t target;
    int64_t clock;
    int produced_any = 0;

    if (s->ops == NULL || s->session == NULL) {
        return -1;
    }
    media_lock(s);
    serial = s->serial;
    seeking = s->worker_seeking;
    target = s->worker_seek_target;
    clock = s->worker_clock_us;
    media_unlock(s);

    if (!s->worker_pending_valid) {
        wn_media_packet packet;
        memset(&packet, 0, sizeof(packet));
        packet.struct_size = (uint32_t)sizeof(packet);
        status = s->ops->read(s->context, s->session, &packet);
        if (status == WN_MEDIA_AGAIN) {
            return 1;
        }
        if (status == WN_MEDIA_EOF) {
            media_lock(s);
            s->eof = 1;
            media_unlock(s);
            return 0;
        }
        if (status == WN_MEDIA_CANCELLED) {
            return 0;
        }
        if (status != WN_MEDIA_OK) {
            return -1;
        }
        if (packet.type != 0 && packet.type != WN_STREAM_VIDEO) {
            return 0; /* E5a has no audio path */
        }
        s->worker_packet = packet;
        s->worker_pending_valid = 1;
    }

    /* Clock pacing: hold a far-ahead packet until presentation catches up so
     * a fast decoder cannot discard the frames the UI still needs. */
    if (!seeking) {
        int frames;
        media_lock(s);
        frames = s->frame_count;
        clock = s->worker_clock_us;
        media_unlock(s);
        if (frames > 0 &&
            s->worker_packet.pts_us > clock + WN_MEDIA_DECODE_LEAD_US) {
            return 1;
        }
    }

    {
        double decode_ms;
        double t0 = wn_now_ms();
        status = s->ops->decode(s->context, s->session, &s->worker_packet);
        decode_ms = wn_now_ms() - t0;
        if (status == WN_MEDIA_OK) {
            media_lock(s);
            s->decode_ms_last = decode_ms;
            if (decode_ms > s->decode_ms_worst) {
                s->decode_ms_worst = decode_ms;
            }
            media_unlock(s);
        }
    }
    if (status == WN_MEDIA_AGAIN) {
        return 1;
    }
    if (status == WN_MEDIA_CANCELLED) {
        s->worker_pending_valid = 0;
        return 0;
    }
    if (status != WN_MEDIA_OK) {
        s->worker_pending_valid = 0;
        return -1;
    }
    s->worker_pending_valid = 0;

    for (;;) {
        wn_video_frame frame;
        memset(&frame, 0, sizeof(frame));
        frame.struct_size = (uint32_t)sizeof(frame);
        status = s->ops->receive_video(s->context, s->session, &frame);
        if (status == WN_MEDIA_AGAIN) {
            break;
        }
        if (status == WN_MEDIA_EOF) {
            media_lock(s);
            s->eof = 1;
            media_unlock(s);
            break;
        }
        if (status == WN_MEDIA_CANCELLED) {
            break;
        }
        if (status != WN_MEDIA_OK) {
            return -1;
        }
        media_note_frame_bytes(s, &frame);
        media_lock(s);
        s->decoded_frames += 1;
        media_unlock(s);
        if (seeking && frame.pts_us < target) {
            /* The provider may return the keyframe before the target. */
            if (frame.lease.release != NULL) {
                frame.lease.release(frame.lease.context, frame.lease.object);
            }
            media_lock(s);
            s->worker_dropped += 1;
            media_unlock(s);
            continue;
        }
        media_worker_push(s, &frame, serial, one_shot || produced_any);
        produced_any = 1;
        if (seeking && frame.pts_us >= target) {
            media_lock(s);
            s->worker_seeking = 0;
            media_unlock(s);
            seeking = 0;
        }
    }
    return 0;
}

static DWORD WINAPI media_thread_main(LPVOID arg)
{
    WnMediaSession *s = (WnMediaSession *)arg;
    wn_media_info info;
    char detail[WN_MEDIA_EVENT_DETAIL];
    int status = 0;
    int opened = 0;
    int failed = 0;

    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    detail[0] = '\0';
    if (media_open_chain_refs(s->thread_providers, s->thread_provider_count,
                              s->thread_src, s->thread_loop, s, &info, detail,
                              sizeof(detail), &status) != 0) {
        media_lock(s);
        s->thread_opened = -1;
        s->thread_error = status;
        snprintf(s->thread_detail, sizeof(s->thread_detail), "%s", detail);
        media_unlock(s);
        media_worker_post(s, WN_MEDIA_EVENT_ERROR, WN_MEDIA_STATE_ERROR, status,
                          0, 0, detail);
        failed = 1;
    } else {
        media_lock(s);
        s->thread_info = info;
        s->thread_opened = 1;
        media_unlock(s);
        media_worker_post(s, WN_MEDIA_EVENT_OPENED, WN_MEDIA_STATE_PAUSED, 0, 0,
                          info.duration_us, detail);
        opened = 1;
    }

    while (opened && !failed) {
        int stop;
        int needs;
        int one_shot;
        int frames;
        int pending;

        media_lock(s);
        stop = s->thread_stop;
        if (!stop && s->worker_command == 1) {
            int seek_status;
            int64_t target = s->worker_command_target;
            s->worker_command = 0;
            s->worker_pending_valid = 0;
            s->worker_seeking = 1;
            s->worker_seek_target = target;
            s->eof = 0;
            media_clear_queue_nolock(s);
            media_unlock(s);
            if (s->ops->flush != NULL) {
                (void)s->ops->flush(s->context, s->session);
            }
            seek_status = s->ops->seek != NULL
                              ? (int)s->ops->seek(s->context, s->session,
                                                  target, 0)
                              : (int)WN_MEDIA_OK;
            if (seek_status != WN_MEDIA_OK &&
                seek_status != WN_MEDIA_AGAIN &&
                seek_status != WN_MEDIA_CANCELLED) {
                media_lock(s);
                s->thread_error = seek_status;
                snprintf(s->thread_detail, sizeof(s->thread_detail),
                         "media seek failed");
                media_unlock(s);
                media_worker_post(s, WN_MEDIA_EVENT_ERROR,
                                  WN_MEDIA_STATE_ERROR, seek_status, 0, 0,
                                  "media seek failed");
                failed = 1;
            }
            continue;
        }
        needs = s->worker_needs_frames;
        one_shot = s->worker_decode_one;
        if (one_shot) {
            s->worker_decode_one = 0;
        }
        frames = s->frame_count;
        pending = s->worker_pending_valid;
        media_unlock(s);
        if (stop) {
            break;
        }
        if (!needs && !one_shot) {
            media_worker_wait(s, -1);
            continue;
        }
        if (frames >= s->queue_capacity && !pending) {
            media_worker_wait(s, -1);
            continue;
        }
        if (s->eof) {
            media_worker_wait(s, -1);
            continue;
        }
        {
            int step = media_worker_step(s, one_shot);
            if (step < 0) {
                media_lock(s);
                s->thread_error = (int)WN_MEDIA_CORRUPT;
                snprintf(s->thread_detail, sizeof(s->thread_detail),
                         "media decode failed");
                media_unlock(s);
                media_worker_post(s, WN_MEDIA_EVENT_ERROR,
                                  WN_MEDIA_STATE_ERROR, WN_MEDIA_CORRUPT, 0, 0,
                                  "media decode failed");
                failed = 1;
                break;
            }
            if (step > 0) {
                /* Pacing or AGAIN: retry shortly so a clock advance is noticed
                 * even when the UI is not rendering. */
                media_worker_wait(s, 2);
                continue;
            }
        }
        media_wake(s);
    }

    /* MFStartup/CoInitializeEx happened on this thread, so the provider must be
     * closed here too: calling MFShutdown from the UI thread corrupts the COM
     * apartment. Queued frames keep their pooled buffers alive through the
     * lease refcount, so the UI can still drain them after this close.
     */
    if (s->session != NULL && s->ops != NULL && s->ops->close != NULL) {
        s->ops->close(s->context, s->session);
        s->session = NULL;
    }
    return 0;
}
#endif /* _WIN32 */

/* ------------------------------------------------------- UI-side worker sync */

static void media_thread_request_seek(WnMediaNode *m, WnMediaSession *s,
                                      int64_t target_us, int keep_state);

static void media_thread_want(WnMediaSession *s, const WnMediaNode *m,
                              int64_t clock_us)
{
    int want;
    if (s == NULL || !s->threaded) {
        return;
    }
    want = (m->state == WN_MEDIA_STATE_PLAYING ||
            m->state == WN_MEDIA_STATE_BUFFERING ||
            m->state == WN_MEDIA_STATE_SEEKING)
               ? 1
               : 0;
    media_lock(s);
    s->worker_needs_frames = want;
    s->worker_clock_us = clock_us;
    media_unlock(s);
    media_wake(s);
}

/* Drains the worker's 64-slot event ring and applies OPENED/ERROR on the UI
 * thread. Returns 1 when the session was destroyed by a failure. */
static int media_thread_sync(wn_core *core, int node, WnMediaNode *m,
                             WnMediaSession *s, int64_t now_us)
{
    WnMediaWorkerEvent batch[WN_MEDIA_WORKER_EVENT_QUEUE];
    int count = 0;
    int opened;
    int error;
    int dropped;
    wn_media_info info;
    char detail[WN_MEDIA_EVENT_DETAIL];

    while (count < WN_MEDIA_WORKER_EVENT_QUEUE &&
           media_worker_take(s, &batch[count])) {
        count += 1;
    }
    media_lock(s);
    opened = s->thread_opened;
    error = s->thread_error;
    dropped = s->worker_dropped;
    s->worker_dropped = 0;
    info = s->thread_info;
    snprintf(detail, sizeof(detail), "%s", s->thread_detail);
    media_unlock(s);
    if (dropped > 0) {
        m->dropped += dropped;
    }
    if (opened < 0) {
        media_fail(core, node, m, error, detail);
        return 1;
    }
    if (opened == 1 && !s->thread_opened_applied) {
        int i;
        s->thread_opened_applied = 1;
        media_apply_open_info(core, m, &info);
        s->hardware_decode = wn_media_diag_hardware();
        m->state = WN_MEDIA_STATE_PAUSED;
        s->anchor_position_us = 0;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = 0;
        media_queue_event(core, node, WN_MEDIA_EVENT_OPENED, m->state,
                          WN_MEDIA_OK, 0, m->duration_us, detail);
        core->dirty = 1;
        if (s->seek_after_open) {
            s->seek_after_open = 0;
            s->resume_playing = s->play_after_open ? 1 : 0;
            s->seek_target_us = s->seek_after_open_target;
            media_thread_request_seek(m, s, s->seek_after_open_target,
                                      s->resume_playing);
            m->state = WN_MEDIA_STATE_SEEKING;
            media_state_event(core, node, m);
        } else if (((core->nodes[node].media_flags & WN_MEDIA_FLAG_AUTOPLAY) !=
                    0u) ||
                   s->play_after_open) {
            media_start_playing(core, node, m, s, now_us);
            media_state_event(core, node, m);
        } else if (core->nodes[node].media_preload == WN_MEDIA_PRELOAD_AUTO) {
            media_lock(s);
            s->worker_decode_one = 1;
            media_unlock(s);
            media_wake(s);
        }
        /* An OPENED may share the drain with later events; apply them in order. */
        for (i = 0; i < count; ++i) {
            if (batch[i].type == WN_MEDIA_EVENT_ERROR) {
                media_fail(core, node, m, batch[i].error, batch[i].detail);
                return 1;
            }
        }
        return 0;
    }
    {
        int i;
        for (i = 0; i < count; ++i) {
            if (batch[i].type == WN_MEDIA_EVENT_ERROR) {
                media_fail(core, node, m, batch[i].error, batch[i].detail);
                return 1;
            }
        }
    }
    return 0;
}

/* Requests a seek on the worker: bump the serial, drop every frame the UI
 * still holds and let the media thread flush/seek and re-anchor (§3.6 r7). */
static void media_thread_request_seek(WnMediaNode *m, WnMediaSession *s,
                                      int64_t target_us, int keep_state)
{
    media_lock(s);
    s->serial += 1;
    media_clear_queue_nolock(s);
    s->eof = 0;
    s->worker_pending_valid = 0;
    s->worker_seeking = 1;
    s->worker_seek_target = target_us;
    s->worker_command = 1;
    s->worker_command_target = target_us;
    s->worker_command_serial = s->serial;
    s->worker_needs_frames = keep_state ? 1 : 0;
    media_unlock(s);
    media_wake(s);
    (void)m;
}

/* ----------------------------------------------------------- decoding */

static int media_pump_decode(wn_core *core, int node, WnMediaNode *m,
                             WnMediaSession *s, int seeking)
{
    int guard = 0;
    int produced = 0;
    if (s->ops == NULL || s->session == NULL) {
        return 0;
    }
    while (s->frame_count < s->queue_capacity && !s->eof && guard++ < 32) {
        wn_media_packet packet;
        wn_media_status status;
        int receive_guard = 0;
        memset(&packet, 0, sizeof(packet));
        packet.struct_size = (uint32_t)sizeof(packet);
        status = s->ops->read(s->context, s->session, &packet);
        if (status == WN_MEDIA_AGAIN) {
            break;
        }
        if (status == WN_MEDIA_EOF) {
            s->eof = 1;
            break;
        }
        if (status == WN_MEDIA_CANCELLED) {
            return produced;
        }
        if (status != WN_MEDIA_OK) {
            media_fail(core, node, m, (int)status, "media read failed");
            return -1;
        }
        if (packet.type != 0 && packet.type != WN_STREAM_VIDEO) {
            continue; /* E4 has no audio path */
        }
        {
            double decode_ms;
            double t0 = wn_now_ms();
            status = s->ops->decode(s->context, s->session, &packet);
            decode_ms = wn_now_ms() - t0;
            if (status == WN_MEDIA_OK) {
                s->decode_ms_last = decode_ms;
                if (decode_ms > s->decode_ms_worst) {
                    s->decode_ms_worst = decode_ms;
                }
            }
        }
        if (status == WN_MEDIA_AGAIN) {
            continue;
        }
        if (status == WN_MEDIA_EOF) {
            s->eof = 1;
            break;
        }
        if (status == WN_MEDIA_CANCELLED) {
            return produced;
        }
        if (status != WN_MEDIA_OK) {
            media_fail(core, node, m, (int)status, "media decode failed");
            return -1;
        }
        while (s->frame_count < s->queue_capacity && receive_guard++ < 8) {
            WnMediaFrameSlot *slot;
            wn_video_frame frame;
            memset(&frame, 0, sizeof(frame));
            frame.struct_size = (uint32_t)sizeof(frame);
            status = s->ops->receive_video(s->context, s->session, &frame);
            if (status == WN_MEDIA_AGAIN) {
                break;
            }
            if (status == WN_MEDIA_EOF) {
                s->eof = 1;
                break;
            }
            if (status == WN_MEDIA_CANCELLED) {
                return produced;
            }
            if (status != WN_MEDIA_OK) {
                media_fail(core, node, m, (int)status,
                           "media receive_video failed");
                return -1;
            }
            media_note_frame_bytes(s, &frame);
            s->decoded_frames += 1;
            if (seeking && frame.pts_us < s->seek_target_us) {
                /* The provider may return the keyframe before the target. */
                if (frame.lease.release != NULL) {
                    frame.lease.release(frame.lease.context, frame.lease.object);
                }
                m->dropped += 1;
                continue;
            }
            slot = &s->frames[s->frame_count];
            slot->frame = frame;
            slot->serial = s->serial;
            slot->used = 1;
            s->frame_count += 1;
            produced = 1;
        }
    }
    return produced;
}

/* Drops frames already behind the presentation window and counts them. */
static void media_drop_late(WnMediaNode *m, WnMediaSession *s, int64_t clock_us)
{
    int64_t late_before;
    int keep = 0;
    int i;
    if (m->frame_interval_us <= 0) {
        return;
    }
    late_before = clock_us - 2 * m->frame_interval_us;
    for (i = 0; i < s->frame_count; ++i) {
        if (s->frames[i].frame.pts_us < late_before) {
            media_frame_release(&s->frames[i]);
            m->dropped += 1;
        } else {
            if (keep != i) {
                s->frames[keep] = s->frames[i];
                memset(&s->frames[i], 0, sizeof(s->frames[i]));
            }
            keep += 1;
        }
    }
    s->frame_count = keep;
}

static int media_log_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *value = getenv("WN_MEDIA_LOG");
        cached = (value != NULL && value[0] != '\0' &&
                  strcmp(value, "0") != 0)
                     ? 1
                     : 0;
    }
    return cached;
}

int wn_core_media_present(wn_core *core)
{
    int index;
    int uploaded = 0;
    int64_t now_us;
    if (core == NULL) {
        return 0;
    }
    now_us = wn_core_media_now_us(core);
    for (index = 0; index < core->node_count; ++index) {
        WnMediaNode *m;
        WnMediaSession *s;
        int64_t clock_us;
        int64_t lead;
        int64_t target;
        int chosen = -1;
        int i;
        wn_video_frame frame;
        uint64_t texture = 0;
        int have_texture = 0;
        int was_seeking;

        if (!core->alive[index] ||
            core->nodes[index].kind != R2_NODE_VIDEO) {
            continue;
        }
        m = &core->media[index];
        s = m->session;
        if (s == NULL) {
            continue;
        }
        if (m->state != WN_MEDIA_STATE_PLAYING &&
            m->state != WN_MEDIA_STATE_PAUSED &&
            m->state != WN_MEDIA_STATE_BUFFERING &&
            m->state != WN_MEDIA_STATE_SEEKING) {
            continue;
        }
        media_lock(s);
        if (s->threaded) {
            /* A frame decoded before the last seek can still be in the ring if
             * it landed between the UI serial bump and the worker flush. */
            int keep = 0;
            for (i = 0; i < s->frame_count; ++i) {
                if (s->frames[i].serial != s->serial) {
                    media_frame_release(&s->frames[i]);
                    m->dropped += 1;
                } else {
                    if (keep != i) {
                        s->frames[keep] = s->frames[i];
                        memset(&s->frames[i], 0, sizeof(s->frames[i]));
                    }
                    keep += 1;
                }
            }
            s->frame_count = keep;
        }
        if (s->frame_count == 0) {
            media_unlock(s);
            continue;
        }
        clock_us = media_clock_us(core, m, s, now_us);
        if (s->threaded) {
            s->worker_clock_us = clock_us;
        }
        lead = WN_MEDIA_DEFAULT_VSYNC_US;
        if (m->frame_interval_us > 0 &&
            lead > 2 * m->frame_interval_us) {
            lead = 2 * m->frame_interval_us;
        }
        target = clock_us + lead;
        media_drop_late(m, s, clock_us);
        if (s->frame_count == 0) {
            media_unlock(s);
            continue;
        }
        for (i = 0; i < s->frame_count; ++i) {
            if (s->frames[i].frame.pts_us <= target) {
                chosen = i;
            } else {
                break;
            }
        }
        if (chosen < 0) {
            if (m->state == WN_MEDIA_STATE_PAUSED ||
                m->state == WN_MEDIA_STATE_SEEKING) {
                chosen = 0; /* first frame after a seek/open */
            } else {
                media_unlock(s);
                continue; /* ahead of the clock: wait for the next tick */
            }
        }
        /* Frames before the chosen one are superseded, not presented. */
        for (i = 0; i < chosen; ++i) {
            media_frame_release(&s->frames[i]);
            m->dropped += 1;
        }
        frame = s->frames[chosen].frame;
        memset(&s->frames[chosen], 0, sizeof(s->frames[chosen]));
        if (chosen + 1 < s->frame_count) {
            memmove(&s->frames[chosen], &s->frames[chosen + 1],
                    (size_t)(s->frame_count - chosen - 1) *
                        sizeof(s->frames[0]));
        }
        memset(&s->frames[s->frame_count - 1], 0,
               sizeof(s->frames[0]));
        s->frame_count -= 1;
        was_seeking = m->state == WN_MEDIA_STATE_SEEKING;
        media_unlock(s);

        if (core->media_sink != NULL) {
            double t0 = wn_now_ms();
            wn_media_status status = WN_MEDIA_UNSUPPORTED_CODEC;
            int imported = 0;
            if (frame.format == WN_PIXEL_NATIVE &&
                frame.native_texture != NULL &&
                frame.native_kind == WN_NATIVE_D3D11 &&
                core->media_sink->import_native != NULL) {
                /* E5c: the decoder already owns the surface; the sink converts
                 * it on the GPU and never reads it back. */
                status = core->media_sink->import_native(
                    core->media_sink_context, frame.native_texture,
                    frame.native_slice, &frame, &texture);
                imported = status == WN_MEDIA_OK && texture != 0;
            } else if (core->media_sink->upload != NULL) {
                status = core->media_sink->upload(core->media_sink_context,
                                                  &frame, &texture);
            }
            {
                double upload_ms = wn_now_ms() - t0;
                if (imported) {
                    s->import_ms_last = upload_ms;
                    if (m->presented > 4 && upload_ms > s->import_ms_worst) {
                        s->import_ms_worst = upload_ms;
                    }
                    s->native_imports += 1;
                    s->hardware_decode = 1;
                } else {
                    s->upload_ms_last = upload_ms;
                    /* The first frames may create the texture ring and touch
                     * each slot for the first time; that one-time cost is
                     * reported by the sink, not as a steady-state upload. */
                    if (m->presented > 4 && upload_ms > s->upload_ms_worst) {
                        s->upload_ms_worst = upload_ms;
                    }
                }
            }
            have_texture = status == WN_MEDIA_OK && texture != 0;
        }
        if (have_texture) {
            if (m->frame_texture != 0 &&
                core->media_sink->release_texture != NULL) {
                core->media_sink->release_texture(core->media_sink_context,
                                                  m->frame_texture);
            }
            m->frame_texture = texture;
            m->frame_format = frame.format;
            m->frame_color = frame.color;
            m->frame_rotation = frame.rotation_deg;
            uploaded = 1;
        }
        if (m->presented > 0 && frame.pts_us > m->frame_pts_us) {
            m->frame_interval_us = frame.pts_us - m->frame_pts_us;
        } else if (frame.duration_us > 0) {
            m->frame_interval_us = frame.duration_us;
        }
        m->frame_pts_us = frame.pts_us;
        m->frame_duration_us = frame.duration_us;
        m->frame_width = frame.display_width > 0 ? frame.display_width
                                                 : frame.coded_width;
        m->frame_height = frame.display_height > 0 ? frame.display_height
                                                   : frame.coded_height;
        if (m->state != WN_MEDIA_STATE_PLAYING &&
            frame.pts_us >= 0) {
            /* A paused/seeked frame is the new anchor position. */
            m->position_us = frame.pts_us;
            if (s->anchor_position_us != frame.pts_us) {
                s->anchor_position_us = frame.pts_us;
                s->anchor_wall_us = now_us;
            }
        }
        /* The seek is complete only now: the first frame after the target is
         * on screen, so the clock and seek_ms start from this instant. */
        if (was_seeking && have_texture) {
            double seek_ms = (double)(now_us - s->seek_start_wall_us) / 1000.0;
            if (seek_ms < 0.0) {
                seek_ms = 0.0;
            }
            s->seek_ms_last = seek_ms;
            if (seek_ms > s->seek_ms_worst) {
                s->seek_ms_worst = seek_ms;
            }
            s->seek_count += 1;
            s->seek_pending = 0;
            s->anchor_position_us = frame.pts_us;
            s->anchor_wall_us = now_us;
            s->last_progress_position_us = frame.pts_us;
            m->state = s->resume_playing ? WN_MEDIA_STATE_PLAYING
                                         : WN_MEDIA_STATE_PAUSED;
            if (s->threaded) {
                media_thread_want(s, m, m->position_us);
            }
            media_state_event(core, index, m);
        }
        if (frame.lease.release != NULL) {
            frame.lease.release(frame.lease.context, frame.lease.object);
        }
        m->presented += 1;
        if (!m->first_frame_seen) {
            m->first_frame_seen = 1;
            if (s->first_frame_wall_us > 0) {
                double ff = (double)(now_us - s->first_frame_wall_us) / 1000.0;
                s->first_frame_ms = ff >= 0.0 ? ff : 0.0;
            }
            media_queue_event(core, index, WN_MEDIA_EVENT_FIRST_FRAME,
                              m->state, WN_MEDIA_OK, m->position_us,
                              m->duration_us, NULL);
        }
        if (m->frame_width > 0 && m->frame_height > 0) {
            float iw = (float)m->frame_width;
            float ih = (float)m->frame_height;
            if (iw != m->intrinsic_w || ih != m->intrinsic_h) {
                m->intrinsic_w = iw;
                m->intrinsic_h = ih;
                core->needs_layout = 1;
            }
        }
        if (media_log_enabled() && m->presented > 0 &&
            m->presented % 120 == 0) {
            printf("media: node=%d state=%d presented=%d dropped=%d "
                   "queue=%d/%d decode=%.2f/%.2fms upload=%.2f/%.2fms "
                   "seek=%.1fms hw=%d\n",
                   index, m->state, m->presented, m->dropped, s->frame_count,
                   s->queue_capacity, s->decode_ms_last, s->decode_ms_worst,
                   s->upload_ms_last, s->upload_ms_worst, s->seek_ms_last,
                   s->hardware_decode);
            fflush(stdout);
        }
        core->dirty = 1;
    }
    return uploaded;
}

/* -------------------------------------------------------------- ticks */

static void media_tick_playing(wn_core *core, int node, WnMediaNode *m,
                               WnMediaSession *s, int64_t now_us)
{
    int64_t clock_us = media_clock_us(core, m, s, now_us);
    int frames;
    int eof;
    m->position_us = clock_us;
    if (s->threaded) {
        media_thread_want(s, m, clock_us);
    } else if (media_pump_decode(core, node, m, s, 0) < 0) {
        return;
    }
    media_lock(s);
    frames = s->frame_count;
    eof = s->eof;
    media_unlock(s);
    if (eof && frames == 0) {
        if (m->loop) {
            int64_t restart = 0;
            if (s->threaded) {
                media_thread_request_seek(m, s, restart, 1);
            } else {
                if (s->ops->flush != NULL) {
                    s->ops->flush(s->context, s->session);
                }
                if (s->ops->seek != NULL) {
                    s->ops->seek(s->context, s->session, 0, 0);
                }
                media_clear_queue(s);
                s->serial += 1;
                s->eof = 0;
            }
            s->anchor_position_us = restart;
            s->anchor_wall_us = now_us;
            s->last_progress_position_us = restart;
            m->position_us = restart;
            core->dirty = 1;
            return;
        }
        m->state = WN_MEDIA_STATE_ENDED;
        m->position_us = m->duration_us > 0 ? m->duration_us
                                             : s->anchor_position_us;
        media_queue_event(core, node, WN_MEDIA_EVENT_ENDED, m->state,
                          WN_MEDIA_OK, m->position_us, m->duration_us, NULL);
        core->dirty = 1;
        return;
    }
    if (frames == 0) {
        /* Decoder slower than realtime: freeze the clock instead of presenting
         * irregular frames. Resuming needs two frames (see tick_buffering). */
        m->state = WN_MEDIA_STATE_BUFFERING;
        s->buffering_count += 1;
        s->anchor_position_us = m->position_us;
        s->anchor_wall_us = now_us;
        if (s->threaded) {
            media_thread_want(s, m, m->position_us);
        }
        media_state_event(core, node, m);
        core->dirty = 1;
        return;
    }
    if (clock_us - s->last_progress_position_us >= WN_MEDIA_PROGRESS_US) {
        s->last_progress_position_us = clock_us;
        media_queue_event(core, node, WN_MEDIA_EVENT_PROGRESS, m->state,
                          WN_MEDIA_OK, m->position_us, m->duration_us, NULL);
    }
    /* Keep the sink fed while the clock advances. */
    core->dirty = 1;
}

static void media_tick_buffering(wn_core *core, int node, WnMediaNode *m,
                                 WnMediaSession *s, int64_t now_us)
{
    int frames;
    int eof;
    if (s->threaded) {
        media_thread_want(s, m, m->position_us);
    } else if (media_pump_decode(core, node, m, s, 0) < 0) {
        return;
    }
    media_lock(s);
    frames = s->frame_count;
    eof = s->eof;
    media_unlock(s);
    if (eof && frames == 0) {
        if (m->loop) {
            if (s->threaded) {
                media_thread_request_seek(m, s, 0, 1);
            } else {
                if (s->ops->flush != NULL) {
                    s->ops->flush(s->context, s->session);
                }
                if (s->ops->seek != NULL) {
                    s->ops->seek(s->context, s->session, 0, 0);
                }
                media_clear_queue(s);
                s->serial += 1;
                s->eof = 0;
            }
            s->anchor_position_us = 0;
            s->anchor_wall_us = now_us;
            s->last_progress_position_us = 0;
            m->position_us = 0;
            m->state = WN_MEDIA_STATE_PLAYING;
            media_state_event(core, node, m);
            return;
        }
        m->state = WN_MEDIA_STATE_ENDED;
        m->position_us = m->duration_us > 0 ? m->duration_us
                                             : s->anchor_position_us;
        media_queue_event(core, node, WN_MEDIA_EVENT_ENDED, m->state,
                          WN_MEDIA_OK, m->position_us, m->duration_us, NULL);
        core->dirty = 1;
        return;
    }
    if (frames >= 2 || eof) {
        m->state = WN_MEDIA_STATE_PLAYING;
        s->anchor_position_us = m->position_us;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = m->position_us;
        if (s->threaded) {
            media_thread_want(s, m, m->position_us);
        }
        media_state_event(core, node, m);
        core->dirty = 1;
    }
}

/* SEEKING stays until wn_core_media_present uploads the first post-seek frame:
 * starting the clock when a frame is merely queued shows it one vsync late and
 * reports a seek latency the user never saw. */
static void media_tick_seeking(wn_core *core, int node, WnMediaNode *m,
                               WnMediaSession *s, int64_t now_us)
{
    int eof = 0;
    if (s->threaded) {
        media_thread_want(s, m, m->position_us);
    } else if (media_pump_decode(core, node, m, s, 1) < 0) {
        return;
    }
    media_lock(s);
    eof = s->eof;
    media_unlock(s);
    /* A core without a sink cannot upload, so "first presented frame" never
     * happens: settle when the first post-seek frame is decoded. */
    if ((core->media_sink == NULL || core->media_sink->upload == NULL) &&
        media_frame_count_locked(s) > 0) {
        int64_t first_pts;
        media_lock(s);
        first_pts = s->frames[0].frame.pts_us;
        media_unlock(s);
        m->position_us = first_pts;
        s->anchor_position_us = first_pts;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = first_pts;
        s->seek_pending = 0;
        s->seek_count += 1;
        s->seek_ms_last = (double)(now_us - s->seek_start_wall_us) / 1000.0;
        m->state = s->resume_playing ? WN_MEDIA_STATE_PLAYING
                                     : WN_MEDIA_STATE_PAUSED;
        if (s->threaded) {
            media_thread_want(s, m, m->position_us);
        }
        media_state_event(core, node, m);
        core->dirty = 1;
        return;
    }
    /* The decoder hit EOF before the target: settle on the target so the UI is
     * not stuck in SEEKING forever (e.g. seek() to duration). */
    if (eof && media_frame_count_locked(s) == 0) {
        m->position_us = s->seek_target_us;
        s->anchor_position_us = m->position_us;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = m->position_us;
        s->seek_pending = 0;
        m->state = s->resume_playing ? WN_MEDIA_STATE_PLAYING
                                     : WN_MEDIA_STATE_PAUSED;
        if (s->threaded) {
            media_thread_want(s, m, m->position_us);
        }
        media_state_event(core, node, m);
        core->dirty = 1;
    }
}

void wn_core_media_tick(wn_core *core)
{
    int index;
    int64_t now_us;
    if (core == NULL) {
        return;
    }
    now_us = wn_core_media_now_us(core);
    for (index = 0; index < core->node_count; ++index) {
        WnMediaNode *m;
        WnMediaSession *s;
        if (!core->alive[index] ||
            core->nodes[index].kind != R2_NODE_VIDEO) {
            continue;
        }
        m = &core->media[index];
        if (m->auto_open && m->state == WN_MEDIA_STATE_IDLE) {
            if (wn_core_node_media_src(core, index) == NULL ||
                wn_core_node_media_src(core, index)[0] == '\0') {
                m->auto_open = 0; /* host-bound player node, nothing to open */
            } else {
                media_begin_open(core, index, m);
            }
        }
        s = m->session;
        if (s == NULL) {
            continue;
        }
        /* Worker mode: drain OPENED/ERROR and account dropped frames before
         * the UI applies any transition. The session may be destroyed here. */
        if (s->threaded && media_thread_sync(core, index, m, s, now_us)) {
            continue;
        }
        switch (m->state) {
        case WN_MEDIA_STATE_PLAYING:
            media_tick_playing(core, index, m, s, now_us);
            break;
        case WN_MEDIA_STATE_BUFFERING:
            media_tick_buffering(core, index, m, s, now_us);
            break;
        case WN_MEDIA_STATE_SEEKING:
            media_tick_seeking(core, index, m, s, now_us);
            break;
        case WN_MEDIA_STATE_PAUSED:
            if (s->threaded) {
                int64_t clock_us = media_clock_us(core, m, s, now_us);
                media_lock(s);
                s->worker_clock_us = clock_us;
                media_unlock(s);
                media_thread_want(s, m, clock_us);
            } else if (s->decode_one) {
                s->decode_one = 0;
                (void)media_pump_decode(core, index, m, s, 0);
            }
            break;
        default:
            break;
        }
    }
}

int wn_core_media_active(const wn_core *core)
{
    int index;
    if (core == NULL) {
        return 0;
    }
    for (index = 0; index < core->node_count; ++index) {
        const WnMediaNode *m;
        if (!core->alive[index] ||
            core->nodes[index].kind != R2_NODE_VIDEO) {
            continue;
        }
        m = &core->media[index];
        if (m->auto_open) {
            return 1;
        }
        if (m->session != NULL &&
            (m->state == WN_MEDIA_STATE_OPENING ||
             m->state == WN_MEDIA_STATE_PLAYING ||
             m->state == WN_MEDIA_STATE_BUFFERING ||
             m->state == WN_MEDIA_STATE_SEEKING ||
             m->session->decode_one ||
             media_frame_count_locked(m->session) > 0)) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------ controls */

int wn_core_media_open(wn_core *core, int node)
{
    WnMediaNode *m = media_node(core, node);
    const char *src;
    if (m == NULL || core->media_registry == NULL) {
        return -1;
    }
    src = wn_core_node_media_src(core, node);
    if (src == NULL || src[0] == '\0') {
        /* Source-less host-bound player node: typed ERROR, never a crash. */
        media_session_destroy(core, m);
        media_release_texture(core, m);
        media_purge_events(core, node);
        m->state = WN_MEDIA_STATE_ERROR;
        m->error = WN_MEDIA_UNSUPPORTED_CONTAINER;
        m->position_us = 0;
        m->auto_open = 0;
        media_queue_event(core, node, WN_MEDIA_EVENT_ERROR,
                          WN_MEDIA_STATE_ERROR, WN_MEDIA_UNSUPPORTED_CONTAINER,
                          0, 0, "video node has no source (host-bound player node)");
        core->dirty = 1;
        return -2;
    }
    media_begin_open(core, node, m);
    /* `open` is asynchronous by contract: the request was accepted even when
     * the provider chain fails inline; the result is the queued ERROR event. */
    return 0;
}

int wn_core_media_play(wn_core *core, int node)
{
    WnMediaNode *m = media_node(core, node);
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
            media_thread_want(s, m, m->position_us);
        }
        return 0;
    }
    if (m->state == WN_MEDIA_STATE_ENDED) {
        /* play() from ENDED restarts at 0 without a new session. */
        if (s->threaded) {
            media_thread_request_seek(m, s, 0, 1);
        } else {
            if (s->ops != NULL && s->ops->flush != NULL) {
                s->ops->flush(s->context, s->session);
            }
            if (s->ops != NULL && s->ops->seek != NULL) {
                s->ops->seek(s->context, s->session, 0, 0);
            }
            media_clear_queue(s);
            s->serial += 1;
            s->eof = 0;
            s->seek_target_us = 0;
        }
        m->position_us = 0;
    }
    media_start_playing(core, node, m, s, now_us);
    if (s->threaded) {
        media_thread_want(s, m, m->position_us);
    }
    media_state_event(core, node, m);
    core->dirty = 1;
    return 0;
}

int wn_core_media_pause(wn_core *core, int node)
{
    WnMediaNode *m = media_node(core, node);
    int64_t now_us;
    if (m == NULL) {
        return -1;
    }
    if (m->state == WN_MEDIA_STATE_PLAYING ||
        m->state == WN_MEDIA_STATE_BUFFERING) {
        now_us = wn_core_media_now_us(core);
        m->position_us = media_clock_us(core, m, m->session, now_us);
        m->state = WN_MEDIA_STATE_PAUSED;
        if (m->session != NULL) {
            WnMediaSession *s = m->session;
            s->resume_playing = 0;
            s->decode_one = 0;
            if (s->threaded) {
                media_lock(s);
                s->worker_decode_one = 0;
                s->worker_needs_frames = 0;
                media_clear_queue_nolock(s);
                media_unlock(s);
                media_wake(s);
            } else {
                /* Frames decoded ahead are not presented while paused: the
                 * last presented frame stays frozen and the position does not
                 * move. */
                media_clear_queue(s);
            }
        }
        media_state_event(core, node, m);
        core->dirty = 1;
    }
    return 0;
}

int wn_core_media_seek(wn_core *core, int node, int64_t position_us)
{
    WnMediaNode *m = media_node(core, node);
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
        core->dirty = 1;
        return 0;
    }
    if (s->threaded && m->state == WN_MEDIA_STATE_OPENING) {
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
        media_thread_request_seek(m, s, position_us, s->resume_playing);
        m->state = WN_MEDIA_STATE_SEEKING;
        media_state_event(core, node, m);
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
            media_fail(core, node, m, (int)status, "media seek failed");
            return -2;
        }
    }
    media_clear_queue(s);
    s->serial += 1;
    s->eof = 0;
    s->seek_target_us = position_us;
    s->anchor_position_us = position_us;
    s->anchor_wall_us = wn_core_media_now_us(core);
    s->last_progress_position_us = position_us;
    s->seek_start_wall_us = s->anchor_wall_us;
    s->seek_pending = 1;
    m->state = WN_MEDIA_STATE_SEEKING;
    media_state_event(core, node, m);
    core->dirty = 1;
    return 0;
}

int wn_core_media_set_volume(wn_core *core, int node, float gain)
{
    WnMediaNode *m = media_node(core, node);
    if (m == NULL || !isfinite(gain) || gain < 0.0f || gain > 1.0f) {
        return -1;
    }
    m->volume = gain;
    return 0;
}

int wn_core_media_set_muted(wn_core *core, int node, int muted)
{
    WnMediaNode *m = media_node(core, node);
    if (m == NULL) {
        return -1;
    }
    m->muted = muted != 0 ? 1u : 0u;
    return 0;
}

int wn_core_media_set_loop(wn_core *core, int node, int loop)
{
    WnMediaNode *m = media_node(core, node);
    if (m == NULL) {
        return -1;
    }
    m->loop = loop != 0 ? 1u : 0u;
    return 0;
}

int wn_core_media_set_source(wn_core *core, int node, const char *path)
{
    WnMediaNode *m = media_node(core, node);
    char *copy;
    if (m == NULL || path == NULL || path[0] == '\0' ||
        strstr(path, "://") != NULL) {
        return -1;
    }
    copy = wn_strdup_(path);
    if (copy == NULL) {
        return -2;
    }
    media_session_destroy(core, m);
    media_release_texture(core, m);
    wn_free_(m->source_override);
    media_purge_events(core, node);
    m->source_override = copy;
    m->state = WN_MEDIA_STATE_IDLE;
    m->error = WN_MEDIA_OK;
    m->position_us = 0;
    m->duration_us = 0;
    m->stream_flags = 0;
    m->intrinsic_w = 0.0f;
    m->intrinsic_h = 0.0f;
    m->presented = 0;
    m->dropped = 0;
    /* Re-apply preload: the next tick opens when it is metadata or auto. */
    m->auto_open = core->nodes[node].media_preload >= WN_MEDIA_PRELOAD_METADATA
                       ? 1u
                       : 0u;
    core->dirty = 1;
    core->needs_layout = 1;
    return 0;
}

int wn_core_media_get_state(const wn_core *core, int node,
                            wn_media_state_info *out)
{
    const WnMediaNode *m;
    int64_t now_us;
    if (!wn_core_node_is_video(core, node) || out == NULL) {
        return -1;
    }
    m = &core->media[node];
    now_us = wn_core_media_now_us(core);
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->state = m->state;
    out->error = m->error;
    out->position_us = media_clock_us(core, (WnMediaNode *)m, m->session,
                                      now_us);
    out->duration_us = m->duration_us;
    out->stream_flags = m->stream_flags;
    out->volume = m->volume;
    out->muted = m->muted;
    out->loop = m->loop;
    return 0;
}

void wn_core_media_close(wn_core *core, int node)
{
    WnMediaNode *m;
    if (core == NULL || !wn_core_node_is_video(core, node)) {
        return;
    }
    m = &core->media[node];
    media_purge_events(core, node);
    media_reset_node(core, m);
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
        media_reset_node(core, &core->media[index]);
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

int wn_core_media_metrics(const wn_core *core, int node, wn_media_metrics *out)
{
    const WnMediaNode *m;
    const WnMediaSession *s;
    if (core == NULL || out == NULL || !wn_core_node_is_video(core, node)) {
        return -1;
    }
    m = &core->media[node];
    s = m->session;
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->presented = m->presented;
    out->dropped = m->dropped;
    if (s == NULL) {
        return 0;
    }
    media_lock((WnMediaSession *)s);
    out->queue_depth = s->frame_count;
    out->queue_capacity = s->queue_capacity;
    out->decoded = s->decoded_frames;
    out->decode_ms_last = s->decode_ms_last;
    out->decode_ms_worst = s->decode_ms_worst;
    media_unlock((WnMediaSession *)s);
    out->upload_ms_last = s->upload_ms_last;
    out->upload_ms_worst = s->upload_ms_worst;
    out->seek_ms_last = s->seek_ms_last;
    out->seek_ms_worst = s->seek_ms_worst;
    out->seek_count = s->seek_count;
    out->buffering_count = s->buffering_count;
    out->hardware_decode = s->hardware_decode;
    out->first_frame_ms = s->first_frame_ms;
    out->native_imports = s->native_imports;
    out->import_ms_last = s->import_ms_last;
    out->import_ms_worst = s->import_ms_worst;
    return 0;
}

/* --------------------------------------------------- E5a2 snapshot ---- */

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
