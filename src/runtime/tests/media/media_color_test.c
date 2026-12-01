/*
 * media_color_test.c - E5c YUV plane upload and color matrix contract.
 *
 * Uses the synthetic provider (media_test) to emit NV12 and P010 frames with
 * known color bars, renders them through the real D3D11 offscreen sink, and
 * writes one PNG per (format, matrix, range, rotation) case. The companion
 * verify_media_color.py checks the decoded RGB against the source bars and
 * proves that the two-plane ring is reused.
 *
 * The test is deterministic: a fake clock pins the first frame and the
 * provider is compiled in (never part of the product).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_view.h"
#include "media/media_test.h"

#define COLOR_NODE 1
#define COLOR_NODES_COUNT 2u
#define COLOR_NODES_OFFSET ((WN_BLOB_HEADER_SIZE + 4u * (uint32_t)sizeof(WnBlobSection) + 7u) & ~7u)
#define COLOR_NAMES_OFFSET (COLOR_NODES_OFFSET + COLOR_NODES_COUNT * (uint32_t)sizeof(WnBlobNode))
#define COLOR_STRINGS_OFFSET (COLOR_NAMES_OFFSET + COLOR_NODES_COUNT * 4u)
#define COLOR_STRINGS_SIZE 2u
#define COLOR_MEDIA_OFFSET \
    ((COLOR_STRINGS_OFFSET + COLOR_STRINGS_SIZE + 7u) & ~7u)
#define COLOR_BLOB_SIZE (COLOR_MEDIA_OFFSET + 16u)

typedef struct {
    const char *name;
    uint32_t format;
    uint32_t matrix;
    uint32_t range;
    uint32_t rotation;
} ColorCase;

static const ColorCase g_cases[] = {
    { "nv12_bt709_limited", WN_PIXEL_NV12, WN_MATRIX_BT709, WN_RANGE_LIMITED,
      0 },
    { "nv12_bt709_full", WN_PIXEL_NV12, WN_MATRIX_BT709, WN_RANGE_FULL, 0 },
    { "nv12_bt601_limited", WN_PIXEL_NV12, WN_MATRIX_BT601, WN_RANGE_LIMITED,
      0 },
    { "nv12_bt2020_limited", WN_PIXEL_NV12, WN_MATRIX_BT2020_NCL,
      WN_RANGE_LIMITED, 0 },
    { "p010_bt709_limited", WN_PIXEL_P010, WN_MATRIX_BT709, WN_RANGE_LIMITED,
      0 },
    { "p010_bt709_full", WN_PIXEL_P010, WN_MATRIX_BT709, WN_RANGE_FULL, 0 },
    { "p010_bt601_limited", WN_PIXEL_P010, WN_MATRIX_BT601, WN_RANGE_LIMITED,
      0 },
    { "nv12_rot90_limited", WN_PIXEL_NV12, WN_MATRIX_BT709, WN_RANGE_LIMITED,
      90 },
    { "nv12_rot180_limited", WN_PIXEL_NV12, WN_MATRIX_BT709, WN_RANGE_LIMITED,
      180 },
    { "nv12_rot270_limited", WN_PIXEL_NV12, WN_MATRIX_BT709, WN_RANGE_LIMITED,
      270 }
};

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
    wn_blob_header_identity(header);
    header->section_count = 4;
    header->file_size = COLOR_BLOB_SIZE;
    header->node_count = COLOR_NODES_COUNT;
    header->viewport_width = 400;
    header->viewport_height = 640;
    sections = (WnBlobSection *)(data + WN_BLOB_HEADER_SIZE);
    sections[0].id = WN_BLOB_SECTION_NODES;
    sections[0].offset = COLOR_NODES_OFFSET;
    sections[0].size = COLOR_NODES_COUNT * (uint32_t)sizeof(WnBlobNode);
    sections[1].id = WN_BLOB_SECTION_NAMES;
    sections[1].offset = COLOR_NAMES_OFFSET;
    sections[1].size = COLOR_NODES_COUNT * 4u;
    sections[2].id = WN_BLOB_SECTION_STRINGS;
    sections[2].offset = COLOR_STRINGS_OFFSET;
    sections[2].size = COLOR_STRINGS_SIZE;
    sections[3].id = WN_BLOB_SECTION_MEDIA;
    sections[3].offset = COLOR_MEDIA_OFFSET;
    sections[3].size = (uint32_t)sizeof(WnBlobMediaRecord);
    nodes = (WnBlobNode *)(data + COLOR_NODES_OFFSET);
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
    names = (uint32_t *)(data + COLOR_NAMES_OFFSET);
    names[0] = 0;
    names[1] = 0;
    data[COLOR_STRINGS_OFFSET] = '\0';
    data[COLOR_STRINGS_OFFSET + 1] = '\0';
    media = (WnBlobMediaRecord *)(data + COLOR_MEDIA_OFFSET);
    media->node = COLOR_NODE;
    media->src = 0;
    media->poster = 0;
    media->flags = 0;
    media->preload = WN_MEDIA_PRELOAD_NONE;
    return wn_document_load_blob_memory(data, COLOR_BLOB_SIZE);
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
    snprintf(path, sizeof(path), "%s/color_%s.png", dir, name);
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

static int sink_stats(wn_core *core, wn_media_upload_stats *out)
{
    if (core->media_sink == NULL || core->media_sink->stats == NULL) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    core->media_sink->stats(core->media_sink_context, out);
    return 1;
}

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    wn_view *view;
    wn_node_id node;
    int index;
    size_t c;
    int ok = 1;

    if (argc < 2) {
        fprintf(stderr, "usage: media_color_test <out-dir>\n");
        return 2;
    }
    g_now_us = 0;
    document = build_player_blob();
    check("player blob builds", document != NULL);
    if (document == NULL) {
        printf("media_color_test: FAIL (load)\n");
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
        printf("media_color_test: FAIL (view)\n");
        return 1;
    }
    check("view loads", wn_view_load(view, "", NULL, NULL) == WN_OK);
    wn_view_set_media_clock(view, fake_now, NULL);
    node = wn_view_handle(view, COLOR_NODE);
    index = wn_view_resolve_handle(view, node);
    check("player node resolves", index >= 0);
    check("host binds the synthetic source",
          wn_view_media_set_source(view, node, "synthetic-color.mp4") == WN_OK);
    check("media_test provider registers",
          wn_view_register_media_provider(view, wn_media_test_ops(), NULL,
                                          100) == WN_OK);

    for (c = 0; c < sizeof(g_cases) / sizeof(g_cases[0]); ++c) {
        const ColorCase *item = &g_cases[c];
        wn_media_upload_stats before;
        wn_media_upload_stats after;
        uint32_t color = WN_MEDIA_COLOR(item->matrix, item->range,
                                        WN_PRIMARIES_BT709, WN_TRANSFER_SDR);
        char label[128];
        int planes = (item->format == WN_PIXEL_NV12 ||
                      item->format == WN_PIXEL_P010)
                         ? 2
                         : 1;
        uint32_t want_created = (uint32_t)(4 * planes);
        uint32_t want_w = (item->rotation == 90 || item->rotation == 270)
                              ? WN_MEDIA_TEST_HEIGHT
                              : WN_MEDIA_TEST_WIDTH;
        uint32_t want_h = (item->rotation == 90 || item->rotation == 270)
                              ? WN_MEDIA_TEST_WIDTH
                              : WN_MEDIA_TEST_HEIGHT;

        wn_media_test_set_pixel_format(item->format);
        wn_media_test_set_color(color);
        wn_media_test_set_rotation(item->rotation);
        sink_stats(core, &before);
        g_now_us = 0;
        snprintf(label, sizeof(label), "%s open", item->name);
        check(label, wn_view_media_open(view, node) == WN_OK);
        check("play requested", wn_view_media_play(view, node) == WN_OK);
        render(view);
        snprintf(label, sizeof(label), "%s frame uploaded", item->name);
        check(label, core->media[index].frame_texture != 0 &&
                         core->media[index].frame_format == item->format);
        snprintf(label, sizeof(label), "%s rotation reaches the core",
                 item->name);
        check(label, core->media[index].frame_rotation == item->rotation);
        snprintf(label, sizeof(label), "%s display size", item->name);
        check(label, core->media[index].frame_width == (int)want_w &&
                         core->media[index].frame_height == (int)want_h);
        sink_stats(core, &after);
        snprintf(label, sizeof(label), "%s two-plane ring is reused",
                 item->name);
        check(label,
              after.uploads - before.uploads >= 1 &&
                  after.imports == before.imports &&
                  (after.textures_created - before.textures_created == 0 ||
                   after.textures_created - before.textures_created ==
                       want_created));
        if (!capture(view, argv[1], item->name)) {
            ok = 0;
        }
        wn_core_media_close(core, index);
        snprintf(label, sizeof(label), "%s session releases frames",
                 item->name);
        check(label, wn_media_test_live_frames() == 0);
    }

    wn_view_destroy(view);
    wn_core_destroy(core);
    if (failures != 0 || !ok) {
        printf("media_color_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_color_test: PASS (%d checks)\n", checks);
    return 0;
}
