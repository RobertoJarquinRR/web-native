/*
 * session.c - the per-node media state machine.
 *
 * E4 of docs/media-v1.md: one session per live <video> node and the documented
 * transitions (IDLE -> OPENING -> PAUSED/PLAYING -> BUFFERING -> SEEKING ->
 * ENDED/ERROR). This unit owns the session record lifetime, the deterministic
 * provider open chain, the typed event transitions and the inline tick; the
 * worker variant lives in worker.c and the clock arithmetic in clock.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media/audio/audio_internal.h"
#include "session_internal.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#if defined(_WIN32)
/* Entry point of the per-session media thread (worker.c). */
DWORD WINAPI wn_media_thread_main(LPVOID arg);
#endif

void wn_media_session_destroy(wn_core *core, WnMediaNode *m)
{
    WnMediaSession *s = m->session;
    if (s == NULL) {
        return;
    }
#if defined(_WIN32)
    if (s->threaded && s->thread_running) {
        int joined = 0;
        wn_media_lock(s);
        s->thread_stop = 1;
        wn_media_wake(s);
        wn_media_unlock(s);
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
                wn_media_core_add_thread_leak(core);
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
    wn_media_audio_close(s);
    wn_media_clear_queue(s);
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
void wn_media_node_reset(wn_core *core, WnMediaNode *m)
{
    wn_media_session_destroy(core, m);
    wn_media_release_texture(core, m);
    m->state = WN_MEDIA_STATE_IDLE;
    m->error = WN_MEDIA_OK;
    m->position_us = 0;
    m->pending_start_us = 0;
    m->has_pending_start = 0;
    m->duration_us = 0;
    m->stream_flags = 0;
    m->auto_open = 0;
    m->intrinsic_w = 0.0f;
    m->intrinsic_h = 0.0f;
    m->presented = 0;
    m->dropped = 0;
    m->control_drag = 0;   /* close cancels a native-controls drag */
}

void wn_media_session_fail(wn_core *core, int node, WnMediaNode *m, int status,
                           const char *detail)
{
    wn_media_session_destroy(core, m);
    m->state = WN_MEDIA_STATE_ERROR;
    m->error = status;
    m->auto_open = 0;
    m->position_us = 0;
    /* A failed open consumes the IDLE start: the next attempt must not
     * silently resume at a position the host asked for another attempt. */
    m->pending_start_us = 0;
    m->has_pending_start = 0;
    m->control_drag = 0;
    wn_media_event_push(core, node, WN_MEDIA_EVENT_ERROR, WN_MEDIA_STATE_ERROR,
                        status, m->position_us, m->duration_us, detail);
    wn_media_core_dirty(core);
}

void wn_media_session_state_event(wn_core *core, int node, WnMediaNode *m)
{
    wn_media_event_push(core, node, WN_MEDIA_EVENT_STATE, m->state, WN_MEDIA_OK,
                        m->position_us, m->duration_us, NULL);
}

/* Walks the deterministic chain. Only UNSUPPORTED_* moves to the next provider;
 * IO/CORRUPT/OOM are the same file and are reported immediately (§3.10). The
 * entries are a per-session snapshot so the worker never touches the registry. */
int wn_media_open_chain_refs(const WnMediaProviderRef *refs, int count,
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
        /* E5b: AUTO decodes and renders, MUTED decodes with gain 0 (the
         * device clock stays master, so unmute needs no reopen), OFF is the
         * silent path used when no audio backend is installed. */
        desc.flags = (s->audio.enabled
                          ? (s->audio.muted ? WN_MEDIA_OPEN_AUDIO_MUTED
                                            : WN_MEDIA_OPEN_AUDIO_AUTO)
                          : WN_MEDIA_OPEN_AUDIO_OFF) |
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

void wn_media_session_start_playing(wn_core *core, int node, WnMediaNode *m,
                                    WnMediaSession *s, int64_t now_us)
{
    (void)core;
    (void)node;
    s->anchor_position_us = m->position_us;
    s->anchor_wall_us = now_us;
    s->last_progress_position_us = m->position_us;
    m->state = WN_MEDIA_STATE_PLAYING;
    wn_media_audio_play(s, 1);
}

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

void wn_media_begin_open(wn_core *core, int node, WnMediaNode *m)
{
    const char *src = wn_core_node_media_src(core, node);
    WnMediaSession *s;
    wn_media_info info;
    char detail[WN_MEDIA_EVENT_DETAIL];
    int status = 0;
    int64_t now_us;

    m->auto_open = 0;
    if (src == NULL || src[0] == '\0') {
        wn_media_session_fail(core, node, m, WN_MEDIA_UNSUPPORTED_CONTAINER,
                              "video node has no source "
                              "(host-bound player node)");
        return;
    }
    wn_media_event_purge(core, node);
    /* A fresh request drops the previous frame; the poster is painted again. */
    wn_media_session_destroy(core, m);
    wn_media_release_texture(core, m);
    m->state = WN_MEDIA_STATE_OPENING;
    m->error = WN_MEDIA_OK;
    /* An explicit IDLE seek is the start position of this session; the
     * flag stays set until the open applies it (thread_sync in worker
     * mode, inline below otherwise). */
    m->position_us = m->has_pending_start ? m->pending_start_us : 0;
    m->duration_us = 0;
    m->stream_flags = 0;
    m->intrinsic_w = 0.0f;
    m->intrinsic_h = 0.0f;
    m->presented = 0;
    m->dropped = 0;

    s = (WnMediaSession *)calloc(1, sizeof(*s));
    if (s == NULL) {
        wn_media_session_fail(core, node, m, WN_MEDIA_OOM,
                              "out of memory allocating the media session");
        return;
    }
    m->session = s;
    s->queue_capacity = WN_MEDIA_VIDEO_QUEUE;
    {
        const char *audio_env = getenv("WN_MEDIA_AUDIO");
        int audio_off = audio_env != NULL &&
                        (strcmp(audio_env, "off") == 0 ||
                         strcmp(audio_env, "0") == 0);
        wn_media_audio_begin(core, s,
                             !audio_off &&
                                 wn_media_core_audio_backend(core) != NULL,
                             m->muted);
        /* A host that set volume/mute before open() keeps that intent: the
         * setter only had the node, not the sink. */
        s->audio.gain = m->muted ? 0.0f : m->volume;
    }
    s->first_frame_wall_us = wn_core_media_now_us(core);
    s->thread_src = wn_strdup_(src);
    s->thread_loop = m->loop;
    {
        const wn_video_sink_ops *sink = wn_media_core_sink(core);
        if (sink != NULL && sink->formats != NULL) {
            s->allowed_formats = sink->formats(wn_media_core_sink_context(core));
        }
        if (sink != NULL && sink->native_kind != NULL) {
            s->native_kind = sink->native_kind(wn_media_core_sink_context(core));
        }
        if (s->native_kind == WN_NATIVE_D3D11 && sink != NULL &&
            sink->device != NULL &&
            !sink->device(wn_media_core_sink_context(core),
                          &s->native_device)) {
            s->native_device = NULL;
        }
    }
    if (s->thread_src == NULL || media_snapshot_providers(core, s) != 0) {
        wn_media_session_fail(core, node, m, WN_MEDIA_OOM,
                              "out of memory allocating the media session");
        return;
    }

    if (wn_media_core_threads(core)) {
#if defined(_WIN32)
        CRITICAL_SECTION *cs = (CRITICAL_SECTION *)calloc(1, sizeof(*cs));
        CONDITION_VARIABLE *cond =
            (CONDITION_VARIABLE *)calloc(1, sizeof(*cond));
        if (cs == NULL || cond == NULL) {
            free(cs);
            free(cond);
            wn_media_session_fail(core, node, m, WN_MEDIA_OOM,
                                  "out of memory allocating the media thread");
            return;
        }
        InitializeCriticalSection(cs);
        InitializeConditionVariable(cond);
        s->thread_mutex = cs;
        s->thread_cond = cond;
        s->threaded = 1;
        s->thread_running = 1;
        s->thread_handle =
            CreateThread(NULL, 0, wn_media_thread_main, s, 0, NULL);
        if (s->thread_handle == NULL) {
            s->threaded = 0;
            s->thread_running = 0;
            DeleteCriticalSection(cs);
            free(cs);
            free(cond);
            s->thread_mutex = NULL;
            s->thread_cond = NULL;
            wn_media_session_fail(core, node, m, WN_MEDIA_INTERNAL,
                                  "could not start the media thread");
            return;
        }
        wn_media_core_dirty(core);
        return;
#else
        /* The product target is Windows; other builds keep the inline loop. */
        wn_media_core_set_threads(core, 0);
#endif
    }

    memset(&info, 0, sizeof(info));
    info.struct_size = (uint32_t)sizeof(info);
    if (wn_media_open_chain_refs(s->thread_providers, s->thread_provider_count,
                                 src, m->loop, s, &info, detail, sizeof(detail),
                                 &status) != 0) {
        wn_media_session_fail(core, node, m, status, detail);
        return;
    }
    wn_media_apply_open_info(core, node, m, &info);
    s->hardware_decode = wn_media_diag_hardware();
    if (m->has_pending_start) {
        /* 3.9: the IDLE seek is the start position. Seek before decoding so
         * the first frame comes from the target, not from zero. */
        int64_t start_us = m->pending_start_us;
        if (m->duration_us > 0 && start_us > m->duration_us) {
            start_us = m->duration_us;
        }
        if (start_us > 0 && s->ops != NULL) {
            wn_media_status seek_status = WN_MEDIA_OK;
            if (s->ops->flush != NULL) {
                s->ops->flush(s->context, s->session);
            }
            if (s->ops->seek != NULL) {
                seek_status =
                    s->ops->seek(s->context, s->session, start_us, 0);
            }
            if (seek_status != WN_MEDIA_OK &&
                seek_status != WN_MEDIA_AGAIN &&
                seek_status != WN_MEDIA_CANCELLED) {
                wn_media_session_fail(core, node, m, (int)seek_status,
                                      "media seek failed on open");
                return;
            }
            wn_media_clear_queue(s);
            s->serial += 1;
            s->eof = 0;
        }
        m->position_us = start_us;
        m->pending_start_us = 0;
        m->has_pending_start = 0;
    }
    m->state = WN_MEDIA_STATE_PAUSED;
    now_us = wn_core_media_now_us(core);
    s->anchor_position_us = m->position_us;
    s->anchor_wall_us = now_us;
    s->last_progress_position_us = m->position_us;
    wn_media_audio_detail(s, &info, detail, sizeof(detail));
    wn_media_event_push(core, node, WN_MEDIA_EVENT_OPENED, m->state,
                        WN_MEDIA_OK, m->position_us, m->duration_us, detail);
    wn_media_core_dirty(core);

    if (wn_media_core_autoplay(core, node)) {
        wn_media_session_start_playing(core, node, m, s, now_us);
        wn_media_session_state_event(core, node, m);
    } else if (wn_media_core_preload_auto(core, node)) {
        s->decode_one = 1;
    }
}

static void media_tick_playing(wn_core *core, int node, WnMediaNode *m,
                               WnMediaSession *s, int64_t now_us)
{
    int64_t clock_us = wn_media_clock_us(core, m, s, now_us);
    int frames;
    int eof;
    m->position_us = clock_us;
    if (s->threaded) {
        wn_media_thread_want(s, m, clock_us);
    } else if (wn_media_pump_decode(core, node, m, s, 0) < 0) {
        return;
    }
    wn_media_lock(s);
    frames = s->frame_count;
    eof = s->eof;
    wn_media_unlock(s);
    if (eof && frames == 0) {
        if (m->loop) {
            int64_t restart = 0;
            if (s->threaded) {
                wn_media_thread_request_seek(m, s, restart, 1);
            } else {
                if (s->ops->flush != NULL) {
                    s->ops->flush(s->context, s->session);
                }
                if (s->ops->seek != NULL) {
                    s->ops->seek(s->context, s->session, 0, 0);
                }
                wn_media_clear_queue(s);
                s->worker_pending_valid = 0;
                s->serial += 1;
                s->eof = 0;
            }
            wn_media_audio_flush(s);
            s->anchor_position_us = restart;
            s->anchor_wall_us = now_us;
            s->last_progress_position_us = restart;
            m->position_us = restart;
            wn_media_core_dirty(core);
            return;
        }
        m->state = WN_MEDIA_STATE_ENDED;
        m->position_us = m->duration_us > 0 ? m->duration_us
                                             : s->anchor_position_us;
        wn_media_audio_play(s, 0);
        wn_media_audio_flush(s);
        wn_media_event_push(core, node, WN_MEDIA_EVENT_ENDED, m->state,
                            WN_MEDIA_OK, m->position_us, m->duration_us, NULL);
        wn_media_core_dirty(core);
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
            wn_media_thread_want(s, m, m->position_us);
        }
        wn_media_session_state_event(core, node, m);
        wn_media_core_dirty(core);
        return;
    }
    if (clock_us - s->last_progress_position_us >= WN_MEDIA_PROGRESS_US) {
        s->last_progress_position_us = clock_us;
        wn_media_event_push(core, node, WN_MEDIA_EVENT_PROGRESS, m->state,
                            WN_MEDIA_OK, m->position_us, m->duration_us, NULL);
    }
    /* Keep the sink fed while the clock advances. This asks the view for the
     * current frame, not for a repaint: the geometry did not change. */
    wn_media_core_want_frame(core);
}

static void media_tick_buffering(wn_core *core, int node, WnMediaNode *m,
                                 WnMediaSession *s, int64_t now_us)
{
    int frames;
    int eof;
    if (s->threaded) {
        wn_media_thread_want(s, m, m->position_us);
    } else if (wn_media_pump_decode(core, node, m, s, 0) < 0) {
        return;
    }
    wn_media_lock(s);
    frames = s->frame_count;
    eof = s->eof;
    wn_media_unlock(s);
    if (eof && frames == 0) {
        if (m->loop) {
            if (s->threaded) {
                wn_media_thread_request_seek(m, s, 0, 1);
            } else {
                if (s->ops->flush != NULL) {
                    s->ops->flush(s->context, s->session);
                }
                if (s->ops->seek != NULL) {
                    s->ops->seek(s->context, s->session, 0, 0);
                }
                wn_media_clear_queue(s);
                s->worker_pending_valid = 0;
                s->serial += 1;
                s->eof = 0;
            }
            wn_media_audio_flush(s);
            s->anchor_position_us = 0;
            s->anchor_wall_us = now_us;
            s->last_progress_position_us = 0;
            m->position_us = 0;
            m->state = WN_MEDIA_STATE_PLAYING;
            wn_media_session_state_event(core, node, m);
            return;
        }
        m->state = WN_MEDIA_STATE_ENDED;
        m->position_us = m->duration_us > 0 ? m->duration_us
                                             : s->anchor_position_us;
        wn_media_event_push(core, node, WN_MEDIA_EVENT_ENDED, m->state,
                            WN_MEDIA_OK, m->position_us, m->duration_us, NULL);
        wn_media_core_dirty(core);
        return;
    }
    if (frames >= 2 || eof) {
        m->state = WN_MEDIA_STATE_PLAYING;
        s->anchor_position_us = m->position_us;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = m->position_us;
        if (s->threaded) {
            wn_media_thread_want(s, m, m->position_us);
        }
        wn_media_session_state_event(core, node, m);
        wn_media_core_dirty(core);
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
        wn_media_thread_want(s, m, m->position_us);
    } else if (wn_media_pump_decode(core, node, m, s, 1) < 0) {
        return;
    }
    wn_media_lock(s);
    eof = s->eof;
    wn_media_unlock(s);
    /* A core without a sink cannot upload, so "first presented frame" never
     * happens: settle when the first post-seek frame is decoded. */
    if ((wn_media_core_sink(core) == NULL ||
         wn_media_core_sink(core)->upload == NULL) &&
        wn_media_frame_count(s) > 0) {
        int64_t first_pts;
        wn_media_lock(s);
        first_pts = s->frames[0].frame.pts_us;
        wn_media_unlock(s);
        m->position_us = first_pts;
        s->anchor_position_us = first_pts;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = first_pts;
        s->seek_pending = 0;
        s->seek_count += 1;
        s->seek_ms_last = (double)(now_us - s->seek_start_wall_us) / 1000.0;
        m->state = s->resume_playing ? WN_MEDIA_STATE_PLAYING
                                     : WN_MEDIA_STATE_PAUSED;
        /* The seek flushed the sink and left it paused; the state alone does
         * not re-arm it, so a resumed file would play video in silence. */
        wn_media_audio_play(s, s->resume_playing);
        if (s->threaded) {
            wn_media_thread_want(s, m, m->position_us);
        }
        wn_media_session_state_event(core, node, m);
        wn_media_core_dirty(core);
        return;
    }
    /* The decoder hit EOF before the target: settle on the target so the UI is
     * not stuck in SEEKING forever (e.g. seek() to duration). */
    if (eof && wn_media_frame_count(s) == 0) {
        m->position_us = s->seek_target_us;
        s->anchor_position_us = m->position_us;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = m->position_us;
        s->seek_pending = 0;
        m->state = s->resume_playing ? WN_MEDIA_STATE_PLAYING
                                     : WN_MEDIA_STATE_PAUSED;
        /* The seek flushed the sink and left it paused; the state alone does
         * not re-arm it, so a resumed file would play video in silence. */
        wn_media_audio_play(s, s->resume_playing);
        if (s->threaded) {
            wn_media_thread_want(s, m, m->position_us);
        }
        wn_media_session_state_event(core, node, m);
        wn_media_core_dirty(core);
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
    for (index = 0; index < wn_media_core_node_count(core); ++index) {
        WnMediaNode *m;
        WnMediaSession *s;
        if (!wn_core_node_is_video(core, index)) {
            continue;
        }
        m = wn_media_core_media(core, index);
        if (m->auto_open && m->state == WN_MEDIA_STATE_IDLE) {
            if (wn_core_node_media_src(core, index) == NULL ||
                wn_core_node_media_src(core, index)[0] == '\0') {
                m->auto_open = 0; /* host-bound player node, nothing to open */
            } else {
                wn_media_begin_open(core, index, m);
            }
        }
        s = m->session;
        if (s == NULL) {
            continue;
        }
        /* Worker mode: drain OPENED/ERROR and account dropped frames before
         * the UI applies any transition. The session may be destroyed here. */
        if (s->threaded && wn_media_thread_sync(core, index, m, s, now_us)) {
            continue;
        }
        /* E5b: poll the sink on the UI thread so LOST/RESTORED are delivered
         * from the same thread as every other media event (3.8). */
        wn_media_audio_tick(core, index, m, s, now_us);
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
                int64_t clock_us = wn_media_clock_us(core, m, s, now_us);
                wn_media_lock(s);
                s->worker_clock_us = clock_us;
                wn_media_unlock(s);
                wn_media_thread_want(s, m, clock_us);
            } else if (s->decode_one) {
                s->decode_one = 0;
                (void)wn_media_pump_decode(core, index, m, s, 0);
            }
            break;
        default:
            break;
        }
    }
}
