/*
 * node_media.c - per-node media state, decoded-frame ring and sink upload.
 *
 * E4 of docs/media-v1.md: the record of one <video> node (source override,
 * intrinsic size, presented texture), the decoded-frame ring with its lease
 * accounting, the inline decode step the deterministic path drives, and the
 * upload of a decoded frame to the renderer's video sink. The session engine
 * (session.c / worker.c) calls these helpers; this unit never includes the
 * core internals, it goes through the accessors in session_internal.h.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media/audio/audio_internal.h"
#include "session_internal.h"

WnMediaNode *wn_media_node(wn_core *core, int node)
{
    if (!wn_core_node_is_video(core, node)) {
        return NULL;
    }
    return wn_media_core_media(core, node);
}

int wn_media_frame_count(WnMediaSession *s)
{
    int count;
    wn_media_lock(s);
    count = s->frame_count;
    wn_media_unlock(s);
    return count;
}

/* ------------------------------------------------ decoded-frame ring */

void wn_media_frame_release(WnMediaFrameSlot *slot)
{
    if (slot->frame.lease.release != NULL) {
        slot->frame.lease.release(slot->frame.lease.context,
                                  slot->frame.lease.object);
    }
    memset(&slot->frame, 0, sizeof(slot->frame));
    slot->serial = 0;
    slot->used = 0;
}

void wn_media_release_texture(wn_core *core, WnMediaNode *m)
{
    if (m->frame_texture != 0 && wn_media_core_sink(core) != NULL &&
        wn_media_core_sink(core)->release_texture != NULL) {
        wn_media_core_sink(core)->release_texture(
            wn_media_core_sink_context(core), m->frame_texture);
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

void wn_media_clear_queue_nolock(WnMediaSession *s)
{
    int i;
    for (i = 0; i < s->frame_count; ++i) {
        wn_media_frame_release(&s->frames[i]);
    }
    s->frame_count = 0;
}

void wn_media_clear_queue(WnMediaSession *s)
{
    if (s == NULL) {
        return;
    }
    wn_media_lock(s);
    wn_media_clear_queue_nolock(s);
    wn_media_unlock(s);
}

void wn_media_apply_open_info(wn_core *core, int node, WnMediaNode *m,
                              const wn_media_info *info)
{
    float iw, ih;
    m->duration_us = info != NULL ? info->duration_us : 0;
    m->stream_flags = info != NULL ? info->flags : 0;
    if (m->session != NULL) {
        wn_media_audio_apply_info(m->session, info);
    }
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
        if (!wn_core_node_size_declared(core, node)) {
            wn_media_core_need_layout(core);
        }
        wn_media_core_dirty(core);
    }
}

/* Caps the ring so one large frame cannot pin the whole byte budget. The first
 * frame of a session fixes the capacity; later frames only lower it. */
void wn_media_note_frame_bytes(WnMediaSession *s, const wn_video_frame *f)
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

int wn_media_pump_decode(wn_core *core, int node, WnMediaNode *m,
                         WnMediaSession *s, int seeking)
{
    int guard = 0;
    int produced = 0;
    if (s->ops == NULL || s->session == NULL) {
        return 0;
    }
    while (!s->eof && guard++ < 64) {
        wn_media_packet packet;
        wn_media_status status;
        int receive_guard = 0;

        if (s->worker_pending_valid) {
            packet = s->worker_packet;
            if (packet.type != WN_STREAM_AUDIO &&
                s->frame_count >= s->queue_capacity) {
                break; /* hold the video packet until the ring drains */
            }
            s->worker_pending_valid = 0;
        } else {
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
                wn_media_session_fail(core, node, m, (int)status,
                                      "media read failed");
                return -1;
            }
        }

        if (packet.type == WN_STREAM_AUDIO) {
            int audio_status = 0;
            int step = wn_media_audio_decode_packet(s, &packet, &audio_status);
            if (step < 0) {
                wn_media_session_fail(core, node, m, audio_status,
                                      "media audio decode failed");
                return -1;
            }
            if (step > 0) {
                break; /* provider asked to retry */
            }
            continue;
        }
        if (packet.type != 0 && packet.type != WN_STREAM_VIDEO) {
            continue;
        }
        if (s->frame_count >= s->queue_capacity) {
            s->worker_packet = packet;
            s->worker_pending_valid = 1;
            break;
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
            wn_media_session_fail(core, node, m, (int)status,
                                  "media decode failed");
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
                wn_media_session_fail(core, node, m, (int)status,
                                      "media receive_video failed");
                return -1;
            }
            wn_media_note_frame_bytes(s, &frame);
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
static void media_drop_late(WnMediaNode *m, WnMediaSession *s, int64_t clock_us,
                            int64_t late_us)
{
    int64_t late_before;
    int keep = 0;
    int i;
    if (late_us <= 0) {
        return;
    }
    late_before = clock_us - late_us;
    for (i = 0; i < s->frame_count; ++i) {
        if (s->frames[i].frame.pts_us < late_before) {
            wn_media_frame_release(&s->frames[i]);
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
    for (index = 0; index < wn_media_core_node_count(core); ++index) {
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

        if (!wn_core_node_is_video(core, index)) {
            continue;
        }
        m = wn_media_core_media(core, index);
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
        wn_media_lock(s);
        if (s->threaded) {
            /* A frame decoded before the last seek can still be in the ring if
             * it landed between the UI serial bump and the worker flush. */
            int keep = 0;
            for (i = 0; i < s->frame_count; ++i) {
                if (s->frames[i].serial != s->serial) {
                    wn_media_frame_release(&s->frames[i]);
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
            wn_media_unlock(s);
            continue;
        }
        clock_us = wn_media_clock_us(core, m, s, now_us);
        if (s->threaded) {
            s->worker_clock_us = clock_us;
        }
        /* Display lead: the refresh period the renderer measured, so a
         * 120/144 Hz panel does not show the frame early. 0 keeps 60 Hz. */
        lead = wn_core_display_period(core);
        if (lead <= 0) {
            lead = WN_MEDIA_DEFAULT_VSYNC_US;
        }
        if (m->frame_interval_us > 0 &&
            lead > 2 * m->frame_interval_us) {
            lead = 2 * m->frame_interval_us;
        }
        target = clock_us + lead;
        {
            /* Audio master: a frame more than 40 ms behind the audible
             * position is dropped instead of shown late (the A/V bound in
             * docs/media-v1.md 5.2). Without audio the historical
             * two-frame window is unchanged, so the E4 tests keep their
             * exact drop accounting. */
            int64_t late_us = 2 * m->frame_interval_us;
            if (wn_media_audio_master(s)) {
                late_us = 40000;
            }
            media_drop_late(m, s, clock_us, late_us);
        }
        if (s->frame_count == 0) {
            wn_media_unlock(s);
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
                wn_media_unlock(s);
                continue; /* ahead of the clock: wait for the next tick */
            }
        }
        /* Frames before the chosen one are superseded, not presented. */
        for (i = 0; i < chosen; ++i) {
            wn_media_frame_release(&s->frames[i]);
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
        if (wn_media_audio_master(s)) {
            /* A/V bound (5.2): the offset is measured when the frame is
             * actually chosen, against the audible clock of that instant.
             * The drop window above keeps a presented frame within 40 ms;
             * sustained separation is counted as one resync. */
            int64_t drift = frame.pts_us - clock_us;
            int64_t magnitude = drift < 0 ? -drift : drift;
            s->audio.last_drift_us = drift;
            if (magnitude > s->audio.max_drift_us) {
                s->audio.max_drift_us = magnitude;
            }
            if (magnitude > 40000) {
                if (s->audio.drift_since_us == 0) {
                    s->audio.drift_since_us = now_us;
                } else if (now_us - s->audio.drift_since_us >= 500000) {
                    s->audio.resyncs += 1;
                    s->audio.drift_since_us = 0;
                }
            } else {
                s->audio.drift_since_us = 0;
            }
        }
        wn_media_unlock(s);

        if (wn_media_core_sink(core) != NULL) {
            double t0 = wn_now_ms();
            wn_media_status status = WN_MEDIA_UNSUPPORTED_CODEC;
            int imported = 0;
            if (frame.format == WN_PIXEL_NATIVE &&
                frame.native_texture != NULL &&
                frame.native_kind == WN_NATIVE_D3D11 &&
                wn_media_core_sink(core)->import_native != NULL) {
                /* E5c: the decoder already owns the surface; the sink converts
                 * it on the GPU and never reads it back. */
                status = wn_media_core_sink(core)->import_native(
                    wn_media_core_sink_context(core), frame.native_texture,
                    frame.native_slice, &frame, &texture);
                imported = status == WN_MEDIA_OK && texture != 0;
            } else if (wn_media_core_sink(core)->upload != NULL) {
                status = wn_media_core_sink(core)->upload(
                    wn_media_core_sink_context(core), &frame, &texture);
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
                wn_media_core_sink(core)->release_texture != NULL) {
                wn_media_core_sink(core)->release_texture(
                    wn_media_core_sink_context(core), m->frame_texture);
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
            /* The seek flushed the sink and left it paused; the node state
             * alone does not re-arm it. Without this a resumed file plays
             * video in silence. */
            wn_media_audio_play(s, s->resume_playing);
            if (s->threaded) {
                wn_media_thread_want(s, m, m->position_us);
            }
            wn_media_session_state_event(core, index, m);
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
            wn_media_event_push(core, index, WN_MEDIA_EVENT_FIRST_FRAME,
                                m->state, WN_MEDIA_OK, m->position_us,
                                m->duration_us, NULL);
        }
        if (m->frame_width > 0 && m->frame_height > 0) {
            float iw = (float)m->frame_width;
            float ih = (float)m->frame_height;
            if (iw != m->intrinsic_w || ih != m->intrinsic_h) {
                m->intrinsic_w = iw;
                m->intrinsic_h = ih;
                wn_media_core_need_layout(core);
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
        wn_media_core_want_frame(core);
    }
    return uploaded;
}

int wn_core_media_active(const wn_core *core)
{
    int index;
    if (core == NULL) {
        return 0;
    }
    for (index = 0; index < wn_media_core_node_count(core); ++index) {
        const WnMediaNode *m;
        if (!wn_core_node_is_video(core, index)) {
            continue;
        }
        m = wn_media_core_media_const(core, index);
        if (m->auto_open) {
            return 1;
        }
        if (m->session != NULL &&
            (m->state == WN_MEDIA_STATE_OPENING ||
             m->state == WN_MEDIA_STATE_PLAYING ||
             m->state == WN_MEDIA_STATE_BUFFERING ||
             m->state == WN_MEDIA_STATE_SEEKING ||
             m->session->decode_one ||
             wn_media_frame_count(m->session) > 0)) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------ controls */

int wn_core_media_set_volume(wn_core *core, int node, float gain)
{
    WnMediaNode *m = wn_media_node(core, node);
    if (m == NULL || !isfinite(gain) || gain < 0.0f || gain > 1.0f) {
        return -1;
    }
    m->volume = gain;
    wn_media_audio_set_gain(core, m, m->session);
    /* The native bar paints the live gain: a paused session would keep the
     * old slider until something else dirtied the frame. */
    wn_media_core_dirty(core);
    return 0;
}

int wn_core_media_set_muted(wn_core *core, int node, int muted)
{
    WnMediaNode *m = wn_media_node(core, node);
    if (m == NULL) {
        return -1;
    }
    m->muted = muted != 0 ? 1u : 0u;
    wn_media_audio_set_gain(core, m, m->session);
    wn_media_core_dirty(core);
    return 0;
}

int wn_core_media_set_loop(wn_core *core, int node, int loop)
{
    WnMediaNode *m = wn_media_node(core, node);
    if (m == NULL) {
        return -1;
    }
    m->loop = loop != 0 ? 1u : 0u;
    return 0;
}

int wn_core_media_set_source(wn_core *core, int node, const char *path)
{
    WnMediaNode *m = wn_media_node(core, node);
    char *copy;
    if (m == NULL || path == NULL || path[0] == '\0' ||
        strstr(path, "://") != NULL) {
        return -1;
    }
    copy = wn_strdup_(path);
    if (copy == NULL) {
        return -2;
    }
    wn_media_session_destroy(core, m);
    wn_media_release_texture(core, m);
    wn_free_(m->source_override);
    wn_media_event_purge(core, node);
    m->source_override = copy;
    m->state = WN_MEDIA_STATE_IDLE;
    m->error = WN_MEDIA_OK;
    m->position_us = 0;
    /* The pending start belongs to the replaced source. */
    m->pending_start_us = 0;
    m->has_pending_start = 0;
    m->duration_us = 0;
    m->stream_flags = 0;
    m->intrinsic_w = 0.0f;
    m->intrinsic_h = 0.0f;
    m->presented = 0;
    m->dropped = 0;
    /* Re-apply preload: the next tick opens when it is metadata or auto. */
    m->auto_open = wn_media_core_preload_metadata(core, node)
                       ? 1u
                       : 0u;
    wn_media_core_dirty(core);
    wn_media_core_need_layout(core);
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
    m = wn_media_core_media_const(core, node);
    now_us = wn_core_media_now_us(core);
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->state = m->state;
    out->error = m->error;
    out->position_us = wn_media_clock_us(core, (WnMediaNode *)m, m->session,
                                         now_us);
    out->duration_us = m->duration_us;
    out->stream_flags = m->stream_flags;
    out->volume = m->volume;
    out->muted = m->muted;
    out->loop = m->loop;
    return 0;
}

int wn_core_media_metrics(const wn_core *core, int node, wn_media_metrics *out)
{
    const WnMediaNode *m;
    const WnMediaSession *s;
    if (core == NULL || out == NULL || !wn_core_node_is_video(core, node)) {
        return -1;
    }
    m = wn_media_core_media_const(core, node);
    s = m->session;
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->presented = m->presented;
    out->dropped = m->dropped;
    if (s == NULL) {
        return 0;
    }
    wn_media_lock((WnMediaSession *)s);
    out->queue_depth = s->frame_count;
    out->queue_capacity = s->queue_capacity;
    out->decoded = s->decoded_frames;
    out->decode_ms_last = s->decode_ms_last;
    out->decode_ms_worst = s->decode_ms_worst;
    wn_media_unlock((WnMediaSession *)s);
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
