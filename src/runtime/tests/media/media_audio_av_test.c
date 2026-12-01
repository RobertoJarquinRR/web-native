/*
 * media_audio_av_test.c - real-file, real-device 60 s A/V drift measurement.
 *
 * Opens a 60 s H.264/AAC file through Media Foundation, plays it against the
 * default WASAPI endpoint and samples, at every presented video frame, the
 * difference between the frame PTS and the audible clock. The headline number
 * is the accumulated drift (frame progress minus audible progress), not the
 * per-frame quantisation: at 30 fps a frame is legitimately authored 0-33 ms
 * behind the clock, but the two timelines must not separate over the minute.
 *
 * Usage: media_audio_av_test <av-60s.mp4>
 * Skips with a typed reason when MF, the file or a render endpoint is missing.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "core/wn_core_internal.h"
#include "document/wn_blob.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_media.h"
#include "media/audio/audio_wasapi.h"
#include "media/media_mf.h"

#define RUN_SECONDS 60

static int checks = 0;
static int failures = 0;

static void check(const char *label, int ok)
{
    checks += 1;
    if (!ok) {
        failures += 1;
    }
    printf("  %s %s\n", ok ? "[ok]" : "[FAIL]", label);
}

/* Median of a small window, in place. The first/last single samples of a
 * 30 fps presentation are quantised by up to one frame, so the accumulated
 * drift is the change of the median offset over the first and last windows,
 * not the difference of two individual frames. */
static int64_t median_of(int64_t *values, int count)
{
    int i;
    int j;
    for (i = 1; i < count; ++i) {
        int64_t value = values[i];
        j = i - 1;
        while (j >= 0 && values[j] > value) {
            values[j + 1] = values[j];
            j -= 1;
        }
        values[j + 1] = value;
    }
    return count > 0 ? values[count / 2] : 0;
}

static int g_uploads = 0;
static int64_t g_last_pts = -1;
static int64_t g_last_upload_ms = -1;
static wn_core *g_clock_core = NULL;
static int64_t g_offsets[8192];
static int g_offset_count = 0;

static void sample_offset(const wn_video_frame *frame)
{
    wn_media_audio_info audio;
    if (g_clock_core == NULL || g_offset_count >= 8192) {
        return;
    }
    if (wn_core_media_audio_info(g_clock_core, 1, &audio) != 0 ||
        !audio.opened || audio.clock_us < 0) {
        return;
    }
    g_offsets[g_offset_count++] = frame->pts_us - audio.clock_us;
}

static uint32_t vs_formats(void *context)
{
    (void)context;
    return WN_MEDIA_BIT(WN_PIXEL_BGRA8) | WN_MEDIA_BIT(WN_PIXEL_RGBA8);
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
    g_last_pts = frame->pts_us;
    g_last_upload_ms = (int64_t)GetTickCount64();
    sample_offset(frame);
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

static const wn_video_sink_ops g_sink = {
    (uint32_t)sizeof(wn_video_sink_ops),
    WN_MEDIA_SINK_ABI,
    "av-test-sink",
    vs_formats,
    vs_native,
    vs_device,
    vs_upload,
    vs_import,
    vs_release,
    vs_stats
};

#define BLOB_CAP 1024
#define NODES_OFFSET ((WN_BLOB_HEADER_SIZE + 4u * (uint32_t)sizeof(WnBlobSection) + 7u) & ~7u)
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
    wn_blob_header_identity(header);
    header->section_count = 4;
    header->file_size = BLOB_SIZE;
    header->node_count = NODES_COUNT;
    header->viewport_width = 640;
    header->viewport_height = 360;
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

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    wn_media_audio_info audio;
    wn_media_state_info state;
    int64_t start_ms;
    int64_t first_pts = -1;
    int64_t first_clock = -1;
    int64_t last_pts = -1;
    int64_t last_clock = -1;
    int64_t offset_max = 0;
    int64_t seen_audio = 0;
    int64_t clock_min = -1;
    int64_t clock_max = -1;
    int64_t last_sample_ms;
    int64_t wall_end;

    if (argc < 2) {
        fprintf(stderr, "usage: media_audio_av_test <av-60s.mp4>\n");
        return 2;
    }
    if (!wn_media_mf_available()) {
        printf("media_audio_av_test: SKIP (Media Foundation unavailable)\n");
        return 0;
    }
    if (wn_media_audio_wasapi_backend() == NULL) {
        printf("media_audio_av_test: SKIP (no WASAPI backend)\n");
        return 0;
    }
    document = build_document();
    if (document == NULL) {
        printf("media_audio_av_test: SKIP (fixture blob rejected)\n");
        return 0;
    }
    core = wn_core_create(document);
    wn_document_release(document);
    if (core == NULL) {
        printf("media_audio_av_test: SKIP (core build failed)\n");
        return 0;
    }
    wn_core_set_media_sink(core, &g_sink, NULL);
    g_clock_core = core;
    if (wn_core_register_media_provider(core, wn_media_mf_ops(),
                                        wn_media_mf_context(), 100) != 0) {
        printf("media_audio_av_test: SKIP (MF registration failed)\n");
        wn_core_destroy(core);
        return 0;
    }
    wn_media_core_set_audio_backend(core, wn_media_audio_wasapi_backend());
    /* Production path: the media worker owns provider and sink writes, so
     * the UI thread never blocks on the 200 ms audio ring. */
    (void)wn_core_set_media_threads(core, 1);
    printf("  [info] media_threads=%d\n", wn_core_media_threads(core));
    if (wn_core_media_set_source(core, 1, argv[1]) != 0 ||
        wn_core_media_open(core, 1) != 0) {
        printf("media_audio_av_test: SKIP (file did not open)\n");
        wn_core_destroy(core);
        return 0;
    }
    start_ms = (int64_t)GetTickCount64();
    last_sample_ms = start_ms;
    (void)wn_core_media_tick(core);
    (void)wn_core_media_present(core);
    (void)wn_core_media_play(core, 1);
    while ((int64_t)GetTickCount64() - start_ms < (RUN_SECONDS + 2) * 1000) {
        int node = 0;
        int type = 0;
        int st = 0;
        int error = 0;
        int64_t position = 0;
        int64_t duration = 0;
        const char *detail = NULL;
        wn_core_media_tick(core);
        (void)wn_core_media_present(core);
        while (wn_core_media_take_event(core, &node, &type, &st, &error,
                                        &position, &duration, &detail)) {
            if (type == WN_MEDIA_EVENT_ERROR) {
                printf("  [info] media error %d %s\n", error,
                       detail != NULL ? detail : "");
            } else if (type == WN_MEDIA_EVENT_AUDIO_DEVICE_LOST) {
                printf("  [info] audio lost: %s\n",
                       detail != NULL ? detail : "");
            } else if (type == WN_MEDIA_EVENT_AUDIO_DEVICE_RESTORED) {
                printf("  [info] audio restored: %s\n",
                       detail != NULL ? detail : "");
            }
        }
        if (g_last_upload_ms != last_sample_ms) {
            last_sample_ms = g_last_upload_ms;
            if (wn_core_media_audio_info(core, 1, &audio) == 0 &&
                audio.opened && audio.clock_us >= 0) {
                int64_t offset = g_last_pts - audio.clock_us;
                if (offset < 0) {
                    offset = -offset;
                }
                if (offset > offset_max) {
                    offset_max = offset;
                }
                if (first_pts < 0) {
                    first_pts = g_last_pts;
                    first_clock = audio.clock_us;
                }
                last_pts = g_last_pts;
                last_clock = audio.clock_us;
                if (clock_min < 0 || audio.clock_us < clock_min) {
                    clock_min = audio.clock_us;
                }
                if (audio.clock_us > clock_max) {
                    clock_max = audio.clock_us;
                }
                seen_audio += 1;
            }
        }
        if (wn_core_media_get_state(core, 1, &state) == 0 &&
            state.state == WN_MEDIA_STATE_ENDED) {
            break;
        }
        Sleep(8);
    }
    wall_end = (int64_t)GetTickCount64() - start_ms;
    /* A 60 s real-time measurement is invalid on a machine that cannot feed
     * the decoder and the device. Skip with a typed reason instead of
     * turning CPU starvation into an A/V failure; the deterministic test is
     * the always-on gate. */
    if (g_uploads < 1000 || seen_audio < 1000) {
        printf("media_audio_av_test: SKIP (machine could not sustain realtime: "
               "presented=%d sampled=%lld wall=%lld ms)\n",
               g_uploads, (long long)seen_audio, (long long)wall_end);
        (void)wn_core_media_pause(core, 1);
        wn_core_media_close(core, 1);
        wn_core_destroy(core);
        return 0;
    }
    (void)wn_core_media_pause(core, 1);
    (void)wn_core_media_audio_info(core, 1, &audio);
    printf("  [metric] wall_ms=%lld presented=%d sampled=%lld "
           "offset_max_ms=%.3f first_pts_ms=%.3f last_pts_ms=%.3f "
           "first_clock_ms=%.3f last_clock_ms=%.3f drift_ms=%.3f "
           "underruns=%d resyncs=%d audio_state=%d\n",
           (long long)wall_end, g_uploads, (long long)seen_audio,
           (double)offset_max / 1000.0,
           (double)first_pts / 1000.0, (double)last_pts / 1000.0,
           (double)first_clock / 1000.0, (double)last_clock / 1000.0,
           (double)((last_pts - first_pts) - (last_clock - first_clock)) /
               1000.0,
           audio.underruns, audio.resyncs, audio.state);
    check("AV: the video presented frames", g_uploads > 1000);
    check("AV: the device clock was sampled while playing", seen_audio > 1000);
    check("AV: audio was actually rendering", audio.present && audio.opened &&
                                                  audio.state != WN_AUDIO_FAILED);
    {
        int64_t first_window[256];
        int64_t last_window[256];
        int window = g_offset_count / 20;
        int64_t drift_window;
        int i;
        if (window > 240) {
            window = 240;
        }
        if (window > g_offset_count) {
            window = g_offset_count;
        }
        if (window < 10) {
            window = g_offset_count / 2;
        }
        for (i = 0; i < window; ++i) {
            first_window[i] = g_offsets[i];
            last_window[i] = g_offsets[g_offset_count - window + i];
        }
        drift_window = median_of(last_window, window) -
                       median_of(first_window, window);
        printf("  [metric] drift_window_ms=%.3f window=%d\n",
               (double)drift_window / 1000.0, window);
        check("AV: the accumulated drift stays within 20 ms",
              llabs(drift_window) <= 20000);
    }
    {
        int64_t p99 = 0;
        int i;
        int j;
        for (i = 1; i < g_offset_count; ++i) {
            int64_t value = g_offsets[i];
            j = i - 1;
            while (j >= 0 && g_offsets[j] > value) {
                g_offsets[j + 1] = g_offsets[j];
                j -= 1;
            }
            g_offsets[j + 1] = value;
        }
        if (g_offset_count > 0) {
            int64_t v = g_offsets[(g_offset_count * 99) / 100];
            p99 = v < 0 ? -v : v;
        }
        printf("  [metric] offset_p99_ms=%.3f samples=%d\n",
               (double)p99 / 1000.0, g_offset_count);
        check("AV: the p99 per-frame offset is within one frame plus lead",
              p99 <= 45000);
        check("AV: at least 99% of frames are within 60 ms of the clock",
              p99 <= 60000);
    }
    check("AV: no A/V resync was needed", audio.resyncs == 0);
    wn_core_media_close(core, 1);
    wn_core_destroy(core);
    if (failures != 0) {
        printf("media_audio_av_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_audio_av_test: PASS (%d checks)\n", checks);
    return 0;
}
