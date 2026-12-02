/*
 * media_controls_test.c - native <video controls> (E8).
 *
 * Covers the internal layout at different widths, the hit regions, the
 * play/pause/seek/volume/mute mapping to the real session, seek/volume drag
 * clamping, the disabled/error states, keyboard focus and the no-fall-through
 * rule. Also renders the offscreen PNG evidence at 1280x720 (main + narrow
 * video) plus the IDLE and ERROR bars.
 *
 * Every value asserted comes from the session record; nothing here reads a
 * fake progress or a host overlay.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "media/media_controls.h"
#include "media/media_test.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_view.h"

#if defined(_MSC_VER)
#  pragma warning(disable : 4702)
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

static int near(float actual, float expected, float tolerance)
{
    float delta = actual - expected;
    if (delta < 0.0f) {
        delta = -delta;
    }
    return delta <= tolerance;
}

static int inside(const wn_rect *outer, const wn_rect *inner)
{
    return inner->x >= outer->x - 0.01f &&
           inner->y >= outer->y - 0.01f &&
           inner->x + inner->w <= outer->x + outer->w + 0.01f &&
           inner->y + inner->h <= outer->y + outer->h + 0.01f;
}

static void center(const wn_rect *r, float *x, float *y)
{
    *x = r->x + r->w * 0.5f;
    *y = r->y + r->h * 0.5f;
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

static int64_t position_of(wn_core *core, int node)
{
    wn_media_state_info info;
    memset(&info, 0, sizeof(info));
    if (wn_core_media_get_state(core, node, &info) != 0) {
        return -1;
    }
    return info.position_us;
}

static void click(wn_core *core, float x, float y)
{
    (void)wn_core_pointer_down(core, x, y);
    (void)wn_core_pointer_up(core, x, y);
}

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    wn_view *view;
    int main_node;
    int narrow;
    int plain;
    int body;
    wn_media_controls_layout main_layout;
    wn_media_controls_layout narrow_layout;
    wn_media_controls_layout plain_layout;
    wn_rect main_box = {0.0f, 0.0f, 960.0f, 540.0f};
    wn_rect narrow_box = {1000.0f, 16.0f, 160.0f, 90.0f};
    float px;
    float py;

    if (argc < 3) {
        fprintf(stderr, "usage: media_controls_test <media-controls.wnui> <out-dir>\n");
        return 2;
    }
    checks = 0;
    failures = 0;
    g_now_us = 0;

    /* ---------------------------------------------------- layout / IDLE */
    document = wn_document_load_blob(argv[1]);
    {
        char text[32];
        check("time format 0:00",
              wn_media_controls_format_time(0, text, (int)sizeof(text)) == 0 &&
                  strcmp(text, "0:00") == 0);
        check("time format 1:05",
              wn_media_controls_format_time(65000000, text,
                                            (int)sizeof(text)) == 0 &&
                  strcmp(text, "1:05") == 0);
        check("time format 1:02:05",
              wn_media_controls_format_time(3725000000LL, text,
                                            (int)sizeof(text)) == 1 &&
                  strcmp(text, "1:02:05") == 0);
        check("time format clamps negatives",
              wn_media_controls_format_time(-5, text, (int)sizeof(text)) == 0 &&
                  strcmp(text, "0:00") == 0);
    }
    check("controls fixture loads", document != NULL);
    if (document == NULL) {
        printf("media_controls_test: FAIL (%s)\n",
               wn_last_error() != NULL ? wn_last_error() : "load");
        return 1;
    }
    core = wn_core_create(document);
    wn_document_release(document);
    check("core builds", core != NULL);
    view = core != NULL ? wn_view_create_offscreen_with_core(core, 1280, 720)
                        : NULL;
    check("offscreen 1280x720 view builds", view != NULL);
    if (view == NULL) {
        if (core != NULL) {
            wn_core_destroy(core);
        }
        printf("media_controls_test: FAIL (view)\n");
        return 1;
    }
    check("view loads", wn_view_load(view, "", NULL, NULL) == WN_OK);
    wn_view_set_media_clock(view, fake_now, NULL);

    core = (wn_core *)wn_view_core(view);
    main_node = wn_core_find_node(core, "body.root/video#main");
    narrow = wn_core_find_node(core, "body.root/video#narrow");
    plain = wn_core_find_node(core, "body.root/video#plain");
    body = wn_core_find_node(core, "body.root");
    check("control nodes resolve",
          main_node >= 0 && narrow >= 0 && plain >= 0 && body >= 0);

    check("main declares controls",
          wn_media_controls_available(core, main_node) == 1);
    check("plain video has no controls",
          wn_media_controls_available(core, plain) == 0);
    check("main layout resolves",
          wn_media_controls_resolve(core, main_node, &main_layout) == 0 &&
              main_layout.visible);
    check("plain layout stays hidden",
          wn_media_controls_resolve(core, plain, &plain_layout) == 0 &&
              !plain_layout.visible);
    check("narrow layout resolves",
          wn_media_controls_resolve(core, narrow, &narrow_layout) == 0 &&
              narrow_layout.visible);

    /* Main 960x540 -> a 40px bar at the bottom of the content box. */
    check("main bar is anchored to the bottom of the box",
          near(main_layout.bar.x, 0.0f, 0.01f) &&
              near(main_layout.bar.y, 500.0f, 0.01f) &&
              near(main_layout.bar.w, 960.0f, 0.01f) &&
              near(main_layout.bar.h, 40.0f, 0.01f));
    check("bar respects the video box (does not escape)",
          inside(&main_box, &main_layout.bar));
    check("bar sub-regions stay inside the bar",
          inside(&main_layout.bar, &main_layout.play) &&
              inside(&main_layout.bar, &main_layout.mute) &&
              inside(&main_layout.bar, &main_layout.seek) &&
              inside(&main_layout.bar, &main_layout.volume) &&
              inside(&main_layout.bar, &main_layout.time));
    check("play/time/seek/volume/mute do not overlap",
          main_layout.play.x + main_layout.play.w <= main_layout.time.x + 0.01f &&
              main_layout.time.x + main_layout.time.w <=
                  main_layout.seek.x + 0.01f &&
              main_layout.seek.x + main_layout.seek.w <=
                  main_layout.volume.x + 0.01f &&
              main_layout.volume.x + main_layout.volume.w <=
                  main_layout.mute.x + 0.01f &&
              main_layout.mute.x + main_layout.mute.w <=
                  main_layout.bar.x + main_layout.bar.w + 0.01f);
    check("time and volume fit at 960px",
          main_layout.shows_time && main_layout.shows_volume);
    check("bar scales down with the box",
          near(narrow_layout.bar.h, 20.0f, 0.01f) &&
              narrow_layout.bar.h < main_layout.bar.h);
    check("narrow video keeps a usable seek track",
          narrow_layout.visible && narrow_layout.seek.w >= 20.0f);
    check("narrow bar stays inside its 160x90 box",
          inside(&narrow_box, &narrow_layout.bar));
    check("IDLE disables the controls",
          !main_layout.enabled && !main_layout.play_enabled &&
              !main_layout.seek_enabled && !main_layout.audio_enabled);

    /* Hit regions. */
    center(&main_layout.play, &px, &py);
    check("play region wins",
          wn_media_controls_part_at(core, main_node, px, py) ==
              WN_MEDIA_CONTROL_PLAY);
    center(&main_layout.mute, &px, &py);
    check("mute region wins",
          wn_media_controls_part_at(core, main_node, px, py) ==
              WN_MEDIA_CONTROL_MUTE);
    px = main_layout.seek.x + main_layout.seek.w * 0.5f;
    py = main_layout.seek.y;
    check("seek region wins",
          wn_media_controls_part_at(core, main_node, px, py) ==
              WN_MEDIA_CONTROL_SEEK);
    px = main_layout.volume.x + main_layout.volume.w * 0.5f;
    py = main_layout.volume.y;
    check("volume region wins",
          wn_media_controls_part_at(core, main_node, px, py) ==
              WN_MEDIA_CONTROL_VOLUME);
    check("empty bar area is BAR, not a control",
          wn_media_controls_part_at(core, main_node,
                                    main_layout.bar.x + main_layout.bar.w - 1.0f,
                                    main_layout.bar.y + 1.0f) ==
              WN_MEDIA_CONTROL_BAR);
    check("the video frame above the bar is not a control",
          wn_media_controls_part_at(core, main_node, 20.0f, 20.0f) ==
              WN_MEDIA_CONTROL_NONE);
    check("outside the node is not a control",
          wn_media_controls_part_at(core, main_node, -5.0f, -5.0f) ==
              WN_MEDIA_CONTROL_NONE);
    center(&main_layout.play, &px, &py);
    {
        wn_media_control_part part = WN_MEDIA_CONTROL_NONE;
        check("node_at finds the video on its control bar",
              wn_media_controls_node_at(core, px, py, &part) == main_node &&
                  part == WN_MEDIA_CONTROL_PLAY);
        check("node_at ignores the video frame",
              wn_media_controls_node_at(core, 20.0f, 20.0f, &part) == -1);
    }

    /* An actionable DOM ancestor must not receive a control click. */
    core->nodes[body].action = ACTION_SELECT;
    center(&main_layout.play, &px, &py);
    check("the ancestor is actionable for a normal hit test",
          wn_core_hit_test(core, 20.0f, 20.0f) == body);
    check("a control press targets the video, not the ancestor",
          wn_core_pointer_down(core, px, py) == main_node);
    check("a control press does not enter the press/select path",
          wn_core_press(core) == -1 && wn_core_selected(core) < 0);
    check("a control release does not select the ancestor",
          wn_core_pointer_up(core, px, py) == main_node &&
              wn_core_selected(core) < 0);

    /* Disabled keyboard focus does nothing. */
    {
        int changed = 0;
        check("Space with IDLE controls is a no-op",
              wn_core_media_key(core, WN_KEY_SPACE, 0u, &changed) == main_node &&
                  changed == 0 && state_of(core, main_node) ==
                                      WN_MEDIA_STATE_IDLE);
    }

    render(view);
    capture(view, argv[2], "controls_disabled.png");

    /* ERROR: open without a provider. */
    check("open without a provider is accepted",
          wn_core_media_open(core, main_node) == 0);
    check("open without a provider ends in ERROR",
          state_of(core, main_node) == WN_MEDIA_STATE_ERROR);
    check("ERROR layout is visible, disabled and marked error",
          wn_media_controls_resolve(core, main_node, &main_layout) == 0 &&
              main_layout.visible && main_layout.error && !main_layout.enabled);
    {
        int before = state_of(core, main_node);
        int changed = 0;
        click(core, main_layout.bar.x + main_layout.play.w * 0.5f,
              main_layout.play.y + main_layout.play.h * 0.5f);
        check("a control click in ERROR does nothing",
              state_of(core, main_node) == before && wn_core_press(core) == -1);
        check("Space in ERROR does nothing",
              wn_core_media_key(core, WN_KEY_SPACE, 0u, &changed) == main_node &&
                  changed == 0);
    }
    render(view);
    capture(view, argv[2], "controls_error.png");
    wn_view_destroy(view);
    view = NULL;
    core = NULL;

    /* --------------------------------------------------- playing / paused */
    document = wn_document_load_blob(argv[1]);
    check("controls fixture reloads", document != NULL);
    if (document == NULL) {
        printf("media_controls_test: FAIL (reload)\n");
        return 1;
    }
    core = wn_core_create(document);
    wn_document_release(document);
    check("playback core builds", core != NULL);
    view = core != NULL ? wn_view_create_offscreen_with_core(core, 1280, 720)
                        : NULL;
    check("playback view builds", view != NULL);
    if (view == NULL) {
        if (core != NULL) {
            wn_core_destroy(core);
        }
        printf("media_controls_test: FAIL (playback view)\n");
        return 1;
    }
    check("playback view loads", wn_view_load(view, "", NULL, NULL) == WN_OK);
    wn_view_set_media_clock(view, fake_now, NULL);
    core = (wn_core *)wn_view_core(view);
    main_node = wn_core_find_node(core, "body.root/video#main");
    narrow = wn_core_find_node(core, "body.root/video#narrow");
    plain = wn_core_find_node(core, "body.root/video#plain");
    check("playback nodes resolve",
          main_node >= 0 && narrow >= 0 && plain >= 0);
    check("media_test provider registers",
          wn_core_register_media_provider(core, wn_media_test_ops(), NULL, 100) ==
              0);
    check("open main and narrow",
          wn_core_media_open(core, main_node) == 0 &&
              wn_core_media_open(core, narrow) == 0);
    check("both sessions are PAUSED",
          state_of(core, main_node) == WN_MEDIA_STATE_PAUSED &&
              state_of(core, narrow) == WN_MEDIA_STATE_PAUSED);
    check("a ready session enables the controls",
          wn_media_controls_resolve(core, main_node, &main_layout) == 0 &&
              main_layout.enabled && main_layout.play_enabled &&
              main_layout.seek_enabled && main_layout.audio_enabled);

    /* Play at 8 s of media time (10 s fixture). */
    check("play via the control bar",
          wn_core_pointer_down(core, main_layout.play.x +
                                          main_layout.play.w * 0.5f,
                               main_layout.play.y +
                                          main_layout.play.h * 0.5f) ==
                  main_node &&
              state_of(core, main_node) == WN_MEDIA_STATE_PLAYING);
    wn_core_pointer_up(core, main_layout.play.x + main_layout.play.w * 0.5f,
                       main_layout.play.y + main_layout.play.h * 0.5f);
    g_now_us = 8000000;
    render(view);
    check("position comes from the session clock",
          position_of(core, main_node) >= 7900000 &&
              position_of(core, main_node) <= 8100000);
    check("playing shows the pause icon state",
          wn_media_controls_resolve(core, main_node, &main_layout) == 0 &&
              main_layout.playing);
    check("seek fill follows the real position",
          near(main_layout.seek_fill.w / main_layout.seek.w, 0.8f, 0.02f));
    check("the display list carries an overlay batch",
          wn_core_display_list(core)->overlay_batch_count >= 1);
    capture(view, argv[2], "controls_playing.png");

    /* Pause, then seek to 5 s through the session API and capture. */
    check("pause via the control bar",
          wn_core_pointer_down(core, main_layout.play.x +
                                          main_layout.play.w * 0.5f,
                               main_layout.play.y +
                                          main_layout.play.h * 0.5f) ==
                  main_node &&
              state_of(core, main_node) == WN_MEDIA_STATE_PAUSED);
    wn_core_pointer_up(core, main_layout.play.x + main_layout.play.w * 0.5f,
                       main_layout.play.y + main_layout.play.h * 0.5f);
    check("pause freezes the position",
          position_of(core, main_node) >= 7900000 &&
              position_of(core, main_node) <= 8100000);
    check("seek to 5 s", wn_core_media_seek(core, main_node, 5000000) == 0);
    render(view);
    check("seek lands on the 5 s frame",
          position_of(core, main_node) >= 4900000 &&
              position_of(core, main_node) <= 5100000);
    check("paused shows the play icon state",
          wn_media_controls_resolve(core, main_node, &main_layout) == 0 &&
              !main_layout.playing);
    check("paused seek fill is the real 50%",
          near(main_layout.seek_fill.w / main_layout.seek.w, 0.5f, 0.02f));
    capture(view, argv[2], "controls_paused.png");

    /* A video frame only swaps the batch texture id; the clock-driven bar is
     * repainted on its own cadence. Thirty playing frames must not rebuild the
     * whole list once per frame. */
    {
        int builds;
        int i;
        int played = wn_core_media_play(core, main_node) == 0;
        builds = wn_core_display_builds(core);
        for (i = 0; i < 30; ++i) {
            g_now_us += 16667;
            render(view);
        }
        check("playing frames retarget instead of rebuilding the list",
              played && wn_core_display_builds(core) - builds >= 1 &&
                  wn_core_display_builds(core) - builds <= 7 &&
                  wn_core_media_pause(core, main_node) == 0);
    }

    /* Seeking through the bar: click at 25%, drag to 75%, clamp at both ends. */
    px = main_layout.seek.x + main_layout.seek.w * 0.25f;
    py = main_layout.seek.y;
    check("seek click targets 25%",
          wn_core_pointer_down(core, px, py) == main_node);
    check("seek click uses the real duration",
          position_of(core, main_node) >= 2400000 &&
              position_of(core, main_node) <= 2600000);
    px = main_layout.seek.x + main_layout.seek.w * 0.75f;
    check("seek drag moves the session",
          wn_core_pointer_move(core, px, py) == main_node &&
              position_of(core, main_node) >= 7400000 &&
              position_of(core, main_node) <= 7600000);
    check("seek drag clamps at the start",
          wn_core_pointer_move(core, main_layout.seek.x - 500.0f, py) ==
                  main_node &&
              position_of(core, main_node) == 0);
    check("seek drag clamps at the end",
          wn_core_pointer_move(core, main_layout.seek.x + main_layout.seek.w +
                                          500.0f,
                               py) == main_node &&
              position_of(core, main_node) == 10000000);
    check("seek drag ends on release",
          wn_core_pointer_up(core, main_layout.seek.x +
                                        main_layout.seek.w * 0.5f,
                             py) == main_node);
    render(view);
    check("the release seeks to the released position",
          position_of(core, main_node) >= 4900000 &&
              position_of(core, main_node) <= 5100000);

    /* Mute and volume reflect the real setters. */
    center(&main_layout.mute, &px, &py);
    {
        wn_media_state_info info;
        memset(&info, 0, sizeof(info));
        check("the document starts muted",
              wn_core_media_get_state(core, main_node, &info) == 0 &&
                  info.muted == 1);
        check("mute click unmutes",
              wn_core_pointer_down(core, px, py) == main_node &&
                  wn_core_media_get_state(core, main_node, &info) == 0 &&
                  info.muted == 0);
        wn_core_pointer_up(core, px, py);
        check("second mute click mutes again",
              wn_core_pointer_down(core, px, py) == main_node &&
                  wn_core_media_get_state(core, main_node, &info) == 0 &&
                  info.muted == 1);
        wn_core_pointer_up(core, px, py);
    }
    {
        wn_media_state_info info;
        memset(&info, 0, sizeof(info));
        px = main_layout.volume.x + main_layout.volume.w * 0.25f;
        py = main_layout.volume.y;
        check("volume click sets 25%",
              wn_core_pointer_down(core, px, py) == main_node &&
                  wn_core_media_get_state(core, main_node, &info) == 0 &&
                  near(info.volume, 0.25f, 0.02f));
        check("volume drag reaches 60%",
              wn_core_pointer_move(core, main_layout.volume.x +
                                             main_layout.volume.w * 0.6f,
                                   py) == main_node &&
                  wn_core_media_get_state(core, main_node, &info) == 0 &&
                  near(info.volume, 0.6f, 0.02f));
        check("volume drag clamps at zero",
              wn_core_pointer_move(core, main_layout.volume.x - 100.0f, py) ==
                      main_node &&
                  wn_core_media_get_state(core, main_node, &info) == 0 &&
                  info.volume == 0.0f);
        check("volume drag clamps at one",
              wn_core_pointer_move(core, main_layout.volume.x +
                                             main_layout.volume.w + 100.0f,
                                   py) == main_node &&
                  wn_core_media_get_state(core, main_node, &info) == 0 &&
                  info.volume == 1.0f);
        check("volume release ends the drag",
              wn_core_pointer_up(core, main_layout.volume.x +
                                        main_layout.volume.w * 0.5f,
                                 py) == main_node);
    }

    /* Keyboard: Space on the focused video, not while another input wins. */
    {
        int changed = 0;
        check("control press gives the video media focus",
              wn_media_controls_focused(core) == main_node);
        check("Space starts playback",
              wn_core_media_key(core, WN_KEY_SPACE, 0u, &changed) == main_node &&
                  changed == 1 &&
                  state_of(core, main_node) == WN_MEDIA_STATE_PLAYING);
        changed = 0;
        check("Space pauses again",
              wn_core_media_key(core, WN_KEY_SPACE, 0u, &changed) == main_node &&
                  changed == 1 &&
                  state_of(core, main_node) == WN_MEDIA_STATE_PAUSED);
        changed = 0;
        check("Space with a modifier is ignored",
              wn_core_media_key(core, WN_KEY_SPACE, 1u, &changed) == -1);
        wn_media_controls_blur(core);
        changed = 0;
        check("Space without media focus is ignored",
              wn_core_media_key(core, WN_KEY_SPACE, 0u, &changed) == -1);
        check("focus blur cleared the video focus",
              wn_media_controls_focused(core) < 0);
    }

    /* Clicking the frame is not a control event and must not seek. */
    {
        int64_t before = position_of(core, main_node);
        check("a click above the bar is not a control event",
              wn_core_pointer_down(core, 20.0f, 20.0f) == -1);
        check("a frame click does not move the position",
              position_of(core, main_node) == before);
        (void)wn_core_pointer_up(core, 20.0f, 20.0f);
    }

    /* Closing returns to IDLE: the bar is disabled and Space does nothing. */
    wn_core_media_close(core, main_node);
    check("close returns the video to IDLE",
          state_of(core, main_node) == WN_MEDIA_STATE_IDLE);
    check("closed video keeps a disabled bar",
          wn_media_controls_resolve(core, main_node, &main_layout) == 0 &&
              main_layout.visible && !main_layout.enabled);
    {
        int changed = 0;
        center(&main_layout.play, &px, &py);
        (void)wn_core_pointer_down(core, px, py);
        (void)wn_core_pointer_up(core, px, py);
        check("Space on a closed video is a no-op",
              wn_core_media_key(core, WN_KEY_SPACE, 0u, &changed) == main_node &&
                  changed == 0 &&
                  state_of(core, main_node) == WN_MEDIA_STATE_IDLE);
    }

    wn_view_destroy(view);
    check("view destroy releases every decoded frame",
          wn_media_test_live_frames() == 0);

    if (failures != 0) {
        printf("media_controls_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_controls_test: PASS (%d checks)\n", checks);
    return 0;
}
