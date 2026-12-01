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
 * The v10 calc() sections cover the px + percentage sum for min/max boxes,
 * width/height, aspect-ratio and, at the end, flex items: the base size, the
 * cross size, the automatic minimum main size and wrap line breaking all read
 * the same sum, while an indefinite basis leaves the sum inert.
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

/* Blob v10 calc(): the flags and the summed lanes (value may be negative). */
static void box_calc(WnBlobBoxLength *box, float value, float pct)
{
    box->flags = WN_BLOB_BOX_DECLARED | WN_BLOB_BOX_CALC;
    box->value = value;
    box->pct = pct;
}

static unsigned char *build_blob(size_t *out_size)
{
    const uint32_t node_count = 8u;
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

    /* calc(): 100% - 32px of the 280px content = 248, then a max-width
     * calc(50% - 20px) = 120 wins. */
    nodes[6].parent = 0;
    nodes[6].width = -32.0f;
    nodes[6].width_pct = 100.0f;
    nodes[6].height = 10.0f;
    nodes[6].calc_flags = WN_BLOB_CALC_WIDTH;
    box_calc(&nodes[6].max_width, -20.0f, 50.0f);

    /* calc(): 50% - 10px of the 180px content height = 80. */
    nodes[7].parent = 0;
    nodes[7].width = 100.0f;
    nodes[7].height = -10.0f;
    nodes[7].height_pct = 50.0f;
    nodes[7].calc_flags = WN_BLOB_CALC_HEIGHT;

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


/* ---------------------------------------------------- blob v10 ratio cases */

static void set_ratio(WnBlobNode *node, float ratio)
{
    node->aspect_ratio = ratio;
    node->aspect_flags = WN_BLOB_ASPECT_DECLARED;
}

static unsigned char *build_aspect_blob(size_t *out_size)
{
    const uint32_t node_count = 21u;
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
    header->viewport_height = 300u;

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
        nodes[i].width = -1.0f;
        nodes[i].height = -1.0f;
    }
    /* Root: 400x300 border-box, no padding. */
    nodes[0].parent = -1;
    nodes[0].width = 400.0f;
    nodes[0].height = 300.0f;
    nodes[0].box_sizing = 1;

    /* Block flow: width decides the height. */
    nodes[1].parent = 0;
    nodes[1].width = 200.0f;
    set_ratio(&nodes[1], 2.0f);

    /* max-height clamps the transferred height. */
    nodes[2].parent = 0;
    nodes[2].width = 200.0f;
    set_ratio(&nodes[2], 2.0f);
    box_value(&nodes[2].max_height, 60.0f);

    /* min-height clamps the transferred height. */
    nodes[3].parent = 0;
    nodes[3].width = 100.0f;
    set_ratio(&nodes[3], 2.0f);
    box_value(&nodes[3].min_height, 80.0f);

    /* Both axes auto: the block fills 400 and the ratio gives 200. */
    nodes[4].parent = 0;
    set_ratio(&nodes[4], 2.0f);

    /* content-box: the ratio applies to the border box (100 + 20 padding). */
    nodes[5].parent = 0;
    nodes[5].width = 100.0f;
    nodes[5].padding[0] = 10.0f;
    nodes[5].padding[1] = 10.0f;
    nodes[5].padding[2] = 10.0f;
    nodes[5].padding[3] = 10.0f;
    set_ratio(&nodes[5], 2.0f);

    /* Flex row: a definite width feeds the ratio, a definite height feeds the
     * flex base size, and max-height still clamps the cross axis. */
    nodes[6].parent = 0;
    nodes[6].kind = R2_NODE_FLEX;
    nodes[6].direction = 0;
    nodes[6].align = ALIGN_START;
    nodes[6].width = 300.0f;
    nodes[6].height = 100.0f;
    nodes[7].parent = 6;
    nodes[7].width = 40.0f;
    set_ratio(&nodes[7], 2.0f);
    nodes[8].parent = 6;
    nodes[8].height = 40.0f;
    set_ratio(&nodes[8], 2.0f);
    nodes[9].parent = 6;
    nodes[9].width = 40.0f;
    set_ratio(&nodes[9], 2.0f);
    box_value(&nodes[9].max_height, 10.0f);

    /* Flex column: the auto main size transfers from the used width, including
     * a min-width floor reached after the flex pass. */
    nodes[10].parent = 0;
    nodes[10].kind = R2_NODE_FLEX;
    nodes[10].direction = 1;
    nodes[10].align = ALIGN_START;
    nodes[10].width = 200.0f;
    nodes[10].height = 100.0f;
    nodes[11].parent = 10;
    nodes[11].height = 40.0f;
    set_ratio(&nodes[11], 2.0f);
    nodes[12].parent = 10;
    nodes[12].width = 40.0f;
    set_ratio(&nodes[12], 2.0f);
    nodes[13].parent = 10;
    set_ratio(&nodes[13], 2.0f);
    box_value(&nodes[13].min_width, 40.0f);

    /* Absolute positioning inside a 400x300 relative containing block. */
    nodes[14].parent = 0;
    nodes[14].position = R2_POSITION_RELATIVE;
    nodes[14].width = 400.0f;
    nodes[14].height = 300.0f;

    /* 50% width decides the height. */
    nodes[15].parent = 14;
    nodes[15].position = R2_POSITION_ABSOLUTE;
    nodes[15].width_pct = 50.0f;
    set_ratio(&nodes[15], 3.0f);
    nodes[15].inset_mask = (1u << 0) | (1u << 3);

    /* Full inset: the ratio overrides the top+bottom height. */
    nodes[16].parent = 14;
    nodes[16].position = R2_POSITION_ABSOLUTE;
    set_ratio(&nodes[16], 3.0f);
    nodes[16].inset_mask = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3);
    nodes[16].inset[0] = 20.0f;
    nodes[16].inset[1] = 20.0f;
    nodes[16].inset[2] = 20.0f;
    nodes[16].inset[3] = 20.0f;

    /* No width: the top+bottom height decides the width. */
    nodes[17].parent = 14;
    nodes[17].position = R2_POSITION_ABSOLUTE;
    set_ratio(&nodes[17], 2.0f);
    nodes[17].inset_mask = (1u << 0) | (1u << 2);
    nodes[17].inset[0] = 100.0f;
    nodes[17].inset[2] = 100.0f;

    /* Both auto: min-width decides the width, min-height the height. */
    nodes[18].parent = 14;
    nodes[18].position = R2_POSITION_ABSOLUTE;
    set_ratio(&nodes[18], 3.0f);
    box_value(&nodes[18].min_width, 50.0f);
    nodes[19].parent = 14;
    nodes[19].position = R2_POSITION_ABSOLUTE;
    set_ratio(&nodes[19], 0.5f);
    box_value(&nodes[19].min_height, 50.0f);

    /* Definite height decides an auto width. */
    nodes[20].parent = 14;
    nodes[20].position = R2_POSITION_ABSOLUTE;
    nodes[20].height = 60.0f;
    set_ratio(&nodes[20], 2.0f);

    {
        uint32_t *name_offsets = (uint32_t *)(data + names_offset);
        memset(name_offsets, 0, names_bytes);
    }
    memcpy(data + strings_offset, kStrings, sizeof(kStrings));

    *out_size = total;
    return data;
}

static void run_aspect_cases(void)
{
    unsigned char *data;
    size_t size = 0;
    wn_document *document;
    wn_core *core;
    const wn_rect *rects;
    int count = 0;
    char detail[160];

    data = build_aspect_blob(&size);
    if (!check("in-memory v10 aspect-ratio blob built", data != NULL && size > 0u, NULL)) {
        return;
    }
    document = wn_document_load_blob_memory(data, size);
    if (!check("aspect blob loads through the public memory loader",
               document != NULL, wn_last_error())) {
        free(data);
        return;
    }
    core = wn_core_create(document);
    if (!check("aspect core is created", core != NULL, wn_last_error())) {
        wn_document_destroy(document);
        free(data);
        return;
    }
    wn_core_resize(core, 400, 300);
    rects = wn_core_rects(core, &count);

    snprintf(detail, sizeof(detail), "count=%d", count);
    if (check("all aspect fixture nodes have a rect", count == 21, detail)) {
        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[1].w, rects[1].h);
        check("ratio from a definite width (200/2)",
              near(rects[1].w, 200.0f) && near(rects[1].h, 100.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[2].w, rects[2].h);
        check("max-height clamps the ratio height",
              near(rects[2].w, 200.0f) && near(rects[2].h, 60.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[3].w, rects[3].h);
        check("min-height clamps the ratio height",
              near(rects[3].w, 100.0f) && near(rects[3].h, 80.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[4].w, rects[4].h);
        check("both axes auto: content width then ratio",
              near(rects[4].w, 400.0f) && near(rects[4].h, 200.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[5].w, rects[5].h);
        check("box-sizing: content-box keeps the ratio on the border box",
              near(rects[5].w, 120.0f) && near(rects[5].h, 60.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f x=%.1f",
                 rects[7].w, rects[7].h, rects[7].x - rects[6].x);
        check("flex row: definite width feeds the ratio",
              near(rects[7].w, 40.0f) && near(rects[7].h, 20.0f) &&
                  near(rects[7].x, rects[6].x), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f x=%.1f",
                 rects[8].w, rects[8].h, rects[8].x - rects[6].x);
        check("flex row: the ratio feeds the flex base size (40*2)",
              near(rects[8].w, 80.0f) && near(rects[8].h, 40.0f) &&
                  near(rects[8].x - rects[6].x, 40.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[9].w, rects[9].h);
        check("flex row: max-height clamps the ratio cross size",
              near(rects[9].w, 40.0f) && near(rects[9].h, 10.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[11].w, rects[11].h);
        check("flex column: definite height feeds the ratio",
              near(rects[11].w, 80.0f) && near(rects[11].h, 40.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f y=%.1f",
                 rects[12].w, rects[12].h, rects[12].y - rects[10].y);
        check("flex column: definite width feeds the ratio",
              near(rects[12].w, 40.0f) && near(rects[12].h, 20.0f) &&
                  near(rects[12].y - rects[10].y, 40.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f y=%.1f",
                 rects[13].w, rects[13].h, rects[13].y - rects[10].y);
        check("flex column: an auto main size follows the min-width floor",
              near(rects[13].w, 40.0f) && near(rects[13].h, 20.0f) &&
                  near(rects[13].y - rects[10].y, 60.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.2f h=%.2f", rects[15].w, rects[15].h);
        check("absolute: 50%% width decides the height",
              near(rects[15].w, 200.0f) && near(rects[15].h, 200.0f / 3.0f),
              detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[16].w, rects[16].h);
        check("absolute: the ratio overrides a full-inset height",
              near(rects[16].w, 360.0f) && near(rects[16].h, 120.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[17].w, rects[17].h);
        check("absolute: top+bottom height decides the width",
              near(rects[17].w, 200.0f) && near(rects[17].h, 100.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.2f h=%.2f", rects[18].w, rects[18].h);
        check("absolute: min-width decides the width",
              near(rects[18].w, 50.0f) && near(rects[18].h, 50.0f / 3.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[19].w, rects[19].h);
        check("absolute: min-height transfers to the width",
              near(rects[19].w, 25.0f) && near(rects[19].h, 50.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[20].w, rects[20].h);
        check("absolute: a definite height decides the width",
              near(rects[20].w, 120.0f) && near(rects[20].h, 60.0f), detail);
    }

    wn_core_destroy(core);
    wn_document_destroy(document);
    free(data);
}

/* ---------------------------------------- blob v10 calc() inside flex items */

/* calc() reaches flex layout as the same lane sum that block, grid and
 * absolute already read. Each flex container below isolates one main or cross
 * size so a dropped lane changes exactly one number:
 *
 *   A row,    width  calc(100% - 32px)        -> 268
 *   B row,    width  calc(50% - 10px)         -> 140
 *   C row,    height calc(50% - 10px)         -> 40   (cross axis)
 *   D column, height calc(100% - 32px)        -> 168
 *   E column, height calc(50% - 10px)         -> 90
 *   F column, width  calc(100% - 32px)        -> 268  (cross axis)
 *   G row wrap, width calc(60% - 40px) x3     -> two 140px items per line
 *   H row, calc(50% - 10px) over a 160px child: the automatic minimum is the
 *     sum (140), not the percentage lane (150), so the sibling keeps 160.
 *   I row, calc(50% + 10px) over a 200px child: the px term is positive and
 *     the automatic minimum is still the sum (160), sibling 140.
 *   J row, width calc(1em + 2px) folded at compile time to 18px -> 18
 *   K row with an auto cross size, height calc(50% - 10px): the percentage
 *     basis is indefinite, so the whole sum is inert and the content (30)
 *     decides the height.
 */
static unsigned char *build_flex_calc_blob(size_t *out_size)
{
    const uint32_t node_count = 30u;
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
    header->viewport_height = 800u;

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
        nodes[i].flex_shrink = 0.0f;
        nodes[i].flex_basis = -1.0f;
        nodes[i].width = -1.0f;
        nodes[i].height = -1.0f;
    }
    /* Root: 400x800 border-box, no padding; children stack in block flow. */
    nodes[0].parent = -1;
    nodes[0].width = 400.0f;
    nodes[0].height = 800.0f;
    nodes[0].box_sizing = 1;

    /* A: row 300x100, width 100% - 32px. */
    nodes[1].parent = 0;
    nodes[1].kind = R2_NODE_FLEX;
    nodes[1].direction = 0;
    nodes[1].align = ALIGN_START;
    nodes[1].width = 300.0f;
    nodes[1].height = 100.0f;
    nodes[1].box_sizing = 1;
    nodes[2].parent = 1;
    nodes[2].width = -32.0f;
    nodes[2].width_pct = 100.0f;
    nodes[2].calc_flags = WN_BLOB_CALC_WIDTH;

    /* B: row 300x100, width 50% - 10px. */
    nodes[3].parent = 0;
    nodes[3].kind = R2_NODE_FLEX;
    nodes[3].direction = 0;
    nodes[3].align = ALIGN_START;
    nodes[3].width = 300.0f;
    nodes[3].height = 100.0f;
    nodes[3].box_sizing = 1;
    nodes[4].parent = 3;
    nodes[4].width = -10.0f;
    nodes[4].width_pct = 50.0f;
    nodes[4].calc_flags = WN_BLOB_CALC_WIDTH;

    /* C: row 300x100, cross height 50% - 10px. */
    nodes[5].parent = 0;
    nodes[5].kind = R2_NODE_FLEX;
    nodes[5].direction = 0;
    nodes[5].align = ALIGN_START;
    nodes[5].width = 300.0f;
    nodes[5].height = 100.0f;
    nodes[5].box_sizing = 1;
    nodes[6].parent = 5;
    nodes[6].width = 40.0f;
    nodes[6].height = -10.0f;
    nodes[6].height_pct = 50.0f;
    nodes[6].calc_flags = WN_BLOB_CALC_HEIGHT;

    /* D: column 300x200, main height 100% - 32px. */
    nodes[7].parent = 0;
    nodes[7].kind = R2_NODE_FLEX;
    nodes[7].direction = 1;
    nodes[7].align = ALIGN_START;
    nodes[7].width = 300.0f;
    nodes[7].height = 200.0f;
    nodes[7].box_sizing = 1;
    nodes[8].parent = 7;
    nodes[8].width = 40.0f;
    nodes[8].height = -32.0f;
    nodes[8].height_pct = 100.0f;
    nodes[8].calc_flags = WN_BLOB_CALC_HEIGHT;

    /* E: column 300x200, main height 50% - 10px. */
    nodes[9].parent = 0;
    nodes[9].kind = R2_NODE_FLEX;
    nodes[9].direction = 1;
    nodes[9].align = ALIGN_START;
    nodes[9].width = 300.0f;
    nodes[9].height = 200.0f;
    nodes[9].box_sizing = 1;
    nodes[10].parent = 9;
    nodes[10].width = 40.0f;
    nodes[10].height = -10.0f;
    nodes[10].height_pct = 50.0f;
    nodes[10].calc_flags = WN_BLOB_CALC_HEIGHT;

    /* F: column 300x200, cross width 100% - 32px. */
    nodes[11].parent = 0;
    nodes[11].kind = R2_NODE_FLEX;
    nodes[11].direction = 1;
    nodes[11].align = ALIGN_START;
    nodes[11].width = 300.0f;
    nodes[11].height = 200.0f;
    nodes[11].box_sizing = 1;
    nodes[12].parent = 11;
    nodes[12].width = -32.0f;
    nodes[12].width_pct = 100.0f;
    nodes[12].calc_flags = WN_BLOB_CALC_WIDTH;
    nodes[12].height = 40.0f;

    /* G: wrapping row at 300px, three items of 60% - 40px = 140px. */
    nodes[13].parent = 0;
    nodes[13].kind = R2_NODE_FLEX;
    nodes[13].direction = 0;
    nodes[13].align = ALIGN_START;
    nodes[13].wrap = 1;
    nodes[13].width = 300.0f;
    nodes[13].height = -1.0f;
    nodes[13].box_sizing = 1;
    nodes[14].parent = 13;
    nodes[14].width = -40.0f;
    nodes[14].width_pct = 60.0f;
    nodes[14].calc_flags = WN_BLOB_CALC_WIDTH;
    nodes[14].height = 20.0f;
    nodes[15].parent = 13;
    nodes[15].width = -40.0f;
    nodes[15].width_pct = 60.0f;
    nodes[15].calc_flags = WN_BLOB_CALC_WIDTH;
    nodes[15].height = 20.0f;
    nodes[16].parent = 13;
    nodes[16].width = -40.0f;
    nodes[16].width_pct = 60.0f;
    nodes[16].calc_flags = WN_BLOB_CALC_WIDTH;
    nodes[16].height = 20.0f;

    /* H: the automatic minimum takes the sum, not the percentage lane.
     * 50% - 10px = 140 over a 160px child shrinks to the 140 floor. */
    nodes[17].parent = 0;
    nodes[17].kind = R2_NODE_FLEX;
    nodes[17].direction = 0;
    nodes[17].align = ALIGN_START;
    nodes[17].width = 300.0f;
    nodes[17].height = 100.0f;
    nodes[17].box_sizing = 1;
    nodes[18].parent = 17;
    nodes[18].width = -10.0f;
    nodes[18].width_pct = 50.0f;
    nodes[18].calc_flags = WN_BLOB_CALC_WIDTH;
    nodes[18].flex_shrink = 1.0f;
    nodes[19].parent = 18;
    nodes[19].width = 160.0f;
    nodes[19].height = 20.0f;
    nodes[20].parent = 17;
    nodes[20].width = 200.0f;
    nodes[20].height = 20.0f;
    nodes[20].flex_shrink = 1.0f;

    /* I: a positive px term. 50% + 10px = 160 over a 200px child keeps the
     * 160 floor; the block rule's px-only branch must not win here. */
    nodes[21].parent = 0;
    nodes[21].kind = R2_NODE_FLEX;
    nodes[21].direction = 0;
    nodes[21].align = ALIGN_START;
    nodes[21].width = 300.0f;
    nodes[21].height = 100.0f;
    nodes[21].box_sizing = 1;
    nodes[22].parent = 21;
    nodes[22].width = 10.0f;
    nodes[22].width_pct = 50.0f;
    nodes[22].calc_flags = WN_BLOB_CALC_WIDTH;
    nodes[22].flex_shrink = 1.0f;
    nodes[23].parent = 22;
    nodes[23].width = 200.0f;
    nodes[23].height = 20.0f;
    nodes[24].parent = 21;
    nodes[24].width = 200.0f;
    nodes[24].height = 20.0f;
    nodes[24].flex_shrink = 1.0f;

    /* J: calc(1em + 2px) at 16px is folded to 18px at compile time, so the
     * record carries a plain px lane and no calc flag. */
    nodes[25].parent = 0;
    nodes[25].kind = R2_NODE_FLEX;
    nodes[25].direction = 0;
    nodes[25].align = ALIGN_START;
    nodes[25].width = 300.0f;
    nodes[25].height = 100.0f;
    nodes[25].box_sizing = 1;
    nodes[26].parent = 25;
    nodes[26].width = 18.0f;
    nodes[26].height = 20.0f;
    nodes[26].font_size = 16.0f;

    /* K: auto cross size, height 50% - 10px is inert: the content decides. */
    nodes[27].parent = 0;
    nodes[27].kind = R2_NODE_FLEX;
    nodes[27].direction = 0;
    nodes[27].align = ALIGN_START;
    nodes[27].width = 300.0f;
    nodes[27].height = -1.0f;
    nodes[27].box_sizing = 1;
    nodes[28].parent = 27;
    nodes[28].width = 40.0f;
    nodes[28].height = -10.0f;
    nodes[28].height_pct = 50.0f;
    nodes[28].calc_flags = WN_BLOB_CALC_HEIGHT;
    nodes[29].parent = 28;
    nodes[29].width = 40.0f;
    nodes[29].height = 30.0f;

    {
        uint32_t *name_offsets = (uint32_t *)(data + names_offset);
        memset(name_offsets, 0, names_bytes);
    }
    memcpy(data + strings_offset, kStrings, sizeof(kStrings));

    *out_size = total;
    return data;
}

static void run_flex_calc_cases(void)
{
    unsigned char *data;
    size_t size = 0;
    wn_document *document;
    wn_core *core;
    const wn_rect *rects;
    int count = 0;
    char detail[160];

    data = build_flex_calc_blob(&size);
    if (!check("in-memory v10 calc-in-flex blob built",
               data != NULL && size > 0u, NULL)) {
        return;
    }
    document = wn_document_load_blob_memory(data, size);
    if (!check("calc-in-flex blob loads through the public memory loader",
               document != NULL, wn_last_error())) {
        free(data);
        return;
    }
    core = wn_core_create(document);
    if (!check("calc-in-flex core is created", core != NULL, wn_last_error())) {
        wn_document_destroy(document);
        free(data);
        return;
    }
    wn_core_resize(core, 400, 800);
    rects = wn_core_rects(core, &count);

    snprintf(detail, sizeof(detail), "count=%d", count);
    if (check("every flex fixture node has a rect", count == 30, detail)) {
        snprintf(detail, sizeof(detail), "w=%.1f", rects[2].w);
        check("flex row: width 100% - 32px uses the sum (268)",
              near(rects[2].w, 268.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f", rects[4].w);
        check("flex row: width 50% - 10px uses the sum (140)",
              near(rects[4].w, 140.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f h=%.1f", rects[6].w,
                 rects[6].h);
        check("flex row: cross height 50% - 10px uses the sum (40)",
              near(rects[6].w, 40.0f) && near(rects[6].h, 40.0f), detail);

        snprintf(detail, sizeof(detail), "h=%.1f", rects[8].h);
        check("flex column: height 100% - 32px uses the sum (168)",
              near(rects[8].h, 168.0f), detail);

        snprintf(detail, sizeof(detail), "h=%.1f", rects[10].h);
        check("flex column: height 50% - 10px uses the sum (90)",
              near(rects[10].h, 90.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f", rects[12].w);
        check("flex column: cross width 100% - 32px uses the sum (268)",
              near(rects[12].w, 268.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f line1 y=%.1f line2 y=%.1f",
                 rects[14].w, rects[14].y, rects[16].y);
        check("flex wrap: two 140px items share the first line",
              near(rects[14].w, 140.0f) && near(rects[15].w, 140.0f) &&
                  near(rects[16].w, 140.0f) &&
                  near(rects[15].y, rects[14].y) &&
                  near(rects[16].y, rects[14].y + 20.0f), detail);

        snprintf(detail, sizeof(detail), "item w=%.1f sibling w=%.1f",
                 rects[18].w, rects[20].w);
        check("flex min: 50% - 10px floors at the summed 140, sibling 160",
              near(rects[18].w, 140.0f) && near(rects[20].w, 160.0f), detail);

        snprintf(detail, sizeof(detail), "item w=%.1f sibling w=%.1f",
                 rects[22].w, rects[24].w);
        check("flex min: 50% + 10px floors at the summed 160, sibling 140",
              near(rects[22].w, 160.0f) && near(rects[24].w, 140.0f), detail);

        snprintf(detail, sizeof(detail), "w=%.1f", rects[26].w);
        check("flex row: calc(1em + 2px) is 18px at font-size 16",
              near(rects[26].w, 18.0f), detail);

        snprintf(detail, sizeof(detail), "container h=%.1f item h=%.1f",
                 rects[27].h, rects[28].h);
        check("flex row: an indefinite cross basis keeps the calc() inert (30)",
              near(rects[27].h, 30.0f) && near(rects[28].h, 30.0f), detail);
    }

    wn_core_destroy(core);
    wn_document_destroy(document);
    free(data);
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
    if (check("all fixture nodes have a rect", count == 8, detail)) {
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

        snprintf(detail, sizeof(detail), "w=%.1f", rects[6].w);
        check("calc(): 100% - 32px is a sum, and calc(50% - 20px) clamps it",
              near(rects[6].w, 120.0f), detail);

        snprintf(detail, sizeof(detail), "h=%.1f", rects[7].h);
        check("calc(): height 50% - 10px is a sum", near(rects[7].h, 80.0f),
              detail);
    }

    wn_core_destroy(core);
    wn_document_destroy(document);
    free(data);

    run_aspect_cases();
    run_flex_calc_cases();

    if (failures != 0) {
        printf("layout_minmax_test: FAIL (%d checks, %d failed)\n", checks, failures);
        return 1;
    }
    printf("layout_minmax_test: PASS (%d checks)\n", checks);
    return 0;
}
