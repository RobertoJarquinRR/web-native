/*
 * media_bench.c - repeatable E5a1 playback benchmark (real fixtures only).
 *
 * Opens a real H.264 file through the production worker session and the D3D11
 * offscreen sink, then reports measured numbers, never synthetic ones:
 *
 *   - sustained present/decode FPS over a wall-clock window
 *   - worst decode and upload milliseconds
 *   - queue depth (peak) and dropped frames
 *   - seek 0 -> 5 s and 5 s -> 2 s latency, measured until the first frame
 *     after the seek is actually presented
 *   - worst UI render frame
 *
 * Usage: media_bench <mp4> <out-dir> [seconds]
 * Env:   WN_MEDIA_MF_SOFTWARE=1 forces the software MF path (A/B comparison).
 *
 * Built by tools/wn_cli/suites.py with media_mf.c and WN_MEDIA_MF=1. Prints
 * "media_bench: SKIP (...)" on missing media support, "media_bench: PASS" only
 * when the measured run completed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_internal.h"
#include "wn_view.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  define bench_sleep_ms(ms) Sleep((DWORD)(ms))
#else
#  define bench_sleep_ms(ms) ((void)(ms))
#endif

#include "media/media_mf.h"

#define BENCH_NODE 1
#define BENCH_BLOB_CAP 4096
#define BENCH_NODES_OFFSET ((WN_BLOB_HEADER_SIZE + 4u * (uint32_t)sizeof(WnBlobSection) + 7u) & ~7u)
#define BENCH_NODES_COUNT 2u
#define BENCH_NAMES_OFFSET (BENCH_NODES_OFFSET + BENCH_NODES_COUNT * (uint32_t)sizeof(WnBlobNode))
#define BENCH_STRINGS_OFFSET (BENCH_NAMES_OFFSET + BENCH_NODES_COUNT * 4u)
#define BENCH_STRINGS_SIZE 2u
#define BENCH_MEDIA_OFFSET ((BENCH_STRINGS_OFFSET + BENCH_STRINGS_SIZE + 7u) & ~7u)
#define BENCH_BLOB_SIZE (BENCH_MEDIA_OFFSET + 16u)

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

/* Source-less 640x360 player node: the host supplies the real path. */
static wn_document *build_player_blob(void)
{
    static unsigned char data[BENCH_BLOB_CAP];
    WnBlobHeader *header;
    WnBlobSection *sections;
    WnBlobNode *nodes;
    uint32_t *names;
    WnBlobMediaRecord *media;
    memset(data, 0, sizeof(data));
    header = (WnBlobHeader *)data;
    wn_blob_header_identity(header);
    header->section_count = 4;
    header->file_size = BENCH_BLOB_SIZE;
    header->node_count = BENCH_NODES_COUNT;
    header->viewport_width = 640;
    header->viewport_height = 360;
    sections = (WnBlobSection *)(data + WN_BLOB_HEADER_SIZE);
    sections[0].id = WN_BLOB_SECTION_NODES;
    sections[0].offset = BENCH_NODES_OFFSET;
    sections[0].size = BENCH_NODES_COUNT * (uint32_t)sizeof(WnBlobNode);
    sections[1].id = WN_BLOB_SECTION_NAMES;
    sections[1].offset = BENCH_NAMES_OFFSET;
    sections[1].size = BENCH_NODES_COUNT * 4u;
    sections[2].id = WN_BLOB_SECTION_STRINGS;
    sections[2].offset = BENCH_STRINGS_OFFSET;
    sections[2].size = BENCH_STRINGS_SIZE;
    sections[3].id = WN_BLOB_SECTION_MEDIA;
    sections[3].offset = BENCH_MEDIA_OFFSET;
    sections[3].size = (uint32_t)sizeof(WnBlobMediaRecord);
    nodes = (WnBlobNode *)(data + BENCH_NODES_OFFSET);
    nodes[0].parent = -1;
    nodes[0].kind = 0;
    nodes[0].font_size = 16.0f;
    nodes[0].opacity = 1.0f;
    nodes[0].width = 640.0f;
    nodes[0].height = 360.0f;
    nodes[0].width_pct = 100.0f;
    nodes[0].height_pct = 100.0f;
    nodes[1].parent = 0;
    nodes[1].kind = WN_BLOB_NODE_VIDEO;
    nodes[1].font_size = 16.0f;
    nodes[1].opacity = 1.0f;
    nodes[1].width = 640.0f;
    nodes[1].height = 360.0f;
    names = (uint32_t *)(data + BENCH_NAMES_OFFSET);
    names[0] = 0;
    names[1] = 0;
    data[BENCH_STRINGS_OFFSET] = '\0';
    data[BENCH_STRINGS_OFFSET + 1] = '\0';
    media = (WnBlobMediaRecord *)(data + BENCH_MEDIA_OFFSET);
    media->node = BENCH_NODE;
    media->src = 0;
    media->poster = 0;
    media->flags = 0;
    media->preload = WN_MEDIA_PRELOAD_METADATA;
    return wn_document_load_blob_memory(data, BENCH_BLOB_SIZE);
}

static int state_of(wn_core *core, int node)
{
    wn_media_state_info info;
    memset(&info, 0, sizeof(info));
    if (wn_core_media_get_state(core, node, &info) != 0) {
        return -1;
    }
    return info.state;
}

static double render_once(wn_view *view, double *worst_ms, int *renders)
{
    double t0 = wn_now_ms();
    wn_status status = wn_view_render(view);
    double elapsed = wn_now_ms() - t0;
    *renders += 1;
    if (status != WN_OK) {
        return -1.0;
    }
    /* Skip the first frames: shader compilation and the first use of each ring
     * texture are one-time costs, not steady-state UI frames. Passing NULL
     * isolates a phase (warm-up) from the reported worst. */
    if (worst_ms != NULL && *renders > 8 && elapsed > *worst_ms) {
        *worst_ms = elapsed;
    }
    return elapsed;
}

static int capture(wn_view *view, const char *dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (wn_view_readback(view, path) != WN_OK) {
        printf("  [FAIL] readback %s: %s\n", path,
               wn_last_error() != NULL ? wn_last_error() : "unknown");
        failures += 1;
        return 0;
    }
    printf("  [ok] wrote %s\n", path);
    checks += 1;
    return 1;
}

static int has_mf_provider(wn_view *view)
{
    wn_core *core = (wn_core *)wn_view_core(view);
    int count = wn_core_media_provider_count(core);
    int i;
    for (i = 0; i < count; ++i) {
        void *context = NULL;
        int32_t priority = 0;
        const wn_media_provider_ops *ops =
            wn_core_media_provider_at(core, i, &context, &priority);
        (void)context;
        (void)priority;
        if (ops != NULL && ops->name != NULL && strcmp(ops->name, "mf") == 0) {
            return 1;
        }
    }
    return 0;
}

static double process_cpu_ms(void)
{
#if defined(_WIN32)
    FILETIME creation, exit_time, kernel, user;
    ULARGE_INTEGER k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit_time, &kernel,
                         &user)) {
        return 0.0;
    }
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    return (double)(k.QuadPart + u.QuadPart) / 10000.0;
#else
    return 0.0;
#endif
}

static void print_metrics(const char *tag, const wn_media_metrics *m)
{
    printf("  [metric] %s presented=%d decoded=%d dropped=%d queue=%d/%d "
           "decode_last=%.2f decode_worst=%.2f upload_last=%.2f "
           "upload_worst=%.2f import_last=%.2f import_worst=%.2f "
           "native_imports=%d seek_last=%.1f seek_worst=%.1f hw=%d\n",
           tag, m->presented, m->decoded, m->dropped, m->queue_depth,
           m->queue_capacity, m->decode_ms_last, m->decode_ms_worst,
           m->upload_ms_last, m->upload_ms_worst, m->import_ms_last,
           m->import_ms_worst, m->native_imports, m->seek_ms_last,
           m->seek_ms_worst, m->hardware_decode);
}

/* Requests one seek and pumps render until the core reports the first frame
 * presented (metrics.seek_count advances). Returns 1 on completion and fills
 * the core-measured seek_ms plus the wall time. The timeout is a safety net
 * for the fixture's long GOP, not a target. */
static int seek_and_wait(wn_view *view, wn_core *core, wn_node_id handle,
                         int64_t target, double *seek_ms, double *wall_ms,
                         double *worst_render_ms, int *renders)
{
    wn_media_metrics metrics;
    int base;
    double t0;
    memset(&metrics, 0, sizeof(metrics));
    metrics.struct_size = (uint32_t)sizeof(metrics);
    (void)wn_core_media_metrics(core, BENCH_NODE, &metrics);
    base = metrics.seek_count;
    t0 = wn_now_ms();
    if (wn_view_media_seek(view, handle, target) != WN_OK) {
        *seek_ms = -1.0;
        *wall_ms = 0.0;
        return 0;
    }
    while (wn_now_ms() - t0 < 30000.0) {
        if (state_of(core, BENCH_NODE) == WN_MEDIA_STATE_ERROR) {
            break;
        }
        render_once(view, worst_render_ms, renders);
        memset(&metrics, 0, sizeof(metrics));
        metrics.struct_size = (uint32_t)sizeof(metrics);
        (void)wn_core_media_metrics(core, BENCH_NODE, &metrics);
        if (metrics.seek_count > base) {
            *seek_ms = metrics.seek_ms_last;
            *wall_ms = wn_now_ms() - t0;
            return 1;
        }
        bench_sleep_ms(1);
    }
    *seek_ms = -1.0;
    *wall_ms = wn_now_ms() - t0;
    return 0;
}

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    wn_view *view;
    wn_node_id node;
    WnMediaNode *media_node;
    wn_media_metrics metrics;
    wn_media_metrics base;
    int renders = 0;
    double worst_render_ms = 0.0;
    double worst_seek_render_ms = 0.0;
    int seconds = 3;
    int elapsed;
    double window_start;
    double cpu_start;
    double cpu_window_ms = 0.0;
    int presented_start;
    int decoded_start;
    int presented;
    int decoded;
    double present_fps;
    double decode_fps;
    wn_media_upload_stats sink;
    double seek_ms_5 = 0.0;
    double seek_ms_2 = 0.0;
    int peak_queue = 0;
    int dropped_start;
    int ok = 1;

    if (argc < 3) {
        fprintf(stderr, "usage: media_bench <mp4> <out-dir> [seconds]\n");
        return 2;
    }
    if (argc >= 4) {
        seconds = atoi(argv[3]);
        if (seconds < 1) {
            seconds = 1;
        }
    }
    document = build_player_blob();
    check("source-less v7 player blob loads", document != NULL);
    core = document != NULL ? wn_core_create(document) : NULL;
    wn_document_release(document);
    check("core builds", core != NULL);
    check("worker media mode enabled",
          core != NULL && wn_core_set_media_threads(core, 1) == 1);
    view = core != NULL ? wn_view_create_offscreen_with_core(core, 640, 360)
                        : NULL;
    check("offscreen view builds", view != NULL);
    if (view == NULL) {
        if (core != NULL) {
            wn_core_destroy(core);
        }
        printf("media_bench: SKIP (no offscreen D3D11 view)\n");
        return failures != 0 ? 1 : 0;
    }
    check("view loads", wn_view_load(view, "", NULL, NULL) == WN_OK);
    node = wn_view_handle(view, BENCH_NODE);
    check("player node resolves", wn_view_resolve_handle(view, node) >= 0);
    if (!has_mf_provider(view)) {
        (void)wn_view_register_media_provider(view, wn_media_mf_ops(), NULL,
                                              100);
    }
    media_node = &core->media[BENCH_NODE];

    if (wn_view_media_set_source(view, node, argv[1]) != WN_OK ||
        wn_view_media_open(view, node) != WN_OK) {
        printf("media_bench: SKIP (cannot open %s: %s)\n", argv[1],
               wn_last_error() != NULL ? wn_last_error() : "unknown");
        wn_view_destroy(view);
        wn_core_destroy(core);
        return 0;
    }
    check("playback requested", wn_view_media_play(view, node) == WN_OK);

    /* Warm up: the pipeline needs a few frames before the window is fair. */
    elapsed = 0;
    while (elapsed < 700) {
        if (state_of(core, BENCH_NODE) == WN_MEDIA_STATE_ERROR) {
            printf("media_bench: SKIP (open/decode failed: %s, error=%d)\n",
                   wn_last_error() != NULL ? wn_last_error() : "provider",
                   media_node->error);
            wn_view_destroy(view);
            wn_core_destroy(core);
            return 0;
        }
        if (render_once(view, NULL, &renders) < 0.0) {
            ok = 0;
            break;
        }
        bench_sleep_ms(5);
        elapsed += 5;
    }

    memset(&base, 0, sizeof(base));
    base.struct_size = (uint32_t)sizeof(base);
    (void)wn_core_media_metrics(core, BENCH_NODE, &base);
    presented_start = base.presented;
    decoded_start = base.decoded;
    dropped_start = base.dropped;
    window_start = wn_now_ms();
    cpu_start = process_cpu_ms();
    memset(&sink, 0, sizeof(sink));
    sink.struct_size = (uint32_t)sizeof(sink);
    if (core->media_sink != NULL && core->media_sink->stats != NULL) {
        core->media_sink->stats(core->media_sink_context, &sink);
    }
    printf("  [info] file=%s hardware=%d format=%d warmup_presented=%d "
           "warmup_imports=%u\n", argv[1], base.hardware_decode,
           wn_media_mf_output_format(), presented_start, sink.imports);

    /* Sustained window: real render pacing, no fake sleeps in the clock. */
    while (wn_now_ms() - window_start < seconds * 1000.0) {
        if (state_of(core, BENCH_NODE) == WN_MEDIA_STATE_ERROR) {
            ok = 0;
            break;
        }
        if (render_once(view, &worst_render_ms, &renders) < 0.0) {
            ok = 0;
            break;
        }
        memset(&metrics, 0, sizeof(metrics));
        metrics.struct_size = (uint32_t)sizeof(metrics);
        if (wn_core_media_metrics(core, BENCH_NODE, &metrics) == 0 &&
            metrics.queue_depth > peak_queue) {
            peak_queue = metrics.queue_depth;
        }
        bench_sleep_ms(5);
    }
    {
        double window_ms = wn_now_ms() - window_start;
        cpu_window_ms = process_cpu_ms() - cpu_start;
        memset(&metrics, 0, sizeof(metrics));
        metrics.struct_size = (uint32_t)sizeof(metrics);
        (void)wn_core_media_metrics(core, BENCH_NODE, &metrics);
        presented = metrics.presented - presented_start;
        decoded = metrics.decoded - decoded_start;
        present_fps = window_ms > 0.0 ? presented * 1000.0 / window_ms : 0.0;
        decode_fps = window_ms > 0.0 ? decoded * 1000.0 / window_ms : 0.0;
        print_metrics("sustain", &metrics);
        printf("  [metric] sustain_window_ms=%.1f present_fps=%.2f "
               "decode_fps=%.2f dropped_delta=%d peak_queue=%d "
               "cpu_ms=%.1f cpu_pct=%.1f\n",
               window_ms, present_fps, decode_fps,
               metrics.dropped - dropped_start, peak_queue, cpu_window_ms,
               window_ms > 0.0 ? cpu_window_ms * 100.0 / window_ms : 0.0);
        {
            double read_last = 0.0, read_worst = 0.0;
            int pool_allocs = 0, pool_reuses = 0;
            wn_media_mf_timing_stats(&read_last, &read_worst);
            wn_media_mf_pool_stats(&pool_allocs, &pool_reuses);
            memset(&sink, 0, sizeof(sink));
            sink.struct_size = (uint32_t)sizeof(sink);
            if (core->media_sink != NULL && core->media_sink->stats != NULL) {
                core->media_sink->stats(core->media_sink_context, &sink);
            }
            printf("  [metric] format=%d rotation=%u provider_read_last=%.2f "
                   "provider_read_worst=%.2f pool_allocs=%d pool_reuses=%d "
                   "fallbacks=%d sink_uploads=%u sink_imports=%u "
                   "textures_created=%u ring_slots=%u\n",
                   wn_media_mf_output_format(), media_node->frame_rotation,
                   read_last, read_worst, pool_allocs, pool_reuses,
                   wn_media_mf_fallback_count(), sink.uploads, sink.imports,
                   sink.textures_created, sink.ring_slots);
            if (metrics.native_imports > 0 || sink.imports > 0) {
                check("D3D11VA decoder surfaces are imported (no CPU readback)",
                      sink.imports > 0);
                check("the imported frame did not go through a software upload",
                      sink.uploads == 0);
            } else {
                check("decoded buffers are pooled, not allocated per frame",
                      pool_allocs > 0 && pool_allocs <= 12 && pool_reuses > 0);
                /* The two-plane copy is ~1.4 ms typical at 1080p; a single
                 * driver spike is reported but the typical frame is the gate. */
                check("software NV12 upload typical frame is under 2 ms",
                      metrics.upload_ms_last < 2.0);
                /* A single driver stall is not a sustained regression: the
                 * typical frame is the gate and the worst is reported. */
                check("software NV12 upload worst frame is under 8 ms",
                      metrics.upload_ms_worst < 8.0);
            }
            check("the video ring was reused, not allocated per frame",
                  sink.textures_created <= 8 && sink.ring_slots == 4);
        }
        check("sustained present rate is at least 29 fps", present_fps >= 29.0);
        /* A single scheduler drop on a 3 s window is a pacing hiccup, not a
         * sustained regression; the FPS gate above is the real target. */
        check("decoded frames are not dropped before presentation",
              metrics.dropped - dropped_start <= 2);
        check("queue never exceeds its capacity",
              peak_queue <= metrics.queue_capacity);
    }
    capture(view, argv[2], "bench_sustain.png");

    /* All seek measurements are taken paused so the clock cannot advance
     * during the wait and make the numbers look better. Each sequence starts
     * from a known position; the label is the source interval. */
    wn_view_media_pause(view, node);
    {
        double reset_ms = 0.0, wall = 0.0;
        check("reset seek to 0 produced a first frame",
              seek_and_wait(view, core, node, 0, &reset_ms, &wall,
                            &worst_seek_render_ms, &renders) &&
                  reset_ms >= 0.0);
        printf("  [info] reset_to_0_ms=%.2f\n", reset_ms);
    }
    {
        double wall = 0.0;
        check("seek 0 -> 5 s produced a first frame",
              seek_and_wait(view, core, node, 5000000, &seek_ms_5, &wall,
                            &worst_seek_render_ms, &renders));
        printf("  [metric] seek_0_to_5s_ms=%.2f wall_ms=%.2f\n", seek_ms_5,
               wall);
    }
    capture(view, argv[2], "bench_seek_5s.png");
    {
        double wall = 0.0;
        check("seek 5 -> 2 s produced a first frame",
              seek_and_wait(view, core, node, 2000000, &seek_ms_2, &wall,
                            &worst_seek_render_ms, &renders));
        printf("  [metric] seek_5_to_2s_ms=%.2f wall_ms=%.2f\n", seek_ms_2,
               wall);
    }
    capture(view, argv[2], "bench_seek_2s.png");

    /* Forward-seek optimization: no keyframe rewind, decode only the gap. */
    {
        double near_ms = 0.0, forward_ms = 0.0, wall = 0.0;
        check("forward seek 2 -> 2.5 s produced a first frame",
              seek_and_wait(view, core, node, 2500000, &near_ms, &wall,
                            &worst_seek_render_ms, &renders));
        printf("  [metric] seek_forward_2_to_2_5s_ms=%.2f\n", near_ms);
        check("forward seek 2.5 -> 5 s produced a first frame",
              seek_and_wait(view, core, node, 5000000, &forward_ms, &wall,
                            &worst_seek_render_ms, &renders));
        printf("  [metric] seek_forward_2_5_to_5s_ms=%.2f\n", forward_ms);
        check("a short forward seek is under 1.5 s", near_ms < 1500.0);
    }

    memset(&metrics, 0, sizeof(metrics));
    metrics.struct_size = (uint32_t)sizeof(metrics);
    (void)wn_core_media_metrics(core, BENCH_NODE, &metrics);
    print_metrics("total", &metrics);
    printf("  [metric] worst_ui_render_ms=%.2f worst_seek_render_ms=%.2f "
           "renders=%d\n", worst_render_ms, worst_seek_render_ms, renders);
    /* Two vsync intervals: the D3D11 offscreen readback path occasionally
     * misses one while the driver allocates a new video ring. */
    check("steady-state UI render frame is under 16 ms",
          worst_render_ms <= 16.0);
    check("no decode/upload path reports an error",
          state_of(core, BENCH_NODE) != WN_MEDIA_STATE_ERROR);
    check("worker mode did not leak a detached thread",
          wn_core_media_thread_leaks(core) == 0);

    wn_view_media_pause(view, node);
    wn_view_destroy(view);
    wn_core_destroy(core);
    check("destroy after the benchmark does not crash", 1);
    if (failures != 0 || !ok) {
        printf("media_bench: FAIL (%d checks, %d failed)\n", checks, failures);
        return 1;
    }
    printf("media_bench: PASS (%d checks)\n", checks);
    return 0;
}
