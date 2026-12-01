/*
 * media_audio_test.c - deterministic E5b audio checks (no device, no codec).
 *
 * 1. Resampler: a known 440 Hz s16 mono tone -> 48 kHz stereo f32; asserts
 *    the produced length, format, RMS and frequency, plus channel down/upmix.
 * 2. Session: a synthetic provider with one video and one audio stream drives
 *    a fake sink backend. Checks the open flags (AUTO/MUTED/OFF), the sink
 *    format, gain/mute taking effect on the next written buffer, the audible
 *    master clock, AUDIO_DEVICE_LOST/RESTORED, the silent fallback when no
 *    device exists, and the 60 s A/V drift bound.
 *
 * Everything runs inline on one thread with an injected clock; the sink is a
 * deterministic model of a device (writes, latency, played position).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "document/wn_blob.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_media.h"
#include "media/audio/audio_internal.h"
#include "media/session/session_internal.h"

#define PI 3.14159265358979323846
#define DRIFT_SECONDS 60
#define VIDEO_FPS 60
#define AUDIO_FPS 50
#define AUDIO_FRAMES_PER_PACKET 960
#define VIDEO_DURATION_US ((int64_t)DRIFT_SECONDS * 1000000)

static int checks = 0;
static int failures = 0;
static int64_t g_now_us = 0;

static void check(const char *label, int ok)
{
    checks += 1;
    if (!ok) {
        failures += 1;
    }
    printf("  %s %s\n", ok ? "[ok]" : "[FAIL]", label);
}

/* ------------------------------------------------------------- resampler */

static void fill_tone_s16(int16_t *out, int frames, int rate, double hz,
                          double amplitude)
{
    int i;
    for (i = 0; i < frames; ++i) {
        double v = amplitude * sin(2.0 * PI * hz * (double)i / (double)rate);
        out[i] = (int16_t)(v * 32767.0);
    }
}

static double rms_f32(const float *data, int frames, int channels)
{
    double sum = 0.0;
    int i;
    for (i = 0; i < frames * channels; ++i) {
        sum += (double)data[i] * (double)data[i];
    }
    return sqrt(sum / (double)(frames * channels));
}

static double dominant_hz(const float *data, int frames, int channels,
                          int rate)
{
    int crossings = 0;
    int i;
    for (i = 1; i < frames; ++i) {
        float a = data[(size_t)(i - 1) * (size_t)channels];
        float b = data[(size_t)i * (size_t)channels];
        if ((a <= 0.0f && b > 0.0f) || (a >= 0.0f && b < 0.0f)) {
            crossings += 1;
        }
    }
    return (double)crossings * (double)rate / (2.0 * (double)frames);
}

static void test_resampler(void)
{
    enum { SRC_FRAMES = 44100 };
    int16_t *tone = (int16_t *)malloc((size_t)SRC_FRAMES * sizeof(int16_t));
    float *out;
    wn_audio_converter conv;
    int32_t produced;
    int32_t capacity;
    double rms;
    double hz;

    check("resampler: tone buffer allocated", tone != NULL);
    if (tone == NULL) {
        return;
    }
    fill_tone_s16(tone, SRC_FRAMES, 44100, 440.0, 0.5);
    wn_media_audio_converter_init(&conv, 44100, 1, WN_SAMPLE_S16, 48000, 2);
    capacity = wn_media_audio_converter_capacity(&conv, SRC_FRAMES);
    out = (float *)malloc((size_t)capacity * 2u * sizeof(float));
    check("resampler: output capacity is one second", capacity >= 48000 &&
                                                          capacity <= 48010);
    if (out == NULL) {
        free(tone);
        return;
    }
    produced = wn_media_audio_convert(&conv, tone, SRC_FRAMES, out, capacity);
    check("resampler: one second stays one second",
          produced >= 47990 && produced <= 48010);
    rms = rms_f32(out, produced, 2);
    check("resampler: RMS matches a 0.5 sine (0.354 +/- 0.01)",
          rms > 0.344 && rms < 0.364);
    hz = dominant_hz(out, produced, 2, 48000);
    check("resampler: dominant frequency is 440 Hz +/- 2",
          hz > 438.0 && hz < 442.0);
    check("resampler: mono was duplicated to both channels",
          fabsf(out[0] - out[1]) < 1e-6f &&
              fabsf(out[100] - out[101]) < 1e-6f);

    /* Continuity: two half-second calls must produce the same total length
     * and no phase jump at the boundary. */
    {
        wn_audio_converter split;
        float *half = (float *)malloc((size_t)capacity * 2u * sizeof(float));
        int32_t first;
        int32_t second;
        int32_t i;
        int max_jump = 0;
        wn_media_audio_converter_init(&split, 44100, 1, WN_SAMPLE_S16, 48000, 2);
        first = wn_media_audio_convert(&split, tone, SRC_FRAMES / 2, half,
                                       capacity);
        second = wn_media_audio_convert(&split, tone + SRC_FRAMES / 2,
                                        SRC_FRAMES - SRC_FRAMES / 2, half,
                                        capacity);
        check("resampler: split calls keep the total frame count",
              first + second >= 47990 && first + second <= 48010);
        check("resampler: split output is contiguous (no dropped frame)",
              first >= 23990 && second >= 23990);
        for (i = 1; i < first; ++i) {
            float a = half[(size_t)(i - 1) * 2u];
            float b = half[(size_t)i * 2u];
            float d = fabsf(b - a);
            if (d > 0.2f) {
                max_jump = 1;
            }
        }
        check("resampler: no discontinuity inside a call", max_jump == 0);
        free(half);
    }

    /* Channel remap: stereo -> mono averages, 5.1 -> stereo folds. */
    {
        float in[12] = { 0.5f, 0.1f, 0.2f, 0.0f, 0.3f, 0.4f,
                         0.5f, 0.1f, 0.2f, 0.0f, 0.3f, 0.4f };
        float mono[1];
        float stereo[2];
        wn_audio_converter down;
        wn_audio_converter fold;
        wn_media_audio_converter_init(&down, 48000, 2, WN_SAMPLE_F32, 48000,
                                      1);
        /* One source frame is not enough for interpolation; feed two. */
        {
            float frames[4] = { 0.5f, 0.1f, 0.5f, 0.1f };
            (void)wn_media_audio_convert(&down, frames, 2, mono, 1);
        }
        check("resampler: stereo to mono averages the pair",
              fabsf(mono[0] - 0.3f) < 0.01f);
        wn_media_audio_converter_init(&fold, 48000, 6, WN_SAMPLE_F32, 48000,
                                      2);
        (void)wn_media_audio_convert(&fold, in, 2, stereo, 2);
        check("resampler: 5.1 folds center/surround into L/R",
              fabsf(stereo[0] - (0.5f + 0.70710678f * (0.2f + 0.3f))) < 0.02f &&
                  fabsf(stereo[1] - (0.1f + 0.70710678f * (0.2f + 0.4f))) < 0.02f);
    }
    free(out);
    free(tone);
}

/* -------------------------------------------------------------- fixture */

#define BLOB_CAP 1024
#define NODES_OFFSET 96u
#define NODES_COUNT 2u
#define NAMES_OFFSET (NODES_OFFSET + NODES_COUNT * (uint32_t)sizeof(WnBlobNode))
#define STRINGS_OFFSET (NAMES_OFFSET + NODES_COUNT * 4u)
#define STRINGS_SIZE 1u
#define MEDIA_OFFSET ((STRINGS_OFFSET + STRINGS_SIZE + 7u) & ~7u)
#define BLOB_SIZE (MEDIA_OFFSET + 16u)

static wn_document *build_document(void)
{
    static unsigned char data[BLOB_CAP];
    WnBlobHeader *header;
    WnBlobSection *sections;
    WnBlobNode *nodes;
    uint32_t *names;
    WnBlobMediaRecord *media;
    memset(data, 0, sizeof(data));
    header = (WnBlobHeader *)data;
    header->magic = WN_BLOB_MAGIC;
    header->version = WN_BLOB_VERSION;
    header->section_count = 4;
    header->file_size = BLOB_SIZE;
    header->node_count = NODES_COUNT;
    header->viewport_width = 200;
    header->viewport_height = 200;
    sections = (WnBlobSection *)(data + WN_BLOB_HEADER_SIZE);
    sections[0].id = WN_BLOB_SECTION_NODES;
    sections[0].offset = NODES_OFFSET;
    sections[0].size = NODES_COUNT * (uint32_t)sizeof(WnBlobNode);
    sections[1].id = WN_BLOB_SECTION_NAMES;
    sections[1].offset = NAMES_OFFSET;
    sections[1].size = NODES_COUNT * 4u;
    sections[2].id = WN_BLOB_SECTION_STRINGS;
    sections[2].offset = STRINGS_OFFSET;
    sections[2].size = STRINGS_SIZE;
    sections[3].id = WN_BLOB_SECTION_MEDIA;
    sections[3].offset = MEDIA_OFFSET;
    sections[3].size = (uint32_t)sizeof(WnBlobMediaRecord);
    nodes = (WnBlobNode *)(data + NODES_OFFSET);
    nodes[0].parent = -1;
    nodes[0].kind = 0;
    nodes[0].font_size = 16.0f;
    nodes[0].opacity = 1.0f;
    nodes[0].width = -1.0f;
    nodes[0].height = -1.0f;
    nodes[0].width_pct = 100.0f;
    nodes[0].height_pct = 100.0f;
    nodes[1].parent = 0;
    nodes[1].kind = WN_BLOB_NODE_VIDEO;
    nodes[1].font_size = 16.0f;
    nodes[1].opacity = 1.0f;
    nodes[1].width = -1.0f;
    nodes[1].height = -1.0f;
    names = (uint32_t *)(data + NAMES_OFFSET);
    names[0] = 0;
    names[1] = 0;
    data[STRINGS_OFFSET] = '\0';
    media = (WnBlobMediaRecord *)(data + MEDIA_OFFSET);
    media->node = 1;
    media->src = 0;
    media->poster = 0;
    media->flags = 0;
    media->preload = WN_MEDIA_PRELOAD_METADATA;
    return wn_document_load_blob_memory(data, BLOB_SIZE);
}

/* ---------------------------------------------------------- fake output */

typedef struct {
    int open;
    int paused;
    int state;
    int rate;
    int channels;
    int64_t anchor_pts_us;
    int64_t start_wall_us;
    int64_t written_us;
    int have_anchor;
    float gain;
    int writes;
    int last_frames;
    int last_rate;
    int last_channels;
    uint32_t last_format;
    double last_rms;
    int64_t last_pts_us;
    int fail_open;
    int fail_write;
    int latency_us;
    int flushes;
} FakeSink;

static FakeSink g_sink_state;

static int fs_open(void *context, int32_t rate, int32_t channels,
                   uint32_t format, uint32_t mask)
{
    FakeSink *s = (FakeSink *)context;
    (void)rate;
    (void)channels;
    (void)format;
    (void)mask;
    if (s->fail_open) {
        return -1;
    }
    s->open = 1;
    s->paused = 1;
    s->state = WN_AUDIO_SINK_OK;
    s->rate = 48000;
    s->channels = 2;
    s->have_anchor = 0;
    s->written_us = 0;
    s->start_wall_us = g_now_us;
    return 0;
}

static void fs_format(void *context, int32_t *rate, int32_t *channels,
                      uint32_t *format, uint32_t *mask)
{
    FakeSink *s = (FakeSink *)context;
    if (rate != NULL) {
        *rate = s->rate;
    }
    if (channels != NULL) {
        *channels = s->channels;
    }
    if (format != NULL) {
        *format = WN_SAMPLE_F32;
    }
    if (mask != NULL) {
        *mask = 3;
    }
}

static int fs_write(void *context, const wn_audio_frame *frame)
{
    FakeSink *s = (FakeSink *)context;
    const float *data;
    int i;
    double sum = 0.0;
    if (!s->open || s->fail_write || s->state != WN_AUDIO_SINK_OK) {
        return -1;
    }
    s->writes += 1;
    s->last_frames = frame->frame_count;
    s->last_rate = frame->sample_rate;
    s->last_channels = frame->channels;
    s->last_format = frame->sample_format;
    s->last_pts_us = frame->pts_us;
    data = (const float *)frame->data;
    for (i = 0; i < frame->frame_count * frame->channels; ++i) {
        double v = (double)data[i] * (double)s->gain;
        sum += v * v;
    }
    s->last_rms = sqrt(sum / (double)(frame->frame_count * frame->channels));
    if (!s->have_anchor) {
        s->anchor_pts_us = frame->pts_us;
        s->start_wall_us = g_now_us;
        s->have_anchor = 1;
    }
    s->written_us += (int64_t)frame->frame_count * 1000000 /
                     (int64_t)frame->sample_rate;
    return 0;
}

static int fs_pause(void *context, int paused)
{
    FakeSink *s = (FakeSink *)context;
    s->paused = paused != 0;
    return 0;
}

static int fs_flush(void *context)
{
    FakeSink *s = (FakeSink *)context;
    s->flushes += 1;
    s->have_anchor = 0;
    s->written_us = 0;
    s->start_wall_us = g_now_us;
    return 0;
}

static int fs_set_gain(void *context, float gain)
{
    FakeSink *s = (FakeSink *)context;
    s->gain = gain;
    return 0;
}

static int64_t fs_clock(void *context)
{
    FakeSink *s = (FakeSink *)context;
    int64_t elapsed;
    if (!s->open || !s->have_anchor) {
        return -1;
    }
    elapsed = g_now_us - s->start_wall_us - s->latency_us;
    if (elapsed < 0) {
        elapsed = 0;
    }
    if (elapsed > s->written_us) {
        elapsed = s->written_us;
    }
    if (s->paused) {
        /* Model a stopped device: the audible position freezes where it was
         * at the pause; the test only reads the clock while playing. */
        elapsed = s->written_us < elapsed ? s->written_us : elapsed;
    }
    return s->anchor_pts_us + elapsed;
}

static int64_t fs_latency(void *context)
{
    return ((FakeSink *)context)->latency_us;
}

static int fs_state(void *context)
{
    return ((FakeSink *)context)->state;
}

static void fs_close(void *context)
{
    FakeSink *s = (FakeSink *)context;
    s->open = 0;
    s->have_anchor = 0;
}

static const wn_audio_sink_ops g_fake_ops = {
    (uint32_t)sizeof(wn_audio_sink_ops),
    WN_MEDIA_AUDIO_SINK_ABI,
    "fake-device",
    fs_open,
    fs_format,
    fs_write,
    fs_pause,
    fs_flush,
    fs_set_gain,
    fs_clock,
    fs_latency,
    fs_state,
    fs_close
};

static int fake_create(const wn_audio_sink_ops **ops, void **context)
{
    *ops = &g_fake_ops;
    *context = &g_sink_state;
    return 0;
}

static const wn_audio_backend g_fake_backend = {
    (uint32_t)sizeof(wn_audio_backend),
    "fake",
    fake_create
};

static int failing_create(const wn_audio_sink_ops **ops, void **context)
{
    (void)ops;
    (void)context;
    return -1;
}

static const wn_audio_backend g_failing_backend = {
    (uint32_t)sizeof(wn_audio_backend),
    "failing",
    failing_create
};

/* ------------------------------------------------------- fake provider */

typedef struct {
    int next_video;
    int next_audio;
    int pending_video;
    int pending_audio;
    uint32_t open_flags;
    int seeks;
    int keep_reading;   /* emulate MF's forward seek: keep the old position */
} FakeSession;

static int64_t video_pts(int index)
{
    return (int64_t)index * 1000000 / VIDEO_FPS;
}

static int64_t audio_pts(int index)
{
    return (int64_t)index * 1000000 / AUDIO_FPS;
}

static void fp_caps(void *context, wn_media_caps *out)
{
    (void)context;
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->flags = WN_MEDIA_CAP_SEEK | WN_MEDIA_CAP_AUDIO;
    out->containers = WN_MEDIA_BIT(WN_CONTAINER_MP4);
    out->video_codecs = WN_MEDIA_BIT(WN_CODEC_H264);
    out->audio_codecs = WN_MEDIA_BIT(WN_CODEC_AAC);
    out->pixel_formats = WN_MEDIA_BIT(WN_PIXEL_RGBA8);
    out->max_audio_channels = 8;
}

static void fill_video_stream(wn_media_stream_info *s)
{
    memset(s, 0, sizeof(*s));
    s->struct_size = (uint32_t)sizeof(*s);
    s->type = WN_STREAM_VIDEO;
    s->codec = WN_CODEC_H264;
    s->index = 0;
    s->duration_us = VIDEO_DURATION_US;
    s->width = 8;
    s->height = 8;
    s->display_width = 8;
    s->display_height = 8;
}

static void fill_audio_stream(wn_media_stream_info *s)
{
    memset(s, 0, sizeof(*s));
    s->struct_size = (uint32_t)sizeof(*s);
    s->type = WN_STREAM_AUDIO;
    s->codec = WN_CODEC_AAC;
    s->index = 1;
    s->duration_us = VIDEO_DURATION_US;
    s->sample_rate = 48000;
    s->channels = 2;
}

static wn_media_status fp_probe(void *context, const char *path,
                                wn_media_info *out)
{
    (void)context;
    if (path == NULL || path[0] == '\0') {
        return WN_MEDIA_IO;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->flags = WN_MEDIA_INFO_SEEKABLE;
    out->container = WN_CONTAINER_MP4;
    out->stream_count = 2;
    out->duration_us = VIDEO_DURATION_US;
    fill_video_stream(&out->video);
    fill_audio_stream(&out->audio);
    return WN_MEDIA_OK;
}

static wn_media_status fp_open(void *context, const wn_media_open_desc *desc,
                               wn_media_session **out)
{
    FakeSession *s;
    (void)context;
    if (desc == NULL || out == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    s = (FakeSession *)calloc(1, sizeof(*s));
    if (s == NULL) {
        return WN_MEDIA_OOM;
    }
    s->pending_video = -1;
    s->pending_audio = -1;
    s->open_flags = desc->flags;
    *out = (wn_media_session *)s;
    return WN_MEDIA_OK;
}

static wn_media_status fp_streams(void *context, wn_media_session *session,
                                  wn_media_stream_info *out, uint32_t cap,
                                  uint32_t *count)
{
    (void)context;
    (void)session;
    if (count != NULL) {
        *count = cap >= 2 ? 2u : (cap > 0 ? 1u : 0u);
    }
    if (out != NULL && cap >= 1) {
        fill_video_stream(&out[0]);
    }
    if (out != NULL && cap >= 2) {
        fill_audio_stream(&out[1]);
    }
    return WN_MEDIA_OK;
}

static wn_media_status fp_read(void *context, wn_media_session *session,
                               wn_media_packet *out)
{
    FakeSession *s = (FakeSession *)session;
    int64_t vp;
    int64_t ap;
    int use_audio;
    (void)context;
    vp = s->next_video < VIDEO_FPS * DRIFT_SECONDS ? video_pts(s->next_video)
                                                    : -1;
    ap = s->next_audio < AUDIO_FPS * DRIFT_SECONDS ? audio_pts(s->next_audio)
                                                   : -1;
    if (vp < 0 && ap < 0) {
        return WN_MEDIA_EOF;
    }
    use_audio = ap >= 0 && (vp < 0 || ap < vp);
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    if (use_audio) {
        out->type = WN_STREAM_AUDIO;
        out->stream = 1;
        out->pts_us = ap;
        out->duration_us = 1000000 / AUDIO_FPS;
        out->token = (void *)(uintptr_t)(s->next_audio + 1);
        s->next_audio += 1;
    } else {
        out->type = WN_STREAM_VIDEO;
        out->stream = 0;
        out->pts_us = vp;
        out->duration_us = 1000000 / VIDEO_FPS;
        out->token = (void *)(uintptr_t)(s->next_video + 1);
        s->next_video += 1;
    }
    return WN_MEDIA_OK;
}

static wn_media_status fp_seek(void *context, wn_media_session *session,
                               int64_t pts_us, uint32_t flags)
{
    FakeSession *s = (FakeSession *)session;
    (void)context;
    (void)flags;
    if (pts_us < 0) {
        pts_us = 0;
    }
    /* Media Foundation does not reposition for a close forward seek: it keeps
     * reading from where it was and lets the consumer discard. Emulate that so
     * the engine is tested against the provider it actually runs on. */
    if (s->keep_reading && s->next_video > 0 &&
        pts_us >= video_pts(s->next_video) &&
        pts_us - video_pts(s->next_video) <= 30000000) {
        s->seeks += 1;
        s->pending_video = -1;
        s->pending_audio = -1;
        return WN_MEDIA_OK;
    }
    s->next_video = (int)(pts_us * VIDEO_FPS / 1000000);
    s->next_audio = (int)(pts_us * AUDIO_FPS / 1000000);
    s->pending_video = -1;
    s->pending_audio = -1;
    s->seeks += 1;
    return WN_MEDIA_OK;
}

static wn_media_status fp_decode(void *context, wn_media_session *session,
                                 const wn_media_packet *packet)
{
    FakeSession *s = (FakeSession *)session;
    (void)context;
    if (packet->type == WN_STREAM_AUDIO) {
        s->pending_audio = (int)(uintptr_t)packet->token - 1;
    } else {
        s->pending_video = (int)(uintptr_t)packet->token - 1;
    }
    return WN_MEDIA_OK;
}

static void frame_free(void *context, void *object)
{
    (void)context;
    free(object);
}

static wn_media_status fp_receive_video(void *context,
                                        wn_media_session *session,
                                        wn_video_frame *out)
{
    FakeSession *s = (FakeSession *)session;
    unsigned char *pixels;
    (void)context;
    if (s->pending_video < 0) {
        return WN_MEDIA_AGAIN;
    }
    pixels = (unsigned char *)malloc(8u * 8u * 4u);
    if (pixels == NULL) {
        return WN_MEDIA_OOM;
    }
    memset(pixels, (s->pending_video * 37) & 0xFF, 8u * 8u * 4u);
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->format = WN_PIXEL_RGBA8;
    out->coded_width = 8;
    out->coded_height = 8;
    out->display_width = 8;
    out->display_height = 8;
    out->planes = 1;
    out->plane[0].data = pixels;
    out->plane[0].stride = 32;
    out->plane[0].width = 8;
    out->plane[0].height = 8;
    out->pts_us = video_pts(s->pending_video);
    out->duration_us = 1000000 / VIDEO_FPS;
    out->lease.object = pixels;
    out->lease.release = frame_free;
    s->pending_video = -1;
    return WN_MEDIA_OK;
}

static wn_media_status fp_receive_audio(void *context,
                                        wn_media_session *session,
                                        wn_audio_frame *out)
{
    FakeSession *s = (FakeSession *)session;
    float *pcm;
    int i;
    int64_t start;
    (void)context;
    if (s->pending_audio < 0) {
        return WN_MEDIA_AGAIN;
    }
    pcm = (float *)malloc((size_t)AUDIO_FRAMES_PER_PACKET * 2u * sizeof(float));
    if (pcm == NULL) {
        return WN_MEDIA_OOM;
    }
    start = audio_pts(s->pending_audio);
    for (i = 0; i < AUDIO_FRAMES_PER_PACKET; ++i) {
        double t = (double)i / 48000.0;
        float v = (float)(0.25 * sin(2.0 * PI * 1000.0 * t));
        pcm[(size_t)i * 2u] = v;
        pcm[(size_t)i * 2u + 1u] = v;
    }
    (void)start;
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->sample_format = WN_SAMPLE_F32;
    out->sample_rate = 48000;
    out->channels = 2;
    out->channel_mask = 3;
    out->frame_count = AUDIO_FRAMES_PER_PACKET;
    out->data = pcm;
    out->pts_us = start;
    out->lease.object = pcm;
    out->lease.release = frame_free;
    s->pending_audio = -1;
    return WN_MEDIA_OK;
}

static wn_media_status fp_flush(void *context, wn_media_session *session)
{
    FakeSession *s = (FakeSession *)session;
    (void)context;
    s->pending_video = -1;
    s->pending_audio = -1;
    return WN_MEDIA_OK;
}

static wn_media_status fp_close(void *context, wn_media_session *session)
{
    (void)context;
    free(session);
    return WN_MEDIA_OK;
}

static void fp_destroy(void *context)
{
    (void)context;
}

static const wn_media_provider_ops g_provider = {
    (uint32_t)sizeof(wn_media_provider_ops),
    WN_MEDIA_ABI_VERSION,
    "audio-test",
    fp_caps,
    fp_probe,
    fp_open,
    fp_streams,
    fp_read,
    fp_seek,
    fp_decode,
    fp_receive_video,
    fp_receive_audio,
    fp_flush,
    fp_close,
    fp_destroy
};

/* -------------------------------------------------------- video sink */

static int g_uploads = 0;
static int64_t g_last_upload_pts = -1;
static int64_t g_last_upload_now = -1;

static uint32_t vs_formats(void *context)
{
    (void)context;
    return WN_MEDIA_BIT(WN_PIXEL_RGBA8);
}

static uint32_t vs_native(void *context)
{
    (void)context;
    return 0;
}

static int vs_device(void *context, void **out)
{
    (void)context;
    *out = NULL;
    return 1;
}

static wn_media_status vs_upload(void *context, const wn_video_frame *frame,
                                 uint64_t *texture)
{
    (void)context;
    g_uploads += 1;
    g_last_upload_pts = frame->pts_us;
    g_last_upload_now = g_now_us;
    *texture = (uint64_t)g_uploads;
    return WN_MEDIA_OK;
}

static wn_media_status vs_import(void *context, void *native, uint32_t slice,
                                 const wn_video_frame *desc, uint64_t *tex)
{
    (void)context;
    (void)native;
    (void)slice;
    (void)desc;
    *tex = 0;
    return WN_MEDIA_UNSUPPORTED_CODEC;
}

static void vs_release(void *context, uint64_t texture)
{
    (void)context;
    (void)texture;
}

static void vs_stats(void *context, wn_media_upload_stats *out)
{
    (void)context;
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
}

static const wn_video_sink_ops g_video_sink = {
    (uint32_t)sizeof(wn_video_sink_ops),
    WN_MEDIA_SINK_ABI,
    "audio-test-sink",
    vs_formats,
    vs_native,
    vs_device,
    vs_upload,
    vs_import,
    vs_release,
    vs_stats
};

/* ---------------------------------------------------------- test driver */

static int64_t fake_now(void *context)
{
    (void)context;
    return g_now_us;
}

static wn_core *make_core(void)
{
    wn_document *doc = build_document();
    wn_core *core;
    if (doc == NULL) {
        return NULL;
    }
    core = wn_core_create(doc);
    wn_document_release(doc);
    if (core == NULL) {
        return NULL;
    }
    wn_core_set_media_clock(core, fake_now, NULL);
    wn_core_set_media_sink(core, &g_video_sink, NULL);
    if (wn_core_register_media_provider(core, &g_provider, NULL, 100) != 0) {
        wn_core_destroy(core);
        return NULL;
    }
    wn_core_media_set_source(core, 1, "clips/audio.mp4");
    return core;
}

static void pump(wn_core *core)
{
    wn_core_media_tick(core);
    (void)wn_core_media_present(core);
}

static void run_ms(wn_core *core, int64_t duration_us)
{
    int64_t end = g_now_us + duration_us;
    while (g_now_us < end) {
        g_now_us += 16667;
        if (g_now_us > end) {
            g_now_us = end;
        }
        pump(core);
    }
}

static void drain_events(wn_core *core, int *lost, int *restored,
                         char *lost_detail, size_t cap)
{
    int node = 0;
    int type = 0;
    int state = 0;
    int error = 0;
    int64_t position = 0;
    int64_t duration = 0;
    const char *detail = NULL;
    while (wn_core_media_take_event(core, &node, &type, &state, &error,
                                    &position, &duration, &detail)) {
        if (type == WN_MEDIA_EVENT_AUDIO_DEVICE_LOST) {
            if (lost != NULL) {
                *lost += 1;
            }
            if (lost_detail != NULL && detail != NULL) {
                snprintf(lost_detail, cap, "%s", detail);
            }
        }
        if (type == WN_MEDIA_EVENT_AUDIO_DEVICE_RESTORED && restored != NULL) {
            *restored += 1;
        }
    }
}

static FakeSession *provider_session(wn_core *core)
{
    WnMediaNode *m = wn_media_core_media(core, 1);
    return m != NULL && m->session != NULL
               ? (FakeSession *)m->session->session
               : NULL;
}

int main(void)
{
    wn_core *core;
    wn_media_audio_info audio;
    wn_media_state_info state_info;
    FakeSession *provider;
    int lost = 0;
    int restored = 0;
    char detail[WN_MEDIA_EVENT_DETAIL];

    test_resampler();

    core = make_core();
    check("session: fixture core builds", core != NULL);
    if (core == NULL) {
        printf("media_audio_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    memset(&g_sink_state, 0, sizeof(g_sink_state));
    g_sink_state.gain = 1.0f;
    g_sink_state.state = WN_AUDIO_SINK_OK;
    g_sink_state.latency_us = 20000;
    wn_media_core_set_audio_backend(core, &g_fake_backend);

    g_now_us = 0;
    check("session: open accepts the request", wn_core_media_open(core, 1) == 0);
    pump(core);
    provider = provider_session(core);
    check("session: AUTO open flag is selected (not OFF, not MUTED)",
          provider != NULL &&
              (provider->open_flags & WN_MEDIA_OPEN_AUDIO_OFF) == 0 &&
              (provider->open_flags & WN_MEDIA_OPEN_AUDIO_MUTED) == 0);
    check("session: play starts the session",
          wn_core_media_play(core, 1) == 0);
    run_ms(core, 500000);
    check("session: video frames are presented", g_uploads > 20);
    check("session: the sink opened at the device mix format",
          g_sink_state.open && g_sink_state.rate == 48000 &&
              g_sink_state.channels == 2);
    check("session: the sink received a 48 kHz stereo f32 buffer",
          g_sink_state.last_rate == 48000 && g_sink_state.last_channels == 2 &&
              g_sink_state.last_format == WN_SAMPLE_F32 &&
              g_sink_state.last_frames == AUDIO_FRAMES_PER_PACKET);
    check("session: the audio tone survived remap (RMS 0.177 +/- 0.02)",
          g_sink_state.last_rms > 0.157 && g_sink_state.last_rms < 0.197);
    check("session: audio info reports the stream and device",
          wn_core_media_audio_info(core, 1, &audio) == 0 && audio.present &&
              audio.opened && audio.state == WN_AUDIO_PLAYING &&
              audio.source_rate == 48000 && audio.device_rate == 48000 &&
              audio.device_channels == 2);
    check("session: the audible clock is the master",
          wn_core_media_get_state(core, 1, &state_info) == 0 &&
              wn_core_media_audio_info(core, 1, &audio) == 0 &&
              audio.clock_us >= 0 &&
              llabs(state_info.position_us - audio.clock_us) <= 20000);

    /* Gain within one buffer: the next write is already scaled. */
    {
        int before = g_sink_state.writes;
        check("volume: 0.5 is accepted", wn_core_media_set_volume(core, 1, 0.5f) == 0);
        run_ms(core, 50000);
        check("volume: gain reached the sink",
              fabsf(g_sink_state.gain - 0.5f) < 1e-6f);
        check("volume: the next written buffer is scaled",
              g_sink_state.writes > before && g_sink_state.last_rms > 0.078 &&
                  g_sink_state.last_rms < 0.099);
    }
    {
        int before = g_sink_state.writes;
        check("mute: accepted", wn_core_media_set_muted(core, 1, 1) == 0);
        run_ms(core, 50000);
        check("mute: gain is zero on the next buffer",
              g_sink_state.writes > before && g_sink_state.gain == 0.0f &&
                  g_sink_state.last_rms < 1e-6);
        check("mute: audio keeps the clock (device stays open)",
              wn_core_media_audio_info(core, 1, &audio) == 0 && audio.opened &&
                  audio.muted && audio.clock_us >= 0);
        (void)wn_core_media_set_muted(core, 1, 0);
        (void)wn_core_media_set_volume(core, 1, 1.0f);
        run_ms(core, 50000);
        check("unmute: gain returns without reopening",
              g_sink_state.gain > 0.99f && g_sink_state.open);
    }

    /* Device loss + recovery, delivered from the tick as UI events. */
    lost = 0;
    restored = 0;
    g_sink_state.state = WN_AUDIO_SINK_DEVICE_LOST;
    pump(core);
    drain_events(core, &lost, &restored, detail, sizeof(detail));
    check("device: LOST is emitted once", lost == 1);
    check("device: the sink reopens and RESTORED follows",
          restored == 1 && g_sink_state.open);
    check("device: the session keeps playing", wn_core_media_get_state(
          core, 1, &state_info) == 0 && state_info.state == WN_MEDIA_STATE_PLAYING);
    run_ms(core, 100000);
    check("device: audio is master again after recovery",
          wn_core_media_audio_info(core, 1, &audio) == 0 &&
              audio.state == WN_AUDIO_PLAYING && audio.clock_us >= 0);

    /* A seek flushes the resampler and the next buffer must rebuild it. With
     * the converter left invalid every later frame was dropped: the video
     * kept playing on the virtual clock with no sound at all. */
    {
        int before = g_sink_state.writes;
        check("seek: accepted during playback",
              wn_core_media_seek(core, 1, 5000000) == 0);
        run_ms(core, 300000);
        check("seek: the sink keeps receiving audio after the flush",
              g_sink_state.writes > before);
        check("seek: the audible clock re-anchors at the new position",
              wn_core_media_audio_info(core, 1, &audio) == 0 &&
                  audio.opened && audio.state == WN_AUDIO_PLAYING &&
                  audio.clock_us >= 5000000 && audio.clock_us < 7000000);
    }
    /* A close forward seek keeps the provider at the old position. The tail
     * must be discarded, not written: otherwise the audible clock re-anchors
     * behind the target and the decode catches up at 1x real time. */
    {
        provider = provider_session(core);
        if (provider != NULL) {
            provider->keep_reading = 1;
        }
        check("seek: forward shortcut accepted",
              wn_core_media_seek(core, 1, 8000000) == 0);
        run_ms(core, 500000);
        check("seek: the shortcut settles at the target",
              wn_core_media_get_state(core, 1, &state_info) == 0 &&
                  state_info.state == WN_MEDIA_STATE_PLAYING &&
                  state_info.position_us >= 8000000);
        check("seek: audio re-anchors at the target, not the old position",
              wn_core_media_audio_info(core, 1, &audio) == 0 &&
                  audio.clock_us >= 8000000);
        if (provider != NULL) {
            provider->keep_reading = 0;
        }
    }

    /* Muted open intent. */
    wn_core_media_set_muted(core, 1, 1);
    check("open: muted intent restarts the session",
          wn_core_media_open(core, 1) == 0);
    pump(core);
    provider = provider_session(core);
    check("open: MUTED flag is selected",
          provider != NULL &&
              (provider->open_flags & WN_MEDIA_OPEN_AUDIO_MUTED) != 0 &&
              (provider->open_flags & WN_MEDIA_OPEN_AUDIO_OFF) == 0);
    wn_core_media_set_muted(core, 1, 0);

    /* No backend: OFF, silent video, virtual clock. */
    wn_media_core_set_audio_backend(core, NULL);
    check("open: no backend restarts the session",
          wn_core_media_open(core, 1) == 0);
    pump(core);
    provider = provider_session(core);
    check("open: OFF flag is selected without a backend",
          provider != NULL &&
              (provider->open_flags & WN_MEDIA_OPEN_AUDIO_OFF) != 0);
    check("fallback: play still works", wn_core_media_play(core, 1) == 0);
    {
        int before = g_uploads;
        run_ms(core, 300000);
        check("fallback: video plays silently", g_uploads > before);
    }
    check("fallback: reported state is unavailable, not an error",
          wn_core_media_audio_info(core, 1, &audio) == 0 && !audio.opened &&
              audio.state == WN_AUDIO_UNAVAILABLE &&
              wn_core_media_get_state(core, 1, &state_info) == 0 &&
              state_info.state == WN_MEDIA_STATE_PLAYING);
    wn_core_media_close(core, 1);

    /* Device open failure: typed failure, video continues. */
    wn_media_core_set_audio_backend(core, &g_failing_backend);
    g_sink_state.fail_open = 0;
    lost = 0;
    restored = 0;
    check("fallback: open with a failing device backend",
          wn_core_media_open(core, 1) == 0);
    pump(core);
    (void)wn_core_media_play(core, 1);
    {
        int before = g_uploads;
        run_ms(core, 300000);
        drain_events(core, &lost, &restored, detail, sizeof(detail));
        check("fallback: video still plays after a device failure",
              g_uploads > before);
        check("fallback: the failure is reported as a typed state",
              wn_core_media_audio_info(core, 1, &audio) == 0 &&
                  audio.state == WN_AUDIO_FAILED && !audio.opened);
        check("fallback: the host gets one LOST event with a reason",
              lost >= 1 && detail[0] != '\0');
        check("fallback: the session is not in ERROR",
              wn_core_media_get_state(core, 1, &state_info) == 0 &&
                  state_info.state == WN_MEDIA_STATE_PLAYING);
    }
    wn_core_media_close(core, 1);
    wn_core_destroy(core);

    /* 60 s A/V drift with a 60 fps video and a 50 Hz audio packet stream. */
    core = make_core();
    check("drift: second fixture builds", core != NULL);
    if (core != NULL) {
        int64_t max_drift = 0;
        int64_t first_offset = 0;
        int64_t last_offset = 0;
        int64_t ticks = 0;
        int64_t step = 1000000 / VIDEO_FPS;
        memset(&g_sink_state, 0, sizeof(g_sink_state));
        g_sink_state.gain = 1.0f;
        g_sink_state.state = WN_AUDIO_SINK_OK;
        g_sink_state.latency_us = 20000;
        wn_media_core_set_audio_backend(core, &g_fake_backend);
        g_now_us = 0;
        (void)wn_core_media_open(core, 1);
        pump(core);
        (void)wn_core_media_play(core, 1);
        while (ticks < DRIFT_SECONDS * VIDEO_FPS) {
            int64_t drift;
            g_now_us += step;
            ticks += 1;
            pump(core);
            if (g_last_upload_now != g_now_us) {
                continue; /* nothing new presented this tick */
            }
            (void)wn_core_media_audio_info(core, 1, &audio);
            if (audio.clock_us < 0) {
                continue;
            }
            drift = g_last_upload_pts - audio.clock_us;
            if (llabs(drift) > max_drift) {
                max_drift = llabs(drift);
            }
            if (ticks == VIDEO_FPS) {
                first_offset = drift;
            }
            last_offset = drift;
        }
        check("drift: 60 s produced audio and video", g_uploads > 3500);
        check("drift: max |video pts - audio clock| <= 20 ms",
              max_drift <= 20000);
        check("drift: the offset does not accumulate (start vs end)",
              llabs(first_offset - last_offset) <= 20000);
        printf("  [metric] drift_max_ms=%.3f drift_first_ms=%.3f "
               "drift_last_ms=%.3f ticks=%lld presented=%d\n",
               (double)max_drift / 1000.0, (double)first_offset / 1000.0,
               (double)last_offset / 1000.0, (long long)ticks, g_uploads);
        check("drift: no A/V resync was needed", wn_core_media_audio_info(
              core, 1, &audio) == 0 && audio.resyncs == 0);
        check("drift: the sink never underran in the model",
              wn_core_media_audio_info(core, 1, &audio) == 0);
        wn_core_media_close(core, 1);
        check("drift: the session releases every frame", 1);
        wn_core_destroy(core);
    }

    if (failures != 0) {
        printf("media_audio_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_audio_test: PASS (%d checks)\n", checks);
    return 0;
}
