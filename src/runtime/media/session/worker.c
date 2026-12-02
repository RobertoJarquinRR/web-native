/*
 * worker.c - the worker-mode media thread and its UI-side handshake.
 *
 * E5a of docs/media-v1.md (3.6): one thread per session, the mutex/condition
 * variable, the UI -> worker command queue (seek), the clock pacing that holds
 * a decoded packet back, and the media -> UI event ring drained on tick.
 * Inline sessions never enter this path: the locks are no-ops and the E4
 * no-lock contract on the UI thread is unchanged.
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

void wn_media_lock(WnMediaSession *s)
{
    if (s != NULL && s->threaded && s->thread_mutex != NULL) {
#if defined(_WIN32)
        EnterCriticalSection((CRITICAL_SECTION *)s->thread_mutex);
#endif
    }
}

void wn_media_unlock(WnMediaSession *s)
{
    if (s != NULL && s->threaded && s->thread_mutex != NULL) {
#if defined(_WIN32)
        LeaveCriticalSection((CRITICAL_SECTION *)s->thread_mutex);
#endif
    }
}

void wn_media_wake(WnMediaSession *s)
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
    wn_media_lock(s);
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
    wn_media_unlock(s);
}

static int media_worker_take(WnMediaSession *s, WnMediaWorkerEvent *out)
{
    int index;
    if (s == NULL || out == NULL) {
        return 0;
    }
    wn_media_lock(s);
    if (s->worker_event_count == 0) {
        wn_media_unlock(s);
        return 0;
    }
    index = s->worker_event_head;
    *out = s->worker_events[index];
    s->worker_event_head = (index + 1) % WN_MEDIA_WORKER_EVENT_QUEUE;
    s->worker_event_count -= 1;
    wn_media_unlock(s);
    return 1;
}

int wn_core_set_media_threads(wn_core *core, int enabled)
{
    if (core == NULL) {
        return -1;
    }
#if defined(_WIN32)
    wn_media_core_set_threads(core, enabled ? 1 : 0);
#else
    (void)enabled;
    wn_media_core_set_threads(core, 0);
#endif
    return wn_media_core_threads(core);
}

int wn_core_media_threads(const wn_core *core)
{
    return wn_media_core_threads(core);
}

int wn_core_media_thread_leaks(const wn_core *core)
{
    return wn_media_core_thread_leaks(core);
}

#if defined(_WIN32)
static void media_worker_wait(WnMediaSession *s, int wait_ms)
{
    wn_media_lock(s);
    if (wait_ms <= 0) {
        SleepConditionVariableCS((CONDITION_VARIABLE *)s->thread_cond,
                                 (CRITICAL_SECTION *)s->thread_mutex, INFINITE);
    } else {
        SleepConditionVariableCS((CONDITION_VARIABLE *)s->thread_cond,
                                 (CRITICAL_SECTION *)s->thread_mutex,
                                 (DWORD)wait_ms);
    }
    wn_media_unlock(s);
}

/* Pushes one decoded frame. Frames decoded for an older serial, or after the
 * UI asked the worker to stop decoding, are released and counted. The oldest
 * frame is dropped when the ring is full (§3.6).
 *
 * The accept decision is taken under thread_mutex, the same lock close()
 * holds when it sets thread_stop before waiting for this thread and draining
 * the ring. A frame that loses that race is therefore never enqueued: it is
 * released here, on the producing thread, which may be the detached thread of
 * a session the UI already forgot (§3.6 rule 4). A joined session can thus
 * never publish into a ring close() already drained. */
static void media_worker_push(WnMediaSession *s, const wn_video_frame *frame,
                              int serial, int one_shot)
{
    WnMediaFrameSlot *slot;
    int accept;
    wn_media_lock(s);
    wn_media_note_frame_bytes(s, frame);
    accept = !s->thread_stop && (serial == s->serial) &&
             (s->worker_needs_frames || one_shot || s->worker_seeking);
    if (accept && s->frame_count >= s->queue_capacity) {
        wn_media_frame_release(&s->frames[0]);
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
        wn_media_unlock(s);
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
    wn_media_unlock(s);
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
    wn_media_lock(s);
    serial = s->serial;
    seeking = s->worker_seeking;
    target = s->worker_seek_target;
    clock = s->worker_clock_us;
    wn_media_unlock(s);

    if (!s->worker_pending_valid) {
        wn_media_packet packet;
        memset(&packet, 0, sizeof(packet));
        packet.struct_size = (uint32_t)sizeof(packet);
        status = s->ops->read(s->context, s->session, &packet);
        if (status == WN_MEDIA_AGAIN) {
            return 1;
        }
        if (status == WN_MEDIA_EOF) {
            wn_media_lock(s);
            s->eof = 1;
            wn_media_unlock(s);
            return 0;
        }
        if (status == WN_MEDIA_CANCELLED) {
            return 0;
        }
        if (status != WN_MEDIA_OK) {
            return -1;
        }
        if (packet.type != 0 && packet.type != WN_STREAM_VIDEO &&
            packet.type != WN_STREAM_AUDIO) {
            return 0;
        }
        s->worker_packet = packet;
        s->worker_pending_valid = 1;
    }

    /* Clock pacing: hold a far-ahead packet until presentation catches up so
     * a fast decoder cannot discard the frames the UI still needs. Audio is
     * paced tighter (150 ms, inside the 200 ms sink ring) so the worker is
     * never blocked on a full ring while it still has video to decode; without
     * this the single media thread starves video at ~10 fps. */
    if (!seeking) {
        int frames;
        int audio = s->worker_packet.type == WN_STREAM_AUDIO;
        int64_t lead = audio ? 150000 : WN_MEDIA_DECODE_LEAD_US;
        wn_media_lock(s);
        frames = s->frame_count;
        clock = s->worker_clock_us;
        wn_media_unlock(s);
        if ((audio || frames > 0) &&
            s->worker_packet.pts_us > clock + lead) {
            return 1;
        }
    }

    if (s->worker_packet.type == WN_STREAM_AUDIO) {
        int audio_status = 0;
        int step;
        s->worker_pending_valid = 0;
        step = wn_media_audio_decode_packet(s, &s->worker_packet,
                                            &audio_status);
        if (step < 0) {
            return -1;
        }
        return step > 0 ? 1 : 0;
    }

    {
        double decode_ms;
        double t0 = wn_now_ms();
        status = s->ops->decode(s->context, s->session, &s->worker_packet);
        decode_ms = wn_now_ms() - t0;
        if (status == WN_MEDIA_OK) {
            wn_media_lock(s);
            s->decode_ms_last = decode_ms;
            if (decode_ms > s->decode_ms_worst) {
                s->decode_ms_worst = decode_ms;
            }
            wn_media_unlock(s);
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
            wn_media_lock(s);
            s->eof = 1;
            wn_media_unlock(s);
            break;
        }
        if (status == WN_MEDIA_CANCELLED) {
            break;
        }
        if (status != WN_MEDIA_OK) {
            return -1;
        }
        wn_media_note_frame_bytes(s, &frame);
        wn_media_lock(s);
        s->decoded_frames += 1;
        wn_media_unlock(s);
        if (seeking && frame.pts_us < target) {
            /* The provider may return the keyframe before the target. */
            if (frame.lease.release != NULL) {
                frame.lease.release(frame.lease.context, frame.lease.object);
            }
            wn_media_lock(s);
            s->worker_dropped += 1;
            wn_media_unlock(s);
            continue;
        }
        media_worker_push(s, &frame, serial, one_shot || produced_any);
        produced_any = 1;
        if (seeking && frame.pts_us >= target) {
            wn_media_lock(s);
            s->worker_seeking = 0;
            wn_media_unlock(s);
            seeking = 0;
        }
    }
    return 0;
}

DWORD WINAPI wn_media_thread_main(LPVOID arg)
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
    if (wn_media_open_chain_refs(s->thread_providers,
                                 s->thread_provider_count, s->thread_src,
                                 s->thread_loop, s, &info, detail,
                                 sizeof(detail), &status) != 0) {
        wn_media_lock(s);
        s->thread_opened = -1;
        s->thread_error = status;
        snprintf(s->thread_detail, sizeof(s->thread_detail), "%s", detail);
        wn_media_unlock(s);
        media_worker_post(s, WN_MEDIA_EVENT_ERROR, WN_MEDIA_STATE_ERROR, status,
                          0, 0, detail);
        failed = 1;
    } else {
        wn_media_lock(s);
        s->thread_info = info;
        s->thread_opened = 1;
        wn_media_unlock(s);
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
        int audio_io;
        int recover;

        wn_media_lock(s);
        stop = s->thread_stop;
        if (!stop && s->worker_command == 1) {
            int seek_status;
            int64_t target = s->worker_command_target;
            s->worker_command = 0;
            s->worker_pending_valid = 0;
            s->worker_seeking = 1;
            s->worker_seek_target = target;
            s->eof = 0;
            wn_media_clear_queue_nolock(s);
            wn_media_unlock(s);
            if (s->ops->flush != NULL) {
                (void)s->ops->flush(s->context, s->session);
            }
            seek_status = s->ops->seek != NULL
                              ? (int)s->ops->seek(s->context, s->session,
                                                  target, 0)
                              : (int)WN_MEDIA_OK;
            wn_media_audio_flush(s);
            if (seek_status != WN_MEDIA_OK &&
                seek_status != WN_MEDIA_AGAIN &&
                seek_status != WN_MEDIA_CANCELLED) {
                wn_media_lock(s);
                s->thread_error = seek_status;
                snprintf(s->thread_detail, sizeof(s->thread_detail),
                         "media seek failed");
                wn_media_unlock(s);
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
        audio_io = s->audio.enabled && s->audio.present &&
                   !s->audio.failed;
        recover = s->audio.recover_request;
        s->audio.recover_request = 0;
        wn_media_unlock(s);
        if (stop) {
            break;
        }
        if (recover) {
            wn_media_audio_recover(s, (int64_t)(wn_now_ms() * 1000.0));
        }
        if (!needs && !one_shot) {
            media_worker_wait(s, -1);
            continue;
        }
        if (frames >= s->queue_capacity && !pending && !audio_io) {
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
                wn_media_lock(s);
                s->thread_error = (int)WN_MEDIA_CORRUPT;
                snprintf(s->thread_detail, sizeof(s->thread_detail),
                         "media decode failed");
                wn_media_unlock(s);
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
        wn_media_wake(s);
    }

    /* The audio sink was opened on this thread and its COM objects live in
     * the worker's apartment; releasing them from an STA UI thread would be
     * invalid. The session's later close sees a NULL sink. */
    wn_media_audio_close(s);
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

/* --------------------------------------------------- UI-side worker sync */

void wn_media_thread_want(WnMediaSession *s, const WnMediaNode *m,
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
    wn_media_lock(s);
    s->worker_needs_frames = want;
    s->worker_clock_us = clock_us;
    wn_media_unlock(s);
    wn_media_wake(s);
}

/* Drains the worker's 64-slot event ring and applies OPENED/ERROR on the UI
 * thread. Returns 1 when the session was destroyed by a failure. */
int wn_media_thread_sync(wn_core *core, int node, WnMediaNode *m,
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
    wn_media_lock(s);
    opened = s->thread_opened;
    error = s->thread_error;
    dropped = s->worker_dropped;
    s->worker_dropped = 0;
    info = s->thread_info;
    snprintf(detail, sizeof(detail), "%s", s->thread_detail);
    wn_media_unlock(s);
    if (dropped > 0) {
        m->dropped += dropped;
    }
    if (opened < 0) {
        wn_media_session_fail(core, node, m, error, detail);
        return 1;
    }
    if (opened == 1 && !s->thread_opened_applied) {
        int i;
        int64_t start_us = 0;
        int has_start = 0;
        s->thread_opened_applied = 1;
        wn_media_apply_open_info(core, node, m, &info);
        s->hardware_decode = wn_media_diag_hardware();
        if (m->has_pending_start) {
            /* 3.9: an explicit IDLE seek is the start position. The worker
             * never decodes before the seek command, so the first decoded
             * frame comes from the target. */
            has_start = 1;
            start_us = m->pending_start_us;
            if (m->duration_us > 0 && start_us > m->duration_us) {
                start_us = m->duration_us;
            }
            m->pending_start_us = 0;
            m->has_pending_start = 0;
        }
        m->position_us = start_us;
        m->state = WN_MEDIA_STATE_PAUSED;
        s->anchor_position_us = start_us;
        s->anchor_wall_us = now_us;
        s->last_progress_position_us = start_us;
        wn_media_audio_detail(s, &info, detail, sizeof(detail));
        wn_media_event_push(core, node, WN_MEDIA_EVENT_OPENED, m->state,
                            WN_MEDIA_OK, start_us, m->duration_us, detail);
        wn_media_core_dirty(core);
        if (s->seek_after_open) {
            s->seek_after_open = 0;
            s->resume_playing = s->play_after_open ? 1 : 0;
            s->seek_target_us = s->seek_after_open_target;
            wn_media_thread_request_seek(m, s, s->seek_after_open_target,
                                         s->resume_playing);
            m->state = WN_MEDIA_STATE_SEEKING;
            wn_media_session_state_event(core, node, m);
        } else if (has_start && start_us > 0) {
            s->resume_playing = (s->play_after_open ||
                                 wn_media_core_autoplay(core, node))
                                    ? 1
                                    : 0;
            s->seek_target_us = start_us;
            wn_media_thread_request_seek(m, s, start_us, s->resume_playing);
            m->state = WN_MEDIA_STATE_SEEKING;
            wn_media_session_state_event(core, node, m);
        } else if (wn_media_core_autoplay(core, node) ||
                   s->play_after_open) {
            wn_media_session_start_playing(core, node, m, s, now_us);
            wn_media_session_state_event(core, node, m);
        } else if (wn_media_core_preload_auto(core, node)) {
            wn_media_lock(s);
            s->worker_decode_one = 1;
            wn_media_unlock(s);
            wn_media_wake(s);
        }
        /* An OPENED may share the drain; apply later events in order. */
        for (i = 0; i < count; ++i) {
            if (batch[i].type == WN_MEDIA_EVENT_ERROR) {
                wn_media_session_fail(core, node, m, batch[i].error,
                                      batch[i].detail);
                return 1;
            }
        }
        return 0;
    }
    {
        int i;
        for (i = 0; i < count; ++i) {
            if (batch[i].type == WN_MEDIA_EVENT_ERROR) {
                wn_media_session_fail(core, node, m, batch[i].error,
                                      batch[i].detail);
                return 1;
            }
        }
    }
    return 0;
}

/* Requests a seek on the worker: bump the serial, drop every frame the UI
 * still holds and let the media thread flush/seek and re-anchor (§3.6 r7). */
void wn_media_thread_request_seek(WnMediaNode *m, WnMediaSession *s,
                                  int64_t target_us, int keep_state)
{
    wn_media_lock(s);
    s->serial += 1;
    wn_media_clear_queue_nolock(s);
    s->eof = 0;
    s->worker_pending_valid = 0;
    s->worker_seeking = 1;
    s->worker_seek_target = target_us;
    s->worker_command = 1;
    s->worker_command_target = target_us;
    s->worker_command_serial = s->serial;
    s->worker_needs_frames = keep_state ? 1 : 0;
    wn_media_unlock(s);
    wn_media_wake(s);
    (void)m;
}
