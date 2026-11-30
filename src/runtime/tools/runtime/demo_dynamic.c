/*
 * demo_dynamic.c - the 11-stage dynamic UI demo (--dynamic).
 *
 * Mutates the document through the core API and records geometry, image cache
 * and display-list counts per stage.
 */
#include "tools/runtime/runtime_private.h"

#include <string.h>

static int dynamic_rect_json(FILE *f, int node)
{
    const wn_rect *rects;
    wn_rect r;
    int hit = -1;
    int alive;
    if (g_core == NULL || node < 0) {
        fputs("null", f);
        return -1;
    }
    alive = wn_core_node_is_alive(g_core, node);
    rects = wn_core_rects(g_core, NULL);
    r = rects[node];
    if (alive && wn_core_node_is_visible(g_core, node) && r.w > 0.0f && r.h > 0.0f) {
        hit = wn_core_hit_test(g_core, r.x + r.w * 0.5f, r.y + r.h * 0.5f);
    }
    fprintf(f, "{\"id\":%d,\"alive\":%d,\"visible\":%d,"
               "\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f,\"hit\":%d}",
            node, alive, wn_core_node_is_visible(g_core, node),
            r.x, r.y, r.w, r.h, hit);
    return alive;
}

static int dynamic_stage(FILE *report, const char *prefix, int stage,
                         const char *action, int card0, int card1, int clone)
{
    char path[MAX_PATH];
    wchar_t wide[MAX_PATH];
    double layout_ms = 0.0;
    double frame_ms = 0.0;
    int node_count;
    int image_cache = -1;

    snprintf(path, sizeof(path), "%s_%02d.png", prefix, stage);
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    if (r2_render_core_png(400, 300, wide, &layout_ms, &frame_ms) != 0) {
        fprintf(stderr, "error: dynamic stage %d render failed\n", stage);
        return 1;
    }
    image_cache = g_last_image_cache;
    node_count = wn_core_live_node_count(g_core);
    printf("dynamic: stage=%d action=%s live=%d vertices=%d glyphs=%d images=%d "
           "cache=%d layout=%.3fms frame=%.3fms\n",
           stage, action, node_count, g_vertex_count, g_glyph_vertex_count,
           g_image_vertex_count, image_cache, layout_ms, frame_ms);
    fflush(stdout);

    fprintf(report, "%s{\"stage\":%d,\"action\":\"%s\",\"live\":%d,"
                    "\"vertices\":%d,\"glyphs\":%d,\"image_vertices\":%d,"
                    "\"image_cache\":%d,\"layout_ms\":%.3f,\"frame_ms\":%.3f,",
            stage == 0 ? "" : ",\n    ", stage, action, node_count,
            g_vertex_count, g_glyph_vertex_count, g_image_vertex_count,
            image_cache, layout_ms, frame_ms);
    fputs("\"card0\":", report);
    dynamic_rect_json(report, card0);
    fputs(",\"card1\":", report);
    dynamic_rect_json(report, card1);
    fputs(",\"clone\":", report);
    if (clone >= 0 && wn_core_node_is_alive(g_core, clone)) {
        dynamic_rect_json(report, clone);
    } else {
        fputs("null", report);
    }
    fputs(",\"card0_image\":", report);
    {
        const char *src = NULL;
        if (card0 >= 0 && wn_core_node_is_alive(g_core, card0)) {
            int image = wn_core_node_first_child(g_core, card0);
            src = wn_core_node_image_src(g_core, image);
        }
        if (src != NULL) {
            r2_json_escape(report, src);
        } else {
            fputs("null", report);
        }
    }
    fputs(",\"clone_image\":", report);
    if (clone >= 0 && wn_core_node_is_alive(g_core, clone)) {
        int image = wn_core_node_first_child(g_core, clone);
        const char *src = wn_core_node_image_src(g_core, image);
        if (src != NULL) {
            r2_json_escape(report, src);
        } else {
            fputs("null", report);
        }
    } else {
        fputs("null", report);
    }
    fputc('}', report);
    return 0;
}

int r2_run_dynamic(const char *prefix)
{
    FILE *report = NULL;
    char report_path[MAX_PATH];
    int cards;
    int card0;
    int card1;
    int image0;
    int label0;
    int text0;
    int clone = -1;
    int clone_image;
    int clone_label;
    int clone_text;
    int rc = 1;

    if (g_core == NULL || prefix == NULL || prefix[0] == '\0') {
        fprintf(stderr, "error: --dynamic needs an output prefix\n");
        return 1;
    }
    cards = wn_core_find_node(g_core, "body.root/div.cards");
    if (cards < 0) {
        cards = wn_core_find_node(g_core, "div.cards");
    }
    if (cards < 0) {
        fprintf(stderr, "error: --dynamic fixture has no div.cards\n");
        return 1;
    }
    card0 = wn_core_node_first_child(g_core, cards);
    card1 = card0 >= 0 ? wn_core_node_next_sibling(g_core, card0) : -1;
    image0 = card0 >= 0 ? wn_core_node_first_child(g_core, card0) : -1;
    label0 = image0 >= 0 ? wn_core_node_next_sibling(g_core, image0) : -1;
    text0 = label0 >= 0 ? wn_core_node_first_child(g_core, label0) : -1;
    if (card1 < 0 || text0 < 0) {
        fprintf(stderr, "error: --dynamic fixture is not the expected two-card page\n");
        return 1;
    }

    snprintf(report_path, sizeof(report_path), "%s_report.json", prefix);
    report = fopen(report_path, "wb");
    if (report == NULL) {
        fprintf(stderr, "error: cannot create %s\n", report_path);
        return 1;
    }
    fprintf(report, "{\n  \"fixture\": \"tests/dynamic/page\",\n  "
                    "\"viewport\": {\"width\": 400, \"height\": 300},\n  "
                    "\"cards\": %d, \"card0\": %d, \"card1\": %d,\n  "
                    "\"stages\": [\n    ", cards, card0, card1);

    if (dynamic_stage(report, prefix, 0, "initial", card0, card1, clone) != 0) goto done;
    if (wn_core_set_visible(g_core, card0, 0) != 0) goto done;
    if (dynamic_stage(report, prefix, 1, "hide card0", card0, card1, clone) != 0) goto done;
    if (wn_core_set_visible(g_core, card0, 1) != 0) goto done;
    if (dynamic_stage(report, prefix, 2, "show card0", card0, card1, clone) != 0) goto done;

    clone = wn_core_clone(g_core, card0, cards);
    if (clone < 0) {
        fprintf(stderr, "error: clone failed\n");
        goto done;
    }
    clone_image = wn_core_node_first_child(g_core, clone);
    clone_label = wn_core_node_next_sibling(g_core, clone_image);
    clone_text = wn_core_node_first_child(g_core, clone_label);
    if (dynamic_stage(report, prefix, 3, "clone card0", card0, card1, clone) != 0) goto done;

    if (wn_core_set_image(g_core, clone_image, "images/b.png") != 0) {
        fprintf(stderr, "error: set_image(clone) failed\n");
        goto done;
    }
    if (dynamic_stage(report, prefix, 4, "set_image clone b", card0, card1, clone) != 0) goto done;

    if (wn_core_set_text(g_core, clone_text, "Beta") != 0) {
        fprintf(stderr, "error: set_text(clone) failed\n");
        goto done;
    }
    if (dynamic_stage(report, prefix, 5, "set_text clone Beta", card0, card1, clone) != 0) goto done;

    if (wn_core_remove(g_core, clone) != 0) {
        fprintf(stderr, "error: remove(clone) failed\n");
        goto done;
    }
    if (dynamic_stage(report, prefix, 6, "remove clone", card0, card1, -1) != 0) goto done;
    clone = -1;

    if (wn_core_append(g_core, cards, card1) != 0) {
        fprintf(stderr, "error: append(card1) failed\n");
        goto done;
    }
    if (dynamic_stage(report, prefix, 7, "append card1 last", card0, card1, clone) != 0) goto done;

    if (wn_core_set_image(g_core, image0, "images/b.png") != 0) {
        fprintf(stderr, "error: set_image(card0) failed\n");
        goto done;
    }
    if (dynamic_stage(report, prefix, 8, "set_image card0 b", card0, card1, clone) != 0) goto done;
    if (wn_core_set_image(g_core, image0, "images/a.png") != 0) {
        fprintf(stderr, "error: set_image(card0 a) failed\n");
        goto done;
    }
    if (dynamic_stage(report, prefix, 9, "set_image card0 a", card0, card1, clone) != 0) goto done;

    if (wn_core_set_text(g_core, text0, "\xce\xa9") == 0) {
        printf("dynamic: set_text(Omega) -> shaped at runtime\n");
    } else {
        fprintf(stderr, "error: set_text(Omega) was rejected\n");
        goto done;
    }
    if (wn_core_clear_children(g_core, cards) != 0) {
        fprintf(stderr, "error: clear_children(cards) failed\n");
        goto done;
    }
    if (dynamic_stage(report, prefix, 10, "clear cards", card0, card1, clone) != 0) goto done;

    fprintf(report, "\n  ]\n}\n");
    rc = 0;

done:
    if (!rc) {
        fclose(report);
        report = NULL;
    } else if (report != NULL) {
        fprintf(report, "\n  ]\n}\n");
        fclose(report);
    }
    r2_core_view_close();
    return rc;
}
