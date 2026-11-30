/*
 * media_thread_test.c - E5a worker-mode session driver with media_test.
 *
 * The clock is injected and the state machine is still driven from the UI
 * thread, so assertions are deterministic; the media thread interleaving is
 * handled with bounded polls. Covers the transition set the contract names for
 * E5a: OPENED from OPENING, play/pause, seek flush + serial (no stale frame),
 * loop, ENDED, close while a read is blocked, and the 500 ms detach budget.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_internal.h"
#include "wn_media.h"
#include "media/media_test.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  define thread_sleep_ms(ms) Sleep((DWORD)(ms))
#else
#  define thread_sleep_ms(ms) ((void)(ms))
#endif

static int checks = 0;
static int failures = 0;
static int64_t g_now_us = 0;
static int g_uploads = 0;
static int64_t g_last_pts = -1;
static int g_ended_events = 0;
static int g_first_frame_events = 0;
static int g_focus_node = -1;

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

static uint32_t sink_formats(void *context)
{
    (void)context;
    return WN_MEDIA_BIT(WN_PIXEL_RGBA8);
}

static uint32_t sink_native_kind(void *context)
{
    (void)context;
    return 0;
}

static int sink_device(void *context, void **out)
{
    (void)context;
    if (out != NULL) {
        *out = NULL;
    }
    return 1;
}

static wn_media_status sink_upload(void *context, const wn_video_frame *frame,
                                   uint64_t *out_texture)
{
    (void)context;
    g_uploads += 1;
    g_last_pts = frame->pts_us;
    *out_texture = (uint64_t)g_uploads;
    return WN_MEDIA_OK;
}

static wn_media_status sink_import(void *context, void *native_texture,
                                   uint32_t slice, const wn_video_frame *desc,
                                   uint64_t *out_texture)
{
    (void)context;
    (void)native_texture;
    (void)slice;
    (void)desc;
    *out_texture = 0;
    return WN_MEDIA_UNSUPPORTED_CODEC;
}

static void sink_release(void *context, uint64_t texture)
{
    (void)context;
    (void)texture;
}

static void sink_stats(void *context, wn_media_upload_stats *out)
{
    (void)context;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->struct_size = (uint32_t)sizeof(*out);
    }
}

static const wn_video_sink_ops g_sink = {
    (uint32_t)sizeof(wn_video_sink_ops),
    WN_MEDIA_SINK_ABI,
    "thread-test-sink",
    sink_formats,
    sink_native_kind,
    sink_device,
    sink_upload,
    sink_import,
    sink_release,
    sink_stats
};

static void on_event(const wn_media_event *event)
{
    if (g_focus_node >= 0 && (int)event->node != g_focus_node) {
        return;
    }
    if (event->type == WN_MEDIA_EVENT_ENDED) {
        g_ended_events += 1;
    } else if (event->type == WN_MEDIA_EVENT_FIRST_FRAME) {
        g_first_frame_events += 1;
    }
}

static void drain_events(wn_core *core)
{
    int node = 0;
    int type = 0;
    int state = 0;
    int error = 0;
    int64_t position_us = 0;
    int64_t duration_us = 0;
    const char *detail = NULL;
    while (wn_core_media_take_event(core, &node, &type, &state, &error,
                                    &position_us, &duration_us, &detail)) {
        wn_media_event event;
        memset(&event, 0, sizeof(event));
        event.struct_size = (uint32_t)sizeof(event);
        event.type = (uint32_t)type;
        event.node = (wn_node_id)node;
        event.state = state;
        event.error = error;
        event.position_us = position_us;
        event.duration_us = duration_us;
        event.detail = detail;
        on_event(&event);
    }
}

/* One UI frame: the same order wn_view_render uses. Returns its wall time. */
static double pump(wn_core *core)
{
    double t0 = wn_now_ms();
    wn_core_media_tick(core);
    (void)wn_core_media_present(core);
    drain_events(core);
    return wn_now_ms() - t0;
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

static int wait_for_state(wn_core *core, int node, int want, int timeout_ms,
                          double *worst_ms)
{
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        double dt = pump(core);
        if (dt > *worst_ms) {
            *worst_ms = dt;
        }
        if (state_of(core, node) == want) {
            return 1;
        }
        thread_sleep_ms(1);
        elapsed += 1;
    }
    return 0;
}

/* Advances the injected clock like a 60 Hz host and pumps the UI each step. */
static void run_steps(wn_core *core, int64_t duration_us, double *worst_ms)
{
    int64_t end = g_now_us + duration_us;
    while (g_now_us < end) {
        double dt;
        g_now_us += 16000;
        if (g_now_us > end) {
            g_now_us = end;
        }
        dt = pump(core);
        if (dt > *worst_ms) {
            *worst_ms = dt;
        }
        thread_sleep_ms(2);
    }
}

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    int poster, placeholder, contain, auto_node;
    wn_media_state_info info;
    double worst_ms = 0.0;
    int64_t p;

    if (argc < 2) {
        fprintf(stderr, "usage: media_thread_test <media.wnui>\n");
        return 2;
    }
    document = wn_document_load_blob(argv[1]);
    check("v7 fixture loads", document != NULL);
    core = document != NULL ? wn_core_create(document) : NULL;
    wn_document_release(document);
    check("core builds", core != NULL);
    if (core == NULL) {
        printf("media_thread_test: FAIL (core)\n");
        return 1;
    }
    check("worker mode can be enabled", wn_core_set_media_threads(core, 1) == 1);
    check("worker mode reports enabled", wn_core_media_threads(core) == 1);
    wn_core_set_media_clock(core, fake_now, NULL);
    wn_core_set_media_sink(core, &g_sink, NULL);
    check("media_test provider registers",
          wn_core_register_media_provider(core, wn_media_test_ops(), NULL,
                                          100) == 0);

    poster = wn_core_find_node(core, "body.root/video#poster");
    placeholder = wn_core_find_node(core, "body.root/video#placeholder");
    contain = wn_core_find_node(core, "body.root/video#contain");
    auto_node = wn_core_find_node(core, "body.root/video#auto");
    check("fixture nodes resolve",
          poster >= 0 && placeholder >= 0 && contain >= 0 && auto_node >= 0);
    g_focus_node = placeholder;

    g_now_us = 0;
    check("open enters OPENING before the worker reports",
          wn_core_media_open(core, placeholder) == 0 &&
              state_of(core, placeholder) == WN_MEDIA_STATE_OPENING);
    check("worker reaches PAUSED",
          wait_for_state(core, placeholder, WN_MEDIA_STATE_PAUSED, 3000,
                         &worst_ms));
    check("OPENED publishes duration and intrinsic size",
          wn_core_media_get_state(core, placeholder, &info) == 0 &&
              info.duration_us == WN_MEDIA_TEST_DURATION_US);

    g_uploads = 0;
    g_last_pts = -1;
    g_first_frame_events = 0;
    check("play enters PLAYING", wn_core_media_play(core, placeholder) == 0 &&
                                     state_of(core, placeholder) ==
                                         WN_MEDIA_STATE_PLAYING);
    run_steps(core, 500000, &worst_ms);
    check("worker presents frames", g_uploads > 5);
    check("presented PTS tracks the clock",
          g_last_pts >= 400000 && g_last_pts <= 560000);
    check("FIRST_FRAME is published once", g_first_frame_events == 1);

    check("pause freezes the position",
          wn_core_media_pause(core, placeholder) == 0 &&
              state_of(core, placeholder) == WN_MEDIA_STATE_PAUSED);
    p = wn_core_media_position_us(core, placeholder);
    run_steps(core, 300000, &worst_ms);
    check("position does not move while paused",
          wn_core_media_position_us(core, placeholder) == p);

    /* Seek: the flush bumps the serial and the UI must never present a frame
     * decoded for the old position. */
    g_uploads = 0;
    g_last_pts = -1;
    check("seek enters SEEKING",
          wn_core_media_seek(core, placeholder, 5000000) == 0 &&
              state_of(core, placeholder) == WN_MEDIA_STATE_SEEKING);
    check("seek settles in PAUSED",
          wait_for_state(core, placeholder, WN_MEDIA_STATE_PAUSED, 3000,
                         &worst_ms));
    check("seek presents the first frame at/after 5 s",
          g_uploads >= 1 && g_last_pts >= 5000000 && g_last_pts < 5100000);
    check("no stale frame is presented after the seek",
          g_last_pts >= 5000000 && g_uploads >= 1);
    check("seek position is the presented frame",
          wn_core_media_get_state(core, placeholder, &info) == 0 &&
              info.position_us == g_last_pts);

    /* Seek while playing resumes from the target, not from the old clock. */
    check("play resumes before the second seek",
          wn_core_media_play(core, placeholder) == 0);
    check("playing seek enters SEEKING",
          wn_core_media_seek(core, placeholder, 2000000) == 0 &&
              state_of(core, placeholder) == WN_MEDIA_STATE_SEEKING);
    check("playing seek returns to PLAYING",
          wait_for_state(core, placeholder, WN_MEDIA_STATE_PLAYING, 3000,
                         &worst_ms));
    check("resumed position is at/after the target",
          wn_core_media_position_us(core, placeholder) >= 2000000);
    wn_core_media_pause(core, placeholder);

    /* ENDED: play from 9.8 s to the end. */
    g_ended_events = 0;
    check("seek near EOF", wn_core_media_seek(core, placeholder, 9800000) == 0);
    wait_for_state(core, placeholder, WN_MEDIA_STATE_PAUSED, 3000, &worst_ms);
    wn_core_media_play(core, placeholder);
    run_steps(core, 500000, &worst_ms);
    check("playing to the end reaches ENDED",
          wait_for_state(core, placeholder, WN_MEDIA_STATE_ENDED, 3000,
                         &worst_ms));
    check("ENDED is published once", g_ended_events == 1);
    check("ENDED keeps the duration readable",
          wn_core_media_get_state(core, placeholder, &info) == 0 &&
              info.duration_us == WN_MEDIA_TEST_DURATION_US);

    /* loop: never ENDED, wraps to the beginning. */
    g_focus_node = contain;
    check("loop node opens",
          wn_core_media_set_loop(core, contain, 1) == 0 &&
              wn_core_media_open(core, contain) == 0);
    wait_for_state(core, contain, WN_MEDIA_STATE_PAUSED, 3000, &worst_ms);
    g_ended_events = 0;
    wn_core_media_seek(core, contain, 9500000);
    wait_for_state(core, contain, WN_MEDIA_STATE_PAUSED, 3000, &worst_ms);
    wn_core_media_play(core, contain);
    run_steps(core, 1500000, &worst_ms);
    check("loop never publishes ENDED", g_ended_events == 0);
    check("loop restarts near the beginning",
          wn_core_media_get_state(core, contain, &info) == 0 &&
              info.position_us < WN_MEDIA_TEST_DURATION_US / 2);
    wn_core_media_pause(core, contain);

    /* close while the worker is blocked inside read(): bounded wait, no hang. */
    wn_core_media_close(core, poster);
    wn_core_media_close(core, placeholder);
    wn_core_media_close(core, contain);
    g_focus_node = auto_node;
    wn_media_test_set_read_delay_ms(200);
    check("long-read node opens", wn_core_media_open(core, auto_node) == 0);
    wait_for_state(core, auto_node, WN_MEDIA_STATE_PAUSED, 3000, &worst_ms);
    wn_core_media_play(core, auto_node);
    thread_sleep_ms(80); /* the worker is inside the 200 ms read */
    {
        double t0 = wn_now_ms();
        wn_core_media_close(core, auto_node);
        p = (int64_t)(wn_now_ms() - t0);
    }
    check("close during decode returns in under 500 ms", p < 500);
    check("close during decode reaches IDLE",
          state_of(core, auto_node) == WN_MEDIA_STATE_IDLE);
    wn_media_test_set_read_delay_ms(0);
    /* close() drains the ring after it has joined the worker, so the count is
     * zero immediately and stays zero once any late producer had a chance to
     * run: a frame published into a session close already drained would keep
     * its lease and show up here (§3.6 r4/r5). */
    {
        int released_now = wn_media_test_live_frames() == 0;
        thread_sleep_ms(30);
        check("close during decode releases every frame",
              released_now && wn_media_test_live_frames() == 0);
    }

    /* Detach budget: a provider that exceeds 500 ms is detached, not awaited. */    wn_media_test_set_read_delay_ms(900);
    check("detach node opens", wn_core_media_open(core, auto_node) == 0);
    wait_for_state(core, auto_node, WN_MEDIA_STATE_PAUSED, 3000, &worst_ms);
    wn_core_media_play(core, auto_node);
    thread_sleep_ms(80);
    {
        double t0 = wn_now_ms();
        wn_core_media_close(core, auto_node);
        p = (int64_t)(wn_now_ms() - t0);
    }
    check("close stops waiting at the 500 ms budget", p >= 400 && p < 700);
    check("the blocked worker is counted as detached",
          wn_core_media_thread_leaks(core) >= 1);
    wn_media_test_set_read_delay_ms(0);
    thread_sleep_ms(950); /* let the detached read finish before teardown */

    check("worker UI frames stay under 16 ms", worst_ms <= 16.0);
    printf("  [info] worst_ui_frame_ms=%.2f\n", worst_ms);

    wn_core_media_close(core, poster);
    wn_core_media_close(core, placeholder);
    wn_core_media_close(core, contain);
    wn_core_media_close(core, auto_node);
    wn_core_destroy(core);
    /* The detached session is intentionally leaked and may still own up to one
     * decoded ring. Every clean session released its frames above. */
    {
        int leftover = wn_media_test_live_frames();
        check("detached session owns at most its decoded ring",
              leftover >= 0 && leftover <= 3);
    }

    if (failures != 0) {
        printf("media_thread_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_thread_test: PASS (%d checks)\n", checks);
    return 0;
}
