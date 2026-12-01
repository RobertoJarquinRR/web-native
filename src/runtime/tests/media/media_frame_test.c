/*
 * media_frame_test.c - offscreen RGBA frame path with the synthetic provider.
 *
 * Drives the real D3D11 renderer: poster/placeholder (no provider) -> first
 * decoded frame -> seek frame -> paused frame. The PNGs are checked by
 * verify_media_frames.py for color bars, frame-index bits, the moving marker
 * and object-fit fill/contain/cover geometry. Also asserts the display list
 * carries three video batches and no fake image-node reuse.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_view.h"
#include "media/media_test.h"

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

static int write_text(const char *path, const char *text)
{
    FILE *file = fopen(path, "wb");
    size_t length = strlen(text);
    if (file == NULL) {
        return 0;
    }
    if (fwrite(text, 1, length, file) != length) {
        fclose(file);
        return 0;
    }
    fclose(file);
    return 1;
}

static int subtitle_is(wn_core *core, int node, const char *expected)
{
    const char *text = NULL;
    uint32_t length = 0;
    size_t want = strlen(expected);
    if (!wn_core_media_subtitle_text(core, node, &text, &length)) {
        return 0;
    }
    return length == want && text != NULL && memcmp(text, expected, want) == 0;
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

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    wn_view *view;
    wn_node_id poster, placeholder, contain, cover;
    int placeholder_index;
    const wn_display_list *list;
    int i;
    int video_batches;
    int all_textured;

    if (argc < 3) {
        fprintf(stderr, "usage: media_frame_test <media.wnui> <out-dir>\n");
        return 2;
    }
    checks = 0;
    failures = 0;
    g_now_us = 0;

    document = wn_document_load_blob(argv[1]);
    check("v7 fixture loads", document != NULL);
    if (document == NULL) {
        printf("media_frame_test: FAIL (%s)\n",
               wn_last_error() != NULL ? wn_last_error() : "load");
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
        printf("media_frame_test: FAIL (view)\n");
        return 1;
    }
    check("view loads", wn_view_load(view, "", NULL, NULL) == WN_OK);
    wn_view_set_media_clock(view, fake_now, NULL);

    poster = wn_view_find(view, "body.root/video#poster");
    placeholder = wn_view_find(view, "body.root/video#placeholder");
    contain = wn_view_find(view, "body.root/video#contain");
    cover = wn_view_find(view, "body.root/video#cover");
    check("fixture nodes resolve",
          poster != WN_NODE_INVALID && placeholder != WN_NODE_INVALID &&
              contain != WN_NODE_INVALID && cover != WN_NODE_INVALID);
    placeholder_index = wn_view_resolve_handle(view, placeholder);
    check("placeholder index resolves", placeholder_index >= 0);

    /* No provider: verify_media.py's poster/placeholder gate still applies.
     * The first render also exercises the preload auto-open error path. */
    render(view);
    capture(view, argv[2], "frame_poster.png");
    list = wn_core_display_list(core);
    check("no provider emits no video batch", list->video_batch_count == 0);

    check("media_test provider registers",
          wn_view_register_media_provider(view, wn_media_test_ops(), NULL,
                                          100) == WN_OK);
    check("open placeholder/contain/cover",
          wn_view_media_open(view, placeholder) == WN_OK &&
              wn_view_media_open(view, contain) == WN_OK &&
              wn_view_media_open(view, cover) == WN_OK);
    check("play placeholder/contain/cover",
          wn_view_media_play(view, placeholder) == WN_OK &&
              wn_view_media_play(view, contain) == WN_OK &&
              wn_view_media_play(view, cover) == WN_OK);

    /* Frame 0: clock at zero, one render uploads and paints it. */
    g_now_us = 0;
    render(view);
    list = wn_core_display_list(core);
    video_batches = list->video_batch_count;
    all_textured = 1;
    for (i = 0; i < video_batches; ++i) {
        if (list->video_batches[i].texture == 0 ||
            list->video_batches[i].count != 6) {
            all_textured = 0;
        }
    }
    check("three video batches with real textures",
          video_batches == 3 && all_textured);
    check("the frame uses the video batch, not the poster image",
          list->image_batch_count == 1 /* only the untouched poster node */);
    check("the first frame is 320x180",
          core->media[placeholder_index].frame_width == WN_MEDIA_TEST_WIDTH &&
              core->media[placeholder_index].frame_height == WN_MEDIA_TEST_HEIGHT);
    check("the first frame is frame 0",
          core->media[placeholder_index].frame_pts_us == 0 &&
              core->media[placeholder_index].first_frame_seen);
    capture(view, argv[2], "frame_first.png");

    /* Seek to 5 s: the presented frame is the first one at/after the target. */
    check("seek placeholder/contain/cover",
          wn_view_media_seek(view, placeholder, 5000000) == WN_OK &&
              wn_view_media_seek(view, contain, 5000000) == WN_OK &&
              wn_view_media_seek(view, cover, 5000000) == WN_OK);
    render(view);
    check("the seek frame is at/after 5 s",
          core->media[placeholder_index].frame_pts_us >= 5000000 &&
              core->media[placeholder_index].frame_pts_us < 5100000);
    capture(view, argv[2], "frame_seek.png");

    /* Pause freezes the same frame and keeps the texture. */
    check("pause placeholder/contain/cover",
          wn_view_media_pause(view, placeholder) == WN_OK &&
              wn_view_media_pause(view, contain) == WN_OK &&
              wn_view_media_pause(view, cover) == WN_OK);
    {
        int64_t pts = core->media[placeholder_index].frame_pts_us;
        uint64_t texture = core->media[placeholder_index].frame_texture;
        g_now_us += 1000000;
        render(view);
        check("pause keeps the frame and the texture",
              core->media[placeholder_index].frame_pts_us == pts &&
                  core->media[placeholder_index].frame_texture == texture);
        capture(view, argv[2], "frame_paused.png");
    }

    /* E7b host-added subtitle sidecars on the untouched #auto node. The frame
     * path is already covered above; here the cue box, the composed text and
     * the pointer behaviour are checked, and the video-only renders must stay
     * byte-identical when no track is added. #auto has no CSS size, so its box
     * is the provider intrinsic size and is read from the layout rect. */
    {
        wn_node_id auto_node = wn_view_find(view, "body.root/video#auto");
        int auto_index = auto_node != WN_NODE_INVALID
                             ? wn_view_resolve_handle(view, auto_node)
                             : -1;
        char short_path[1024];
        char wrap_path[1024];
        char overlap_path[1024];
        char bad_path[1024];
        char geometry_path[1024];
        const char *short_srt =
            "1\n00:00:00,000 --> 00:00:03,000\nHello\n\n"
            "2\n00:00:05,000 --> 00:00:07,000\nLater\n";
        const char *wrap_srt =
            "1\n00:00:00,000 --> 00:00:10,000\n"
            "The quick brown fox jumps over the lazy dog and keeps running "
            "past the end of this very long subtitle line\n";
        const char *overlap_srt =
            "1\n00:00:00,000 --> 00:00:10,000\nFirst cue\n\n"
            "2\n00:00:00,000 --> 00:00:10,000\nSecond cue\n";
        int64_t base_us = g_now_us;
        int baseline_glyphs;
        int baseline_overlay_vertices;
        int before_hit;
        wn_rect rect;
        float probe_x;
        float probe_y;

        snprintf(short_path, sizeof(short_path), "%s/subtitle_short.srt",
                 argv[2]);
        snprintf(wrap_path, sizeof(wrap_path), "%s/subtitle_wrap.srt", argv[2]);
        snprintf(overlap_path, sizeof(overlap_path),
                 "%s/subtitle_overlap.srt", argv[2]);
        snprintf(bad_path, sizeof(bad_path), "%s/subtitle_bad.srt", argv[2]);
        snprintf(geometry_path, sizeof(geometry_path),
                 "%s/frame_subtitle_geometry.txt", argv[2]);

        check("subtitle fixture node resolves", auto_index >= 0);
        check("write subtitle fixtures",
              write_text(short_path, short_srt) &&
                  write_text(wrap_path, wrap_srt) &&
                  write_text(overlap_path, overlap_srt) &&
                  write_text(bad_path, "not a subtitle file\n"));
        check("open/play the subtitle node",
              wn_view_media_open(view, auto_node) == WN_OK &&
                  wn_view_media_play(view, auto_node) == WN_OK);

        /* Baseline: the same frame with no track selected. The first render
         * also applies the provider intrinsic size, so the layout rect is read
         * after it (the node has no declared width/height). */
        render(view);
        rect = core->rects[auto_index];
        probe_x = rect.x + rect.w * 0.5f;
        probe_y = rect.y + rect.h - 30.0f;
        check("the subtitle fixture box has a size",
              rect.w > 40.0f && rect.h > 40.0f);
        {
            FILE *geometry = fopen(geometry_path, "wb");
            int wrote = geometry != NULL &&
                        fprintf(geometry, "%.2f %.2f %.2f %.2f\n",
                                (double)rect.x, (double)rect.y,
                                (double)rect.w, (double)rect.h) > 0;
            if (geometry != NULL) {
                fclose(geometry);
            }
            check("write the fixture box for the pixel gate", wrote);
        }
        list = wn_core_display_list(core);
        baseline_glyphs = list->glyph_vertex_count;
        baseline_overlay_vertices = 0;
        for (i = 0; i < list->overlay_batch_count; ++i) {
            baseline_overlay_vertices += list->overlay_batches[i].count;
        }
        before_hit = wn_core_node_at(core, probe_x, probe_y);
        check("no track leaves the media node untouched",
              wn_view_media_subtitle_count(view, auto_node) == 0 &&
                  !wn_core_media_subtitle_text(core, auto_index, NULL, NULL));
        capture(view, argv[2], "frame_subtitle_off.png");

        check("add a default sidecar",
              wn_view_media_add_subtitle(view, auto_node, short_path, "en",
                                         "English", 1) == WN_OK);
        check("sidecar count/selection",
              wn_view_media_subtitle_count(view, auto_node) == 1 &&
                  wn_view_media_subtitle_selected(view, auto_node) == 0);
        check("a later sidecar keeps the explicit selection",
              wn_view_media_add_subtitle(view, auto_node, wrap_path, "en",
                                         "Long", 0) == WN_OK &&
                  wn_view_media_subtitle_count(view, auto_node) == 2 &&
                  wn_view_media_subtitle_selected(view, auto_node) == 0);
        check("missing/unparsable sidecars are typed",
              wn_view_media_add_subtitle(view, auto_node,
                                         "subtitle_missing.srt", NULL, NULL,
                                         0) == WN_ERR_IO &&
                  wn_view_media_add_subtitle(view, auto_node, "", NULL, NULL,
                                             0) == WN_ERR_INVALID_ARGUMENT &&
                  wn_view_media_add_subtitle(view, auto_node, bad_path, NULL,
                                             NULL, 0) == WN_ERR_PARSE);
        check("clear drops both sidecars",
              wn_view_media_clear_subtitles(view, auto_node) == WN_OK &&
                  wn_view_media_subtitle_count(view, auto_node) == 0 &&
                  wn_view_media_subtitle_selected(view, auto_node) == -1);
        check("re-add the short sidecar",
              wn_view_media_add_subtitle(view, auto_node, short_path, "en",
                                         "English", 1) == WN_OK);

        render(view);
        list = wn_core_display_list(core);
        {
            int overlay_vertices = 0;
            for (i = 0; i < list->overlay_batch_count; ++i) {
                overlay_vertices += list->overlay_batches[i].count;
            }
            check("active cue is composed for paint",
                  subtitle_is(core, auto_index, "Hello"));
            check("cue adds glyphs",
                  list->glyph_vertex_count > baseline_glyphs);
            /* The box is one six-vertex quad in the overlay solid stream. */
            check("cue adds the overlay box quad",
                  overlay_vertices == baseline_overlay_vertices + 6);
        }
        check("the subtitle does not take the pointer",
              wn_core_node_at(core, probe_x, probe_y) == before_hit &&
                  wn_core_node_at(core, probe_x, probe_y) == auto_index &&
                  wn_core_hit_test(core, probe_x, probe_y) == -1);
        capture(view, argv[2], "frame_subtitle.png");

        /* Off restores the exact video-only list. */
        check("select -1 turns the overlay off",
              wn_view_media_select_subtitle(view, auto_node, -1) == WN_OK &&
                  wn_view_media_subtitle_selected(view, auto_node) == -1);
        render(view);
        list = wn_core_display_list(core);
        {
            int overlay_vertices = 0;
            for (i = 0; i < list->overlay_batch_count; ++i) {
                overlay_vertices += list->overlay_batches[i].count;
            }
            check("off restores the video-only list",
                  list->glyph_vertex_count == baseline_glyphs &&
                      overlay_vertices == baseline_overlay_vertices &&
                      !wn_core_media_subtitle_text(core, auto_index, NULL,
                                                   NULL));
        }

        /* Delay: +5 s moves the second cue from 5..7 s to 10..12 s. The
         * parser is never rewritten; the lookup applies position - delay. */
        check("select back on and delay +5 s",
              wn_view_media_select_subtitle(view, auto_node, 0) == WN_OK &&
                  wn_view_media_set_subtitle_delay(view, auto_node, 5000) ==
                      WN_OK);
        render(view);
        check("a delayed cue is not visible early",
              !wn_core_media_subtitle_text(core, auto_index, NULL, NULL));
        g_now_us = base_us + 5000000;   /* clock 6 s = position 5 s */
        render(view);
        /* +5 s at position 5 s -> effective 0 s, so the first cue is the one
         * that would have played at the start. */
        check("a delayed cue resolves the earlier cue",
              subtitle_is(core, auto_index, "Hello"));
        check("a larger delay hides everything",
              wn_view_media_set_subtitle_delay(view, auto_node, 6000) ==
                      WN_OK &&
                  (render(view),
                   !wn_core_media_subtitle_text(core, auto_index, NULL, NULL)));
        check("negative delay advances past the cue",
              wn_view_media_set_subtitle_delay(view, auto_node, -5000) ==
                      WN_OK &&
                  (render(view),
                   !wn_core_media_subtitle_text(core, auto_index, NULL,
                                                NULL)));
        check("delay back to zero",
              wn_view_media_set_subtitle_delay(view, auto_node, 0) == WN_OK);
        render(view);
        check("cue visible again with no delay",
              subtitle_is(core, auto_index, "Later"));

        /* Long text: the box is capped by the content width and wraps. */
        check("add the wrapping sidecar",
              wn_view_media_add_subtitle(view, auto_node, wrap_path, "en",
                                         "Long", 0) == WN_OK);
        check("select the wrapping sidecar",
              wn_view_media_subtitle_count(view, auto_node) == 2 &&
                  wn_view_media_select_subtitle(view, auto_node, 1) == WN_OK);
        render(view);
        list = wn_core_display_list(core);
        check("long cue is composed unmodified",
              subtitle_is(core, auto_index,
                          "The quick brown fox jumps over the lazy dog and "
                          "keeps running past the end of this very long "
                          "subtitle line"));
        check("long cue wraps into more glyphs",
              list->glyph_vertex_count > baseline_glyphs * 2);
        capture(view, argv[2], "frame_subtitle_wrap.png");

        /* Two cues active at once: both are composed, one paragraph each. */
        check("add the overlapping sidecar",
              wn_view_media_add_subtitle(view, auto_node, overlap_path, "en",
                                         "Overlap", 0) == WN_OK);
        check("select the overlapping sidecar",
              wn_view_media_subtitle_count(view, auto_node) == 3 &&
                  wn_view_media_select_subtitle(view, auto_node, 2) == WN_OK);
        render(view);
        check("both overlapping cues are composed",
              subtitle_is(core, auto_index, "First cue\nSecond cue"));
        capture(view, argv[2], "frame_subtitle_overlap.png");

        /* Removing every track returns to the video-only list. */
        check("clear every sidecar",
              wn_view_media_clear_subtitles(view, auto_node) == WN_OK &&
                  wn_view_media_subtitle_count(view, auto_node) == 0);
        render(view);
        list = wn_core_display_list(core);
        check("clearing restores the video-only list",
              list->glyph_vertex_count == baseline_glyphs &&
                  !wn_core_media_subtitle_text(core, auto_index, NULL, NULL));

        remove(short_path);
        remove(wrap_path);
        remove(overlap_path);
        remove(bad_path);
    }

    /* Document replacement: every session is closed, every frame buffer and
     * texture released, and the new display list has no video batch. */
    {
        int replaced = wn_view_replace_document(
                           view, (wn_document *)wn_document_builtin()) == 0;
        check("document replacement succeeds", replaced);
        check("replacement closes every session and drops frames",
              wn_media_test_live_frames() == 0);
        if (replaced) {
            list = wn_core_display_list(wn_view_core(view));
            check("replacement rebuilds with no video batch",
                  list != NULL && list->video_batch_count == 0);
        }
        wn_view_destroy(view);
        if (!replaced) {
            wn_core_destroy(core);
        }
    }
    check("no frame buffer leaks after destroy",
          wn_media_test_live_frames() == 0);

    if (failures != 0) {
        printf("media_frame_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_frame_test: PASS (%d checks)\n", checks);
    return 0;
}
