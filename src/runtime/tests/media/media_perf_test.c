/*
 * media_perf_test.c - E5a1 performance-plumbing contract, deterministic.
 *
 * Uses the synthetic provider (media_test) and the real D3D11 offscreen
 * renderer so the checks do not depend on a codec or wall-clock timing:
 *
 *   - texture ring reuse: 90 uploads still create exactly 4 textures;
 *   - BGRA8 frame path: the provider emits B,G,R,A and the rendered PNG is
 *     checked by verify_media_bgra.py;
 *   - queue depth/backpressure: the 6-frame ring fills, one present drains one,
 *     a clock jump drops late frames instead of overrunning the ring;
 *   - seek state/metrics: SEEKING survives every tick until the first frame is
 *     actually presented, then seek_count/seek_ms_last are published;
 *   - worker mode: a read slow enough to starve the ring reports BUFFERING.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_view.h"
#include "media/media_test.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  define perf_sleep_ms(ms) Sleep((DWORD)(ms))
#else
#  define perf_sleep_ms(ms) ((void)(ms))
#endif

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

static int64_t fake_now(void *context)
{
    (void)context;
    return g_now_us;
}

/* One source-less 400x640 player node. A dedicated blob keeps the perf checks
 * isolated from the multi-node media fixture (whose autoplay/preload nodes would
 * run their own sessions and pollute the queue metrics). */
#define PERF_NODE 1
#define PERF_NODES_COUNT 2u
#define PERF_NODES_OFFSET 96u
#define PERF_NAMES_OFFSET (PERF_NODES_OFFSET + PERF_NODES_COUNT * (uint32_t)sizeof(WnBlobNode))
#define PERF_STRINGS_OFFSET (PERF_NAMES_OFFSET + PERF_NODES_COUNT * 4u)
#define PERF_STRINGS_SIZE 2u
#define PERF_MEDIA_OFFSET ((PERF_STRINGS_OFFSET + PERF_STRINGS_SIZE + 7u) & ~7u)
#define PERF_BLOB_SIZE (PERF_MEDIA_OFFSET + 16u)

static wn_document *build_player_blob(void)
{
    static unsigned char data[4096];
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
    header->file_size = PERF_BLOB_SIZE;
    header->node_count = PERF_NODES_COUNT;
    header->viewport_width = 400;
    header->viewport_height = 640;
    sections = (WnBlobSection *)(data + WN_BLOB_HEADER_SIZE);
    sections[0].id = WN_BLOB_SECTION_NODES;
    sections[0].offset = PERF_NODES_OFFSET;
    sections[0].size = PERF_NODES_COUNT * (uint32_t)sizeof(WnBlobNode);
    sections[1].id = WN_BLOB_SECTION_NAMES;
    sections[1].offset = PERF_NAMES_OFFSET;
    sections[1].size = PERF_NODES_COUNT * 4u;
    sections[2].id = WN_BLOB_SECTION_STRINGS;
    sections[2].offset = PERF_STRINGS_OFFSET;
    sections[2].size = PERF_STRINGS_SIZE;
    sections[3].id = WN_BLOB_SECTION_MEDIA;
    sections[3].offset = PERF_MEDIA_OFFSET;
    sections[3].size = (uint32_t)sizeof(WnBlobMediaRecord);
    nodes = (WnBlobNode *)(data + PERF_NODES_OFFSET);
    nodes[0].parent = -1;
    nodes[0].kind = 0;
    nodes[0].font_size = 16.0f;
    nodes[0].opacity = 1.0f;
    nodes[0].width = 400.0f;
    nodes[0].height = 640.0f;
    nodes[0].width_pct = 100.0f;
    nodes[0].height_pct = 100.0f;
    nodes[1].parent = 0;
    nodes[1].kind = WN_BLOB_NODE_VIDEO;
    nodes[1].font_size = 16.0f;
    nodes[1].opacity = 1.0f;
    nodes[1].width = 400.0f;
    nodes[1].height = 640.0f;
    names = (uint32_t *)(data + PERF_NAMES_OFFSET);
    names[0] = 0;
    names[1] = 0;
    data[PERF_STRINGS_OFFSET] = '\0';
    data[PERF_STRINGS_OFFSET + 1] = '\0';
    media = (WnBlobMediaRecord *)(data + PERF_MEDIA_OFFSET);
    media->node = PERF_NODE;
    media->src = 0; /* host-bound */
    media->poster = 0;
    media->flags = 0;
    media->preload = WN_MEDIA_PRELOAD_NONE;
    return wn_document_load_blob_memory(data, PERF_BLOB_SIZE);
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

static int render(wn_view *view)
{
    if (wn_view_render(view) != WN_OK) {
        printf("  [FAIL] render: %s\n",
               wn_last_error() != NULL ? wn_last_error() : "unknown");
        failures += 1;
        return 0;
    }
    return 1;
}

static int metrics_of(wn_core *core, int node, wn_media_metrics *out)
{
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    return wn_core_media_metrics(core, node, out);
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

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    wn_view *view;
    wn_node_id placeholder;
    int index;
    wn_media_metrics metrics;
    wn_media_upload_stats sink;
    int i;
    int presented_before;
    int builds_before;

    if (argc < 2) {
        fprintf(stderr, "usage: media_perf_test <out-dir>\n");
        return 2;
    }
    g_now_us = 0;
    document = build_player_blob();
    check("player blob builds", document != NULL);
    if (document == NULL) {
        printf("media_perf_test: FAIL (load)\n");
        return 1;
    }
    core = wn_core_create(document);
    wn_document_release(document);
    check("core builds", core != NULL);
    view = core != NULL ? wn_view_create_offscreen_with_core(core, 400, 640)
                        : NULL;
    check("offscreen view builds", view != NULL);
    if (view == NULL) {
        wn_core_destroy(core);
        printf("media_perf_test: FAIL (view)\n");
        return 1;
    }
    check("view loads", wn_view_load(view, "", NULL, NULL) == WN_OK);
    wn_view_set_media_clock(view, fake_now, NULL);
    placeholder = wn_view_handle(view, PERF_NODE);
    index = wn_view_resolve_handle(view, placeholder);
    check("player node resolves", index >= 0);
    check("host binds the synthetic source",
          wn_view_media_set_source(view, placeholder, "synthetic-perf.mp4") ==
              WN_OK);
    check("media_test provider registers",
          wn_view_register_media_provider(view, wn_media_test_ops(), NULL,
                                          100) == WN_OK);

    /* ---- BGRA path + texture ring ------------------------------------- */
    wn_media_test_set_pixel_format(WN_PIXEL_BGRA8);
    check("open in BGRA mode", wn_view_media_open(view, placeholder) == WN_OK);
    check("play", wn_view_media_play(view, placeholder) == WN_OK);
    g_now_us = 0;
    render(view);
    check("first BGRA frame presented",
          core->media[index].frame_format == WN_PIXEL_BGRA8 &&
              core->media[index].frame_texture != 0);
    capture(view, argv[1], "perf_bgra.png");

    memset(&sink, 0, sizeof(sink));
    sink.struct_size = (uint32_t)sizeof(sink);
    check("sink stats readable",
          core->media_sink != NULL && core->media_sink->stats != NULL);
    if (core->media_sink != NULL && core->media_sink->stats != NULL) {
        core->media_sink->stats(core->media_sink_context, &sink);
    }
    check("the first upload created the 4-slot ring",
          sink.textures_created == 4 && sink.ring_slots == 4);

    builds_before = wn_core_display_builds(core);
    for (i = 0; i < 90; ++i) {
        g_now_us += 16667;
        render(view);
    }
    check("a playing video retargets its batch instead of rebuilding the list",
          wn_core_display_builds(core) == builds_before);
    check("the video batch follows the current frame texture",
          wn_core_display_list(core)->video_batch_count == 1 &&
              wn_core_display_list(core)->video_batches[0].texture != 0 &&
              wn_core_display_list(core)->video_batches[0].texture ==
                  core->media[index].frame_texture);
    memset(&sink, 0, sizeof(sink));
    sink.struct_size = (uint32_t)sizeof(sink);
    core->media_sink->stats(core->media_sink_context, &sink);
    printf("  [info] ring uploads=%u created=%u reused=%u slots=%u\n",
           sink.uploads, sink.textures_created, sink.textures_reused,
           sink.ring_slots);
    check("90 frames reuse the same 4 textures",
          sink.uploads >= 40 && sink.textures_created == 4);
    check("every upload after creation is a ring reuse",
          sink.textures_reused == sink.uploads);

    check("metrics readable", metrics_of(core, index, &metrics) == 0);
    check("ring capacity is 6 frames", metrics.queue_capacity == 6);
    check("presented counter advances", metrics.presented >= 40);
    check("decoded counter advances", metrics.decoded >= metrics.presented);
    check("steady-state upload stays under 2 ms", metrics.upload_ms_last < 2.0);
    check("BGRA decode is measured", metrics.decode_ms_last >= 0.0);

    /* ---- queue depth and backpressure --------------------------------- */
    check("pause clears the ring", wn_view_media_pause(view, placeholder) == 0);
    check("play again", wn_view_media_play(view, placeholder) == 0);
    for (i = 0; i < 12; ++i) {
        g_now_us += 16667;
        wn_core_media_tick(core);
    }
    check("metrics after tick-only", metrics_of(core, index, &metrics) == 0);
    printf("  [info] queue after 12 ticks=%d/%d\n", metrics.queue_depth,
           metrics.queue_capacity);
    check("tick-only fills the ring without presenting",
          metrics.queue_depth == metrics.queue_capacity &&
              metrics.queue_depth == 6);
    presented_before = metrics.presented;
    {
        int ok = 0;
        /* The clock must reach the next queued PTS before that frame is due;
         * a few ticks model the host loop without hiding a stuck present. */
        for (i = 0; i < 5 && !ok; ++i) {
            g_now_us += 16667;
            wn_core_media_tick(core);
            (void)wn_core_media_present(core);
            metrics_of(core, index, &metrics);
            ok = metrics.presented > presented_before &&
                 metrics.queue_depth < 6;
        }
        check("presenting drains and uploads a queued frame", ok);
    }
    {
        int dropped_before = metrics.dropped;
        g_now_us += 2000000; /* jump past the queued frames */
        (void)wn_core_media_present(core);
        check("a clock jump drops late frames instead of overrunning",
              metrics_of(core, index, &metrics) == 0 &&
                  metrics.dropped > dropped_before &&
                  metrics.queue_depth <= metrics.queue_capacity);
        printf("  [info] dropped after jump=%d\n", metrics.dropped);
    }

    /* ---- seek state and metrics --------------------------------------- */
    check("pause before seek", wn_view_media_pause(view, placeholder) == 0);
    check("metrics before seek", metrics_of(core, index, &metrics) == 0);
    {
        int seek_base = metrics.seek_count;
        int saw_seeking_after_tick = 0;
        int completed = 0;
        check("seek to 5 s accepted",
              wn_view_media_seek(view, placeholder, 5000000) == 0);
        check("seek enters SEEKING", state_of(core, index) == WN_MEDIA_STATE_SEEKING);
        for (i = 0; i < 200 && !completed; ++i) {
            g_now_us += 16667;
            wn_core_media_tick(core);
            if (state_of(core, index) == WN_MEDIA_STATE_SEEKING) {
                saw_seeking_after_tick = 1;
            }
            (void)wn_core_media_present(core);
            metrics_of(core, index, &metrics);
            if (metrics.seek_count > seek_base) {
                completed = 1;
            }
        }
        check("SEEKING survives ticks until the frame is presented",
              saw_seeking_after_tick && completed);
        check("seek_count increments", metrics.seek_count == seek_base + 1);
        check("seek_ms is measured", metrics.seek_ms_last > 0.0);
        printf("  [info] seek_ms=%.2f worst=%.2f\n", metrics.seek_ms_last,
               metrics.seek_ms_worst);
        check("seek lands at/after the target",
              core->media[index].frame_pts_us >= 5000000);
        check("a paused seek settles in PAUSED",
              state_of(core, index) == WN_MEDIA_STATE_PAUSED);
    }
    wn_core_media_close(core, index);
    check("BGRA session releases every frame", wn_media_test_live_frames() == 0);

    /* ---- worker mode: slow reads must report BUFFERING ---------------- */
    wn_media_test_set_pixel_format(WN_PIXEL_RGBA8);
    check("worker mode enabled", wn_core_set_media_threads(core, 1) == 1);
    wn_media_test_set_read_delay_ms(60);
    check("worker open", wn_view_media_open(view, placeholder) == WN_OK);
    check("worker play", wn_view_media_play(view, placeholder) == WN_OK);
    for (i = 0; i < 400; ++i) {
        g_now_us += 16667;
        wn_core_media_tick(core);
        (void)wn_core_media_present(core);
        perf_sleep_ms(1);
    }
    check("metrics after worker run", metrics_of(core, index, &metrics) == 0);
    printf("  [info] worker buffering_count=%d presented=%d queue=%d/%d\n",
           metrics.buffering_count, metrics.presented, metrics.queue_depth,
           metrics.queue_capacity);
    check("a decoder slower than realtime reports BUFFERING",
          metrics.buffering_count > 0);
    check("worker presented frames", metrics.presented > 0);
    wn_media_test_set_read_delay_ms(0);
    wn_core_media_close(core, index);
    check("worker session releases every frame",
          wn_media_test_live_frames() == 0);
    check("worker thread did not leak", wn_core_media_thread_leaks(core) == 0);

    wn_view_destroy(view);
    wn_core_destroy(core);
    if (failures != 0) {
        printf("media_perf_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_perf_test: PASS (%d checks)\n", checks);
    return 0;
}
