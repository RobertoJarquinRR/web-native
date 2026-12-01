/*
 * audio_session.c - per-session audio output state (E5b).
 *
 * Owns the lazy sink open, the resample/remix call, the audible clock, the
 * device-loss event edges and the typed audio state. Provider calls stay on
 * the media thread; this unit never touches the provider. The public ABI does
 * not change: state, format and drift are internal diagnostics plus the two
 * v8 events AUDIO_DEVICE_LOST/RESTORED.
 *
 * Fallback rule (docs/media-v1.md 5.4): a missing backend, a missing device or
 * a failed device open never fails the session. The engine keeps the virtual
 * clock, paints video normally and reports WN_AUDIO_UNAVAILABLE/FAILED.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_internal.h"
#include "media/session/session_internal.h"

#define WN_AUDIO_RING_TARGET_MS 200
#define WN_AUDIO_RETRY_LIMIT 3
#define WN_AUDIO_RETRY_SPACING_US 3000000
#define WN_AUDIO_DRIFT_BOUND_US 40000
#define WN_AUDIO_DRIFT_HOLD_US 500000

static int64_t audio_wall_us(void)
{
    return (int64_t)(wn_now_ms() * 1000.0);
}

static const char *audio_codec_name(uint32_t codec)
{
    switch (codec) {
    case WN_CODEC_AAC:
        return "aac";
    case WN_CODEC_OPUS:
        return "opus";
    case WN_CODEC_VORBIS:
        return "vorbis";
    case WN_CODEC_MP3:
        return "mp3";
    case WN_CODEC_FLAC:
        return "flac";
    default:
        return "unknown";
    }
}

static float effective_gain(const WnMediaSession *s)
{
    return s->audio.gain;
}

static int audio_should_open(const WnMediaSession *s)
{
    return s->audio.enabled && s->audio.present && !s->audio.failed &&
           s->audio.backend != NULL;
}

static void audio_fail(WnMediaSession *s, const char *reason, int64_t now_us)
{
    s->audio.failed = 1;
    s->audio.state = WN_AUDIO_FAILED;
    s->audio.sink_state = WN_AUDIO_SINK_ERROR;
    s->audio.retry_at_us = now_us;
    snprintf(s->audio.detail, sizeof(s->audio.detail), "%s", reason);
    /* The host sees one LOST edge with the typed reason; video continues. */
    if (s->audio.device_changes == 0) {
        s->audio.lost_pending = 1;
        s->audio.device_changes = 1;
    }
}

/* Closes only the platform sink, keeping counters/state for diagnostics. */
static void audio_release_sink(WnMediaSession *s)
{
    if (s->audio.ops != NULL && s->audio.context != NULL) {
        s->audio.ops->close(s->audio.context);
    }
    s->audio.ops = NULL;
    s->audio.context = NULL;
    s->audio.open = 0;
    s->audio.paused = 1;
    s->audio.sink_state = WN_AUDIO_SINK_OK;
    s->audio.converter_valid = 0;
}

static int audio_open_sink(WnMediaSession *s, int32_t src_rate,
                           int32_t src_channels, uint32_t src_format)
{
    const wn_audio_sink_ops *ops = NULL;
    void *context = NULL;
    int32_t rate = 0;
    int32_t channels = 0;
    uint32_t format = WN_SAMPLE_F32;
    uint32_t mask = 0;
    int64_t now_us = audio_wall_us();

    if (!audio_should_open(s)) {
        return 0;
    }
    audio_release_sink(s);
    if (s->audio.backend->create(&ops, &context) != 0 || ops == NULL ||
        context == NULL) {
        audio_fail(s, "audio backend could not create a sink", now_us);
        return 0;
    }
    s->audio.ops = ops;
    s->audio.context = context;
    if (ops->open == NULL ||
        ops->open(context, 48000, 2, WN_SAMPLE_F32, 0) != 0) {
        audio_fail(s, "no audio device (open failed); playing silently",
                   now_us);
        audio_release_sink(s);
        return 0;
    }
    if (ops->format != NULL) {
        ops->format(context, &rate, &channels, &format, &mask);
    }
    if (rate <= 0 || channels <= 0 || channels > 8 ||
        format != WN_SAMPLE_F32) {
        audio_fail(s, "device mix format is not supported", now_us);
        audio_release_sink(s);
        return 0;
    }
    s->audio.dev_rate = rate;
    s->audio.dev_channels = channels;
    s->audio.dev_format = format;
    s->audio.dev_mask = mask;
    s->audio.src_rate = src_rate;
    s->audio.src_channels = src_channels;
    s->audio.src_format = src_format;
    wn_media_audio_converter_init(&s->audio.converter, src_rate, src_channels,
                                  src_format, rate, channels);
    s->audio.converter_valid = 1;
    if (ops->set_gain != NULL) {
        (void)ops->set_gain(context, effective_gain(s));
    }
    if (ops->pause != NULL) {
        (void)ops->pause(context, !s->audio.want);
    }
    s->audio.latency_us = ops->latency_us != NULL ? ops->latency_us(context)
                                                  : 0;
    s->audio.sink_state = ops->state != NULL ? ops->state(context)
                                             : WN_AUDIO_SINK_OK;
    s->audio.open = 1;
    s->audio.paused = !s->audio.want;
    s->audio.state = s->audio.paused ? WN_AUDIO_PAUSED : WN_AUDIO_PLAYING;
    s->audio.retry_count = 0;
    s->audio.retry_at_us = 0;
    s->audio.failed = 0;
    if (s->audio.device_changes > 0) {
        s->audio.restored_pending = 1;
    }
    if (getenv("WN_MEDIA_LOG") != NULL) {
        printf("media audio: open %d Hz %d ch f32 (source %d Hz %d ch) "
               "latency=%lld us sink=%s\n",
               rate, channels, src_rate, src_channels,
               (long long)s->audio.latency_us, ops->name != NULL ? ops->name
                                                                 : "?");
        fflush(stdout);
    }
    return 1;
}

int wn_media_audio_decode_packet(WnMediaSession *s,
                                 const wn_media_packet *packet,
                                 int *out_status)
{
    wn_media_status status;
    int guard;
    if (s == NULL || s->ops == NULL || s->session == NULL || packet == NULL) {
        return 0;
    }
    status = s->ops->decode(s->context, s->session, packet);
    if (status == WN_MEDIA_AGAIN) {
        return 1;
    }
    if (status == WN_MEDIA_CANCELLED) {
        return 0;
    }
    if (status != WN_MEDIA_OK) {
        if (out_status != NULL) {
            *out_status = (int)status;
        }
        return -1;
    }
    for (guard = 0; guard < 8; ++guard) {
        wn_audio_frame frame;
        memset(&frame, 0, sizeof(frame));
        frame.struct_size = (uint32_t)sizeof(frame);
        status = s->ops->receive_audio(s->context, s->session, &frame);
        if (status == WN_MEDIA_AGAIN || status == WN_MEDIA_EOF ||
            status == WN_MEDIA_CANCELLED) {
            break;
        }
        if (status != WN_MEDIA_OK) {
            if (out_status != NULL) {
                *out_status = (int)status;
            }
            return -1;
        }
        (void)wn_media_audio_write(s, &frame);
        if (frame.lease.release != NULL) {
            frame.lease.release(frame.lease.context, frame.lease.object);
        }
    }
    return 0;
}

void wn_media_audio_begin(wn_core *core, WnMediaSession *s, int enabled,
                          int muted)
{
    if (s == NULL) {
        return;
    }
    s->audio.backend = enabled ? wn_media_core_audio_backend(core) : NULL;
    s->audio.enabled = enabled && s->audio.backend != NULL;
    s->audio.muted = muted != 0;
    s->audio.present = 0;
    s->audio.state = WN_AUDIO_UNAVAILABLE;
    s->audio.stream_index = -1;
    s->audio.gain = muted != 0 ? 0.0f : 1.0f;
    s->audio.paused = 1;
    s->audio.want = 0;
    if (!s->audio.enabled) {
        snprintf(s->audio.detail, sizeof(s->audio.detail),
                 enabled ? "no audio sink backend" : "audio output is off");
    }
}

void wn_media_audio_apply_info(WnMediaSession *s, const wn_media_info *info)
{
    if (s == NULL || info == NULL) {
        return;
    }
    if (info->audio.type == WN_STREAM_AUDIO) {
        s->audio.present = 1;
        s->audio.stream_index = info->audio.index;
        if (info->audio.sample_rate > 0) {
            s->audio.src_rate = info->audio.sample_rate;
        }
        if (info->audio.channels > 0) {
            s->audio.src_channels = info->audio.channels;
        }
    } else {
        s->audio.present = 0;
        s->audio.stream_index = -1;
        s->audio.state = WN_AUDIO_UNAVAILABLE;
        snprintf(s->audio.detail, sizeof(s->audio.detail), "no audio stream");
    }
}

void wn_media_audio_detail(const WnMediaSession *s, const wn_media_info *info,
                           char *detail, size_t detail_cap)
{
    size_t used;
    if (detail == NULL || detail_cap == 0) {
        return;
    }
    used = strlen(detail);
    if (used >= detail_cap) {
        return;
    }
    if (info != NULL && info->audio.type == WN_STREAM_AUDIO) {
        snprintf(detail + used, detail_cap - used,
                 "; audio %d Hz, %d ch (%s)", info->audio.sample_rate,
                 info->audio.channels, audio_codec_name(info->audio.codec));
    } else if (s != NULL && s->audio.enabled) {
        snprintf(detail + used, detail_cap - used, "; no audio");
    } else if (s != NULL && s->audio.detail[0] != '\0') {
        snprintf(detail + used, detail_cap - used, "; %s", s->audio.detail);
    }
}

static int audio_ensure_scratch(WnMediaSession *s, int32_t frames)
{
    int32_t need = frames > 0 ? frames : 1;
    int32_t channels = s->audio.dev_channels > 0 ? s->audio.dev_channels : 2;
    size_t bytes;
    float *next;
    if (need <= s->audio.scratch_capacity) {
        return 1;
    }
    if (need < 4096) {
        need = 4096;
    }
    bytes = (size_t)need * (size_t)channels * sizeof(float);
    next = (float *)realloc(s->audio.scratch, bytes);
    if (next == NULL) {
        return 0;
    }
    s->audio.scratch = next;
    s->audio.scratch_capacity = need;
    return 1;
}

int wn_media_audio_write(WnMediaSession *s, const wn_audio_frame *frame)
{
    float *pcm;
    int32_t capacity;
    int32_t produced;
    wn_audio_frame out;
    int written;

    if (s == NULL || frame == NULL || !s->audio.enabled || !s->audio.present) {
        return 0;
    }
    if (s->audio.failed) {
        return 0;
    }
    if (s->audio.recover_request) {
        s->audio.recover_request = 0;
        wn_media_audio_recover(s, audio_wall_us());
    }
    if (!s->audio.open) {
        if (s->audio.retry_at_us > 0 &&
            audio_wall_us() < s->audio.retry_at_us) {
            return 0;
        }
        if (!audio_open_sink(s, frame->sample_rate, frame->channels,
                             frame->sample_format)) {
            return 0;
        }
    }
    if (!s->audio.converter_valid ||
        s->audio.src_rate != frame->sample_rate ||
        s->audio.src_channels != frame->channels ||
        s->audio.src_format != frame->sample_format) {
        /* flush() invalidates the resampler so a seek never interpolates
         * across the discontinuity. The format is still known, so rebuild it
         * from this first post-flush frame instead of dropping the stream;
         * leaving it invalid silenced every frame after the first seek. */
        s->audio.src_rate = frame->sample_rate;
        s->audio.src_channels = frame->channels;
        s->audio.src_format = frame->sample_format;
        wn_media_audio_converter_init(&s->audio.converter, frame->sample_rate,
                                      frame->channels, frame->sample_format,
                                      s->audio.dev_rate,
                                      s->audio.dev_channels);
        s->audio.converter_valid = 1;
    }
    if (frame->frame_count <= 0 || frame->data == NULL) {
        return 0;
    }
    /* While a seek settles the provider may still deliver the tail of the old
     * position: Media Foundation's forward shortcut keeps reading instead of
     * repositioning. Writing those frames re-anchors the audible clock behind
     * the target and blocks the decode on the 200 ms ring, so the catch-up
     * runs at 1x real time (a 30 s jump takes 30 s). The video ring already
     * drops frames below the target; audio must match. */
    if (s->seek_pending && s->seek_target_us > 0 &&
        frame->pts_us < s->seek_target_us) {
        return 0;
    }
    capacity = wn_media_audio_converter_capacity(&s->audio.converter,
                                                 frame->frame_count);
    if (!audio_ensure_scratch(s, capacity)) {
        return 0;
    }
    pcm = s->audio.scratch;
    produced = wn_media_audio_convert(&s->audio.converter, frame->data,
                                      frame->frame_count, pcm, capacity);
    if (produced <= 0 || s->audio.ops == NULL || s->audio.context == NULL) {
        return 0;
    }
    memset(&out, 0, sizeof(out));
    out.struct_size = (uint32_t)sizeof(out);
    out.sample_format = WN_SAMPLE_F32;
    out.sample_rate = s->audio.dev_rate;
    out.channels = s->audio.dev_channels;
    out.channel_mask = s->audio.dev_mask;
    out.frame_count = produced;
    out.data = pcm;
    out.pts_us = frame->pts_us;
    written = s->audio.ops->write != NULL
                  ? s->audio.ops->write(s->audio.context, &out)
                  : -1;
    if (written != 0) {
        s->audio.sink_state = WN_AUDIO_SINK_DEVICE_LOST;
        s->audio.open = 0;
        s->audio.state = WN_AUDIO_DEVICE_LOST;
        s->audio.lost_pending = 1;
        s->audio.recover_request = 1;
        snprintf(s->audio.detail, sizeof(s->audio.detail),
                 "audio write failed; device lost");
        return 0;
    }
    s->audio.written_frames += produced;
    if (s->audio.state == WN_AUDIO_READY) {
        s->audio.state = s->audio.want ? WN_AUDIO_PLAYING : WN_AUDIO_PAUSED;
    }
    return produced;
}

void wn_media_audio_recover(WnMediaSession *s, int64_t now_us)
{
    int attempt;
    if (s == NULL || !s->audio.enabled || s->audio.failed) {
        return;
    }
    audio_release_sink(s);
    s->audio.state = WN_AUDIO_DEVICE_LOST;
    for (attempt = 0; attempt < WN_AUDIO_RETRY_LIMIT; ++attempt) {
        s->audio.retry_count += 1;
        if (audio_open_sink(s, s->audio.src_rate, s->audio.src_channels,
                            s->audio.src_format)) {
            return;
        }
    }
    s->audio.retry_at_us = now_us + WN_AUDIO_RETRY_SPACING_US;
    s->audio.detail[0] = '\0';
    snprintf(s->audio.detail, sizeof(s->audio.detail),
             "audio device unavailable; playing silently");
}

void wn_media_audio_play(WnMediaSession *s, int playing)
{
    if (s == NULL) {
        return;
    }
    s->audio.want = playing != 0;
    if (!s->audio.open || s->audio.ops == NULL) {
        return;
    }
    if (s->audio.ops->pause != NULL) {
        (void)s->audio.ops->pause(s->audio.context, playing ? 0 : 1);
    }
    s->audio.paused = !playing;
    s->audio.state = playing ? WN_AUDIO_PLAYING : WN_AUDIO_PAUSED;
}

void wn_media_audio_flush(WnMediaSession *s)
{
    if (s == NULL) {
        return;
    }
    if (s->audio.open && s->audio.ops != NULL && s->audio.context != NULL &&
        s->audio.ops->flush != NULL) {
        (void)s->audio.ops->flush(s->audio.context);
    }
    s->audio.clock_us = -1;
    s->audio.converter_valid = 0;
    s->audio.drift_since_us = 0;
    if (s->audio.open) {
        s->audio.state = s->audio.want ? WN_AUDIO_PLAYING : WN_AUDIO_PAUSED;
    }
}

void wn_media_audio_close(WnMediaSession *s)
{
    if (s == NULL) {
        return;
    }
    audio_release_sink(s);
    free(s->audio.scratch);
    s->audio.scratch = NULL;
    s->audio.scratch_capacity = 0;
    s->audio.retry_count = 0;
    s->audio.retry_at_us = 0;
    s->audio.recover_request = 0;
    if (s->audio.state != WN_AUDIO_FAILED) {
        s->audio.state = WN_AUDIO_UNAVAILABLE;
    }
}

int wn_media_audio_master(const WnMediaSession *s)
{
    if (s == NULL || !s->audio.open || s->audio.ops == NULL ||
        s->audio.paused || s->audio.failed) {
        return 0;
    }
    if (s->audio.state != WN_AUDIO_PLAYING) {
        return 0;
    }
    return s->audio.sink_state == WN_AUDIO_SINK_OK;
}

int64_t wn_media_audio_clock(const WnMediaSession *s)
{
    if (s == NULL || !s->audio.open || s->audio.ops == NULL ||
        s->audio.ops->clock_us == NULL) {
        return -1;
    }
    return s->audio.ops->clock_us(s->audio.context);
}

void wn_media_audio_set_gain(wn_core *core, WnMediaNode *m, WnMediaSession *s)
{
    float gain;
    (void)core;
    if (s == NULL || m == NULL) {
        return;
    }
    gain = m->muted ? 0.0f : m->volume;
    s->audio.gain = gain;
    s->audio.muted = m->muted ? 1 : 0;
    if (s->audio.open && s->audio.ops != NULL &&
        s->audio.ops->set_gain != NULL) {
        (void)s->audio.ops->set_gain(s->audio.context, gain);
    }
    if (!s->audio.failed && !s->audio.open && s->audio.enabled &&
        s->audio.present) {
        /* Unmute/reopen path: let the worker retry now instead of waiting. */
        s->audio.retry_at_us = 0;
        s->audio.recover_request = s->threaded ? 1 : 0;
    }
}

void wn_media_audio_tick(wn_core *core, int node, WnMediaNode *m,
                         WnMediaSession *s, int64_t now_us)
{
    int state;
    int master;
    if (s == NULL || !s->audio.enabled || !s->audio.present) {
        return;
    }
    if (s->audio.open && s->audio.ops != NULL && s->audio.ops->state != NULL) {
        state = s->audio.ops->state(s->audio.context);
        s->audio.sink_state = state;
        if (state == WN_AUDIO_SINK_DEVICE_LOST ||
            state == WN_AUDIO_SINK_ERROR) {
            if (!s->audio.lost_pending) {
                s->audio.lost_pending = 1;
                s->audio.device_changes += 1;
                s->audio.state = WN_AUDIO_DEVICE_LOST;
                snprintf(s->audio.detail, sizeof(s->audio.detail),
                         "audio device lost; reopening");
            }
            if (s->threaded) {
                s->audio.recover_request = 1;
            } else {
                wn_media_audio_recover(s, now_us);
            }
        }
    }
    if (m->state == WN_MEDIA_STATE_PLAYING && !s->audio.open &&
        !s->audio.failed && s->audio.backend != NULL &&
        s->audio.retry_at_us > 0 && now_us >= s->audio.retry_at_us) {
        s->audio.retry_at_us = 0;
        s->audio.recover_request = s->threaded ? 1 : 0;
    }
    if (s->audio.open && s->audio.ops != NULL) {
        if (s->audio.ops->clock_us != NULL) {
            s->audio.clock_us = s->audio.ops->clock_us(s->audio.context);
        }
        if (s->audio.ops->latency_us != NULL) {
            s->audio.latency_us = s->audio.ops->latency_us(s->audio.context);
        }
    }
    master = wn_media_audio_master(s);
    if (s->audio.was_master && !master) {
        /* Keep the virtual clock continuous from the last audible position. */
        s->anchor_position_us = m->position_us;
        s->anchor_wall_us = now_us;
    }
    s->audio.was_master = master;
    if (s->audio.lost_pending) {
        s->audio.lost_pending = 0;
        wn_media_event_push(core, node, WN_MEDIA_EVENT_AUDIO_DEVICE_LOST,
                            m->state, WN_MEDIA_OK, m->position_us,
                            m->duration_us,
                            s->audio.detail[0] != '\0'
                                ? s->audio.detail
                                : "audio device lost");
    }
    if (s->audio.restored_pending) {
        char detail[WN_MEDIA_EVENT_DETAIL];
        s->audio.restored_pending = 0;
        snprintf(detail, sizeof(detail),
                 "audio restored: %d Hz, %d ch, latency %lld us",
                 s->audio.dev_rate, s->audio.dev_channels,
                 (long long)s->audio.latency_us);
        wn_media_event_push(core, node, WN_MEDIA_EVENT_AUDIO_DEVICE_RESTORED,
                            m->state, WN_MEDIA_OK, m->position_us,
                            m->duration_us, detail);
    }
}

int wn_core_media_audio_info(const wn_core *core, int node,
                             wn_media_audio_info *out)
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
    out->state = WN_AUDIO_UNAVAILABLE;
    out->clock_us = -1;
    out->device_format = WN_SAMPLE_F32;
    if (s == NULL) {
        return 0;
    }
    out->present = s->audio.present;
    out->state = s->audio.state;
    out->source_rate = s->audio.src_rate;
    out->source_channels = s->audio.src_channels;
    out->source_format = s->audio.src_format;
    out->device_rate = s->audio.dev_rate;
    out->device_channels = s->audio.dev_channels;
    out->device_format = s->audio.dev_format != 0 ? s->audio.dev_format
                                                  : WN_SAMPLE_F32;
    out->latency_us = s->audio.latency_us;
    out->clock_us = s->audio.clock_us;
    out->underruns = s->audio.underruns;
    out->resyncs = s->audio.resyncs;
    out->device_changes = s->audio.device_changes;
    out->max_drift_us = s->audio.max_drift_us;
    out->opened = s->audio.open;
    out->muted = s->audio.muted;
    return 0;
}

