/*
 * layout_minmax_test.c - blob v9 min/max box constraints.
 *
 * The document is built in memory (no HTML/CSS, no GPU). It locks the rules
 * the conformance corpus cannot isolate individually:
 *   - min wins over max when both are declared and min > max;
 *   - a percentage resolves against the containing block content box (root
 *     padding removed), for width and height;
 *   - em/rem/vh/vw resolve against the same bases the cascade uses (node
 *     font-size, root font-size, viewport);
 *   - a child min-width larger than its containing block overflows it: the
 *     containing block itself is never clamped.
 *
 *   layout_minmax_test.exe
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "document/wn_blob.h"
#include "document/wn_document_format.h"
#include "wn_core.h"

static int checks = 0;
static int failures = 0;

static int check(const char *label, int ok, const char *detail)
{
    checks += 1;
    if (!ok) {
        failures += 1;
    }
    printf("  %s %s%s%s\n", ok ? "[ok]" : "[FAIL]", label,
           detail != NULL ? " - " : "", detail != NULL ? detail : "");
    return ok;
}

static uint32_t align_up8(uint32_t value)
{
    return (value + 7u) & ~7u;
}

static void box_value(WnBlobBoxLength *box, float value)
{
    box->flags = WN_BLOB_BOX_DECLARED;
    box->value = value;
}

static void box_pct(WnBlobBoxLength *box, float pct)
{
    box->flags = WN_BLOB_BOX_DECLARED;
    box->pct = pct;
}

static void box_rel(WnBlobBoxLength *box, float value, uint8_t unit)
{
    box->flags = WN_BLOB_BOX_DECLARED;
    box->rel_unit = unit;
    box->rel_value = value;
}

static const char kStrings[] = "\0";

static unsigned char *build_blob(size_t *out_size)
{
    const uint32_t node_count = 6u;
    const uint32_t section_bytes = 3u * (uint32_t)sizeof(WnBlobSection);
    const uint32_t nodes_offset = align_up8(WN_BLOB_HEADER_SIZE + section_bytes);
    const uint32_t nodes_bytes = node_count * (uint32_t)sizeof(WnBlobNode);
    const uint32_t names_offset = align_up8(nodes_offset + nodes_bytes);
    const uint32_t names_bytes = node_count * (uint32_t)sizeof(uint32_t);
    const uint32_t strings_offset = align_up8(names_offset + names_bytes);
    const uint32_t strings_bytes = (uint32_t)sizeof(kStrings);
    const uint32_t total = align_up8(strings_offset + strings_bytes);
    unsigned char *data = (unsigned char *)calloc(1, total);
    WnBlobHeader *header;
    WnBlobSection *sections;
    WnBlobNode *nodes;
    uint32_t i;

    if (data == NULL) {
        return NULL;
    }
    header = (WnBlobHeader *)data;
    header->magic = WN_BLOB_MAGIC;
    header->version = WN_BLOB_VERSION;
    header->section_count = 3u;
    header->file_size = total;
    header->node_count = node_count;
    header->viewport_width = 400u;
    header->viewport_height = 200u;

    sections = (WnBlobSection *)(data + WN_BLOB_HEADER_SIZE);
    sections[0].id = WN_BLOB_SECTION_NODES;
    sections[0].offset = nodes_offset;
    sections[0].size = nodes_bytes;
    sections[1].id = WN_BLOB_SECTION_NAMES;
    sections[1].offset = names_offset;
    sections[1].size = names_bytes;
    sections[2].id = WN_BLOB_SECTION_STRINGS;
    sections[2].offset = strings_offset;
    sections[2].size = strings_bytes;

    nodes = (WnBlobNode *)(data + nodes_offset);
    for (i = 0; i < node_count; ++i) {
        nodes[i].kind = R2_NODE_BLOCK;
        nodes[i].font_size = 16.0f;
        nodes[i].opacity = 1.0f;
        nodes[i].flex_shrink = 1.0f;
        nodes[i].flex_basis = -1.0f;
        nodes[i].height = -1.0f;
    }
    /* Root: 300x200 border-box, 10px padding -> 280x180 content box. */
    nodes[0].parent = -1;
    nodes[0].width = 300.0f;
    nodes[0].height = 200.0f;
    nodes[0].padding[0] = 10.0f;
    nodes[0].padding[1] = 10.0f;
    nodes[0].padding[2] = 10.0f;
    nodes[0].padding[3] = 10.0f;
    nodes[0].box_sizing = 1;

    /* min wins over max: 50 (not 40) and 60 (not 30). */
    nodes[1].parent = 0;
    nodes[1].width = 10.0f;
    nodes[1].height = 10.0f;
    box_value(&nodes[1].min_width, 50.0f);
    box_value(&nodes[1].max_width, 40.0f);
    box_value(&nodes[1].min_height, 60.0f);
    box_value(&nodes[1].max_height, 30.0f);

    /* Percentages: 25% of the 280x180 content box = 70x45. */
    nodes[2].parent = 0;
    nodes[2].width = 10.0f;
    nodes[2].height = 10.0f;
    box_pct(&nodes[2].min_width, 25.0f);
    box_pct(&nodes[2].max_width, 50.0f);
    box_pct(&nodes[2].min_height, 25.0f);
    box_pct(&nodes[2].max_height, 50.0f);

    /* Relative units: 2em = 40 at font-size 20; 3rem = 48; 10vh = 20. */
    nodes[3].parent = 0;
    nodes[3].width = 100.0f;
    nodes[3].height = 50.0f;
    nodes[3].font_size = 20.0f;
    box_rel(&nodes[3].min_width, 2.0f, WN_BLOB_BOX_UNIT_EM);
    box_rel(&nodes[3].max_width, 3.0f, WN_BLOB_BOX_UNIT_REM);
    box_rel(&nodes[3].max_height, 10.0f, WN_BLOB_BOX_UNIT_VH);

    /* 10vw of the 400px viewport = 40. */
    nodes[4].parent = 0;
    nodes[4].width = 200.0f;
    nodes[4].height = 10.0f;
    box_rel(&nodes[4].max_width, 10.0f, WN_BLOB_BOX_UNIT_VW);

    /* Overflowing child: the 280px parent content is not clamped by it. */
    nodes[5].parent = 0;
    nodes[5].width = 10.0f;
    nodes[5].height = 10.0f;
    box_value(&nodes[5].min_width, 400.0f);

    {
        uint32_t *name_offsets = (uint32_t *)(data + names_offset);
        memset(name_offsets, 0, names_bytes);
    }
    memcpy(data + strings_offset, kStrings, sizeof(kStrings));

    *out_size = total;
    return data;
}

static int near(float value, float expected)
{
    return fabsf(value - expected) < 0.01f;
}

int main(void)
{
    unsigned char *data;
    size_t size = 0;
    wn_document *document;
    wn_core *core;
    const wn_rect *rects;
    int count = 0;
    char detail[160];

    checks = 0;
    failures = 0;

    data = build_blob(&size);
    if (!check("in-memory v9 blob built", data != NULL && size > 0u, NULL)) {
        printf("layout_minmax_test: FAIL (%d checks, %d failed)\n", checks, failures);
        return 1;
    }
    document = wn_document_load_blob_memory(data, size);
    if (!check("blob loads through the public memory loader", document != NULL,
               wn_last_error())) {
        free(data);
        printf("layout_minmax_test: FAIL (%d checks, %d failed)\n", checks, failures);
        return 1;
    }
    core = wn_core_create(document);
    if (!check("core is created", core != NULL, wn_last_error())) {
        wn_document_destroy(document);
        free(data);
        printf("layout_minmax_test: FAIL (%d checks, %d failed)\n", checks, failures);
        return 1;
    }
    wn_core_resize(core, 400, 200);
    rects = wn_core_rects(core, &count);

    snprintf(detail, sizeof(detail), "count=%d", count);
    if (check("all fixture nodes have a rect", count == 6, detail)) {
        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[1].w, rects[1].h);
        check("min-width/min-height win over a smaller max", 
              near(rects[1].w, 50.0f) && near(rects[1].h, 60.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[2].w, rects[2].h);
        check("percentage min resolves against the parent content box",
              near(rects[2].w, 70.0f) && near(rects[2].h, 45.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[3].w, rects[3].h);
        check("em/rem/vh resolve against font-size, root font-size and viewport",
              near(rects[3].w, 48.0f) && near(rects[3].h, 20.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f", rects[4].w);
        check("vw resolves against the viewport width", near(rects[4].w, 40.0f), detail);

        snprintf(detail, sizeof(detail), "root w=%.1f child w=%.1f",
                 rects[0].w, rects[5].w);
        check("the containing block is not clamped by a child min-width",
              near(rects[0].w, 300.0f) && near(rects[5].w, 400.0f), detail);
    }

    wn_core_destroy(core);
    wn_document_destroy(document);
    free(data);

    if (failures != 0) {
        printf("layout_minmax_test: FAIL (%d checks, %d failed)\n", checks, failures);
        return 1;
    }
    printf("layout_minmax_test: PASS (%d checks)\n", checks);
    return 0;
}
