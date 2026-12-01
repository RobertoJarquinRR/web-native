/*
 * class_cascade_test.c - blob v8 runtime class cascade.
 *
 * Builds a small v8 document in memory (3 nodes, 15 classes) so the cascade
 * is exercised without the frontend: colour/size toggles, specificity, RULES
 * order, !important, inline overrides, relative units, currentColor, text-run
 * inheritance, clear/restore, invalid ids and the layout-pass classification.
 * The same document is then loaded into an offscreen view for the ABI surface,
 * the PNG probes and the document-replacement binding rule.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "document/wn_blob.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_internal.h"
#include "wn_view.h"

#define FIXTURE_NODES 3
#define FIXTURE_CLASSES 15
#define FIXTURE_RULES 16
#define FIXTURE_DECLS 19
#define POOL_BYTES 256

static int checks = 0;
static int failures = 0;

static void check(const char *label, int ok)
{
    checks += 1;
    if (!ok) {
        failures += 1;
        printf("  [FAIL] %s\n", label);
    } else {
        printf("  [ok] %s\n", label);
    }
}

static uint32_t f32_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static uint32_t align8(uint32_t value)
{
    return (value + 7u) & ~7u;
}

static uint32_t pool_add(unsigned char *pool, uint32_t *cursor, const char *text)
{
    uint32_t offset = *cursor;
    size_t length = strlen(text) + 1u;
    memcpy(pool + offset, text, length);
    *cursor += (uint32_t)length;
    return offset;
}

/* Builds the fixture document. with_classes = 0 omits CLASSES/RULES/TOKENS so
 * the replacement-document test can prove that class ids are document-bound. */
static unsigned char *build_fixture_blob(int with_classes, size_t *out_size)
{
    static const char *const class_names[FIXTURE_CLASSES] = {
        "a_first", "a_important", "a_specific", "b_loose", "b_normal",
        "b_second", "c_order", "current", "em_size", "pct_size", "rem_size",
        "tint", "vh_size", "vw_size", "wide"
    };
    uint32_t section_count = with_classes ? 6u : 3u;
    uint32_t nodes_offset = align8(WN_BLOB_HEADER_SIZE +
                                   section_count * (uint32_t)sizeof(WnBlobSection));
    uint32_t nodes_bytes = FIXTURE_NODES * (uint32_t)sizeof(WnBlobNode);
    uint32_t names_offset = nodes_offset + nodes_bytes;
    uint32_t names_bytes = FIXTURE_NODES * (uint32_t)sizeof(uint32_t);
    uint32_t strings_offset = names_offset + names_bytes;
    uint32_t classes_offset = align8(strings_offset + POOL_BYTES);
    uint32_t classes_bytes = with_classes ? FIXTURE_CLASSES * (uint32_t)sizeof(WnBlobClass) : 0u;
    uint32_t rules_offset = classes_offset + classes_bytes;
    uint32_t rules_bytes = with_classes
        ? (uint32_t)sizeof(WnBlobRulesHeader) +
          FIXTURE_RULES * (uint32_t)sizeof(WnBlobRule) +
          FIXTURE_DECLS * (uint32_t)sizeof(WnBlobRuleDecl)
        : 0u;
    uint32_t tokens_offset = rules_offset + rules_bytes;
    uint32_t total = align8(tokens_offset);
    unsigned char *data = (unsigned char *)calloc(1, total);
    WnBlobHeader *header;
    WnBlobSection *sections;
    WnBlobNode *nodes;
    uint32_t *names;
    unsigned char *pool;
    WnBlobClass *classes;
    WnBlobRulesHeader *rules_header;
    WnBlobRule *rules;
    WnBlobRuleDecl *decls;
    uint32_t pool_cursor = 1u;
    uint32_t class_offsets[FIXTURE_CLASSES];
    uint32_t name_root;
    uint32_t name_box;
    uint32_t name_text;
    uint32_t text_hi;
    int i;

    if (data == NULL) {
        return NULL;
    }
    header = (WnBlobHeader *)data;
    header->magic = WN_BLOB_MAGIC;
    header->version = WN_BLOB_VERSION;
    header->section_count = section_count;
    header->file_size = total;
    header->node_count = FIXTURE_NODES;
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
    sections[2].size = POOL_BYTES;
    if (with_classes) {
        sections[3].id = WN_BLOB_SECTION_CLASSES;
        sections[3].offset = classes_offset;
        sections[3].size = classes_bytes;
        sections[4].id = WN_BLOB_SECTION_RULES;
        sections[4].offset = rules_offset;
        sections[4].size = rules_bytes;
        sections[5].id = WN_BLOB_SECTION_TOKENS;
        sections[5].offset = tokens_offset;
        sections[5].size = 0u;
    }

    pool = data + strings_offset;
    name_root = pool_add(pool, &pool_cursor, "root");
    name_box = pool_add(pool, &pool_cursor, "box");
    name_text = pool_add(pool, &pool_cursor, "text");
    text_hi = pool_add(pool, &pool_cursor, "Hi");
    for (i = 0; i < FIXTURE_CLASSES; ++i) {
        class_offsets[i] = pool_add(pool, &pool_cursor, class_names[i]);
    }

    names = (uint32_t *)(data + names_offset);
    names[0] = name_root;
    names[1] = name_box;
    names[2] = name_text;

    nodes = (WnBlobNode *)(data + nodes_offset);
    for (i = 0; i < FIXTURE_NODES; ++i) {
        nodes[i].parent = -1;
        nodes[i].opacity = 1.0f;
        nodes[i].flex_shrink = 1.0f;
        nodes[i].flex_basis = -1.0f;
        nodes[i].font_size = 16.0f;
        nodes[i].text_color = 0xFF202020u;
        nodes[i].z_index = WN_BLOB_Z_INDEX_AUTO;
    }
    nodes[0].width = 400.0f;
    nodes[0].height = 300.0f;
    nodes[0].background = 0xFF101010u;
    nodes[0].text_color = 0xFFE0E0E0u;
    nodes[1].parent = 0;
    nodes[1].kind = R2_NODE_BLOCK;
    nodes[1].width = 100.0f;
    nodes[1].height = 50.0f;
    nodes[1].background = 0xFF202020u;
    nodes[2].parent = 1;
    nodes[2].kind = R2_NODE_TEXT;
    nodes[2].width = 20.0f;
    nodes[2].height = 18.0f;
    nodes[2].text = text_hi;

    if (with_classes) {
        classes = (WnBlobClass *)(data + classes_offset);
        for (i = 0; i < FIXTURE_CLASSES; ++i) {
            classes[i].name = class_offsets[i];
            classes[i].class_id = (uint32_t)i + 1u;
        }
        rules_header = (WnBlobRulesHeader *)(data + rules_offset);
        rules_header->rule_count = FIXTURE_RULES;
        rules_header->decl_count = FIXTURE_DECLS;
        rules = (WnBlobRule *)(rules_header + 1);
        decls = (WnBlobRuleDecl *)(rules + FIXTURE_RULES);
        {
            static const struct {
                uint32_t class_id;
                uint32_t decl_offset;
                uint16_t decl_count;
                uint16_t specificity;
            } rule_rows[FIXTURE_RULES] = {
                {1u, 0u, 1u, 0x010u},  {2u, 1u, 1u, 0x010u},
                {3u, 2u, 1u, 0x020u},  {4u, 3u, 1u, 0x010u},
                {5u, 4u, 1u, 0x010u},  {6u, 5u, 1u, 0x010u},
                {7u, 6u, 1u, 0x010u},  {7u, 7u, 1u, 0x010u},
                {8u, 8u, 4u, 0x010u},  {9u, 12u, 1u, 0x010u},
                {10u, 13u, 1u, 0x010u}, {11u, 14u, 1u, 0x010u},
                {12u, 15u, 1u, 0x010u}, {13u, 16u, 1u, 0x010u},
                {14u, 17u, 1u, 0x010u}, {15u, 18u, 1u, 0x010u}
            };
            for (i = 0; i < FIXTURE_RULES; ++i) {
                rules[i].class_id = rule_rows[i].class_id;
                rules[i].decl_offset = rule_rows[i].decl_offset;
                rules[i].decl_count = rule_rows[i].decl_count;
                rules[i].specificity = rule_rows[i].specificity;
            }
        }
        decls[0].property = WN_BLOB_PROP_BACKGROUND;
        decls[0].value_a = 0xFFAA0000u;
        decls[1].property = WN_BLOB_PROP_BACKGROUND;
        decls[1].flags = WN_BLOB_DECL_IMPORTANT;
        decls[1].value_a = 0xFF00AA00u;
        decls[2].property = WN_BLOB_PROP_BACKGROUND;
        decls[2].value_a = 0xFF00FF00u;
        decls[3].property = WN_BLOB_PROP_BACKGROUND;
        decls[3].value_a = 0xFF0000AAu;
        decls[4].property = WN_BLOB_PROP_BACKGROUND;
        decls[4].value_a = 0xFF0000FFu;
        decls[5].property = WN_BLOB_PROP_BACKGROUND;
        decls[5].value_a = 0xFF0000BBu;
        decls[6].property = WN_BLOB_PROP_BACKGROUND;
        decls[6].value_a = 0xFF010203u;
        decls[7].property = WN_BLOB_PROP_BACKGROUND;
        decls[7].value_a = 0xFF040506u;
        decls[8].property = WN_BLOB_PROP_COLOR;
        decls[8].value_a = 0xFF123456u;
        decls[9].property = WN_BLOB_PROP_BORDER_TOP_WIDTH;
        decls[9].value_a = f32_bits(2.0f);
        decls[10].property = WN_BLOB_PROP_BORDER_TOP_STYLE;
        decls[10].value_a = 1u;
        decls[11].property = WN_BLOB_PROP_BORDER_TOP_COLOR;
        decls[11].flags = WN_BLOB_DECL_CURRENT_COLOR;
        decls[12].property = WN_BLOB_PROP_WIDTH;
        decls[12].flags = WN_BLOB_DECL_UNIT_EM;
        decls[12].value_a = f32_bits(10.0f);
        decls[13].property = WN_BLOB_PROP_WIDTH;
        decls[13].flags = WN_BLOB_DECL_UNIT_PCT;
        decls[13].value_a = f32_bits(50.0f);
        decls[14].property = WN_BLOB_PROP_WIDTH;
        decls[14].flags = WN_BLOB_DECL_UNIT_REM;
        decls[14].value_a = f32_bits(5.0f);
        decls[15].property = WN_BLOB_PROP_COLOR;
        decls[15].value_a = 0xFFABCDEFu;
        decls[16].property = WN_BLOB_PROP_HEIGHT;
        decls[16].flags = WN_BLOB_DECL_UNIT_VH;
        decls[16].value_a = f32_bits(10.0f);
        decls[17].property = WN_BLOB_PROP_WIDTH;
        decls[17].flags = WN_BLOB_DECL_UNIT_VW;
        decls[17].value_a = f32_bits(25.0f);
        decls[18].property = WN_BLOB_PROP_WIDTH;
        decls[18].value_a = f32_bits(200.0f);
    }
    *out_size = total;
    return data;
}


/* --------------- blob v10 token fixture (runtime theme changes) ---------- */

#define TOKEN_NODES 7
#define TOKEN_CLASSES 3
#define TOKEN_RULES 3
#define TOKEN_DECLS 3
#define TOKEN_POOL 256

/* Nodes: 0 root, 1 "a" and 2 "b" carry .ink, 3 "c" carries .size (with text
 * run 5), 4 "d" carries .pad and 6 "plain" carries nothing. Each class rule
 * has exactly one declaration that references a token, and the compiled value
 * of that declaration is already baked into the node. */
static unsigned char *build_token_blob(size_t *out_size)
{
    uint32_t section_count = 6u;
    uint32_t nodes_offset = align8(WN_BLOB_HEADER_SIZE +
                                   section_count * (uint32_t)sizeof(WnBlobSection));
    uint32_t nodes_bytes = TOKEN_NODES * (uint32_t)sizeof(WnBlobNode);
    uint32_t names_offset = nodes_offset + nodes_bytes;
    uint32_t names_bytes = TOKEN_NODES * (uint32_t)sizeof(uint32_t);
    uint32_t strings_offset = names_offset + names_bytes;
    uint32_t classes_offset = align8(strings_offset + TOKEN_POOL);
    uint32_t classes_bytes = TOKEN_CLASSES * (uint32_t)sizeof(WnBlobClass);
    uint32_t rules_offset = classes_offset + classes_bytes;
    uint32_t rules_bytes = (uint32_t)sizeof(WnBlobRulesHeader) +
                           TOKEN_RULES * (uint32_t)sizeof(WnBlobRule) +
                           TOKEN_DECLS * (uint32_t)sizeof(WnBlobRuleDecl);
    uint32_t tokens_offset = rules_offset + rules_bytes;
    uint32_t tokens_bytes = TOKEN_CLASSES * (uint32_t)sizeof(WnBlobToken);
    uint32_t total = align8(tokens_offset + tokens_bytes);
    unsigned char *data = (unsigned char *)calloc(1, total);
    WnBlobHeader *header;
    WnBlobSection *sections;
    WnBlobNode *nodes;
    uint32_t *names;
    unsigned char *pool;
    WnBlobClass *classes;
    WnBlobRulesHeader *rules_header;
    WnBlobRule *rules;
    WnBlobRuleDecl *decls;
    WnBlobToken *tokens;
    uint32_t pool_cursor = 1u;
    uint32_t name_root;
    uint32_t name_a;
    uint32_t name_b;
    uint32_t name_c;
    uint32_t name_d;
    uint32_t name_text;
    uint32_t name_plain;
    uint32_t text_hi;
    uint32_t name_ink;
    uint32_t name_pad;
    uint32_t name_size;
    uint32_t name_t_ink;
    uint32_t name_t_pad;
    uint32_t name_t_size;
    uint32_t value_ink;
    uint32_t value_pad;
    uint32_t value_size;
    int i;

    if (data == NULL) {
        return NULL;
    }
    header = (WnBlobHeader *)data;
    header->magic = WN_BLOB_MAGIC;
    header->version = WN_BLOB_VERSION;
    header->section_count = section_count;
    header->file_size = total;
    header->node_count = TOKEN_NODES;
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
    sections[2].size = TOKEN_POOL;
    sections[3].id = WN_BLOB_SECTION_CLASSES;
    sections[3].offset = classes_offset;
    sections[3].size = classes_bytes;
    sections[4].id = WN_BLOB_SECTION_RULES;
    sections[4].offset = rules_offset;
    sections[4].size = rules_bytes;
    sections[5].id = WN_BLOB_SECTION_TOKENS;
    sections[5].offset = tokens_offset;
    sections[5].size = tokens_bytes;

    pool = data + strings_offset;
    name_root = pool_add(pool, &pool_cursor, "root");
    name_a = pool_add(pool, &pool_cursor, "a");
    name_b = pool_add(pool, &pool_cursor, "b");
    name_c = pool_add(pool, &pool_cursor, "c");
    name_d = pool_add(pool, &pool_cursor, "d");
    name_text = pool_add(pool, &pool_cursor, "text");
    name_plain = pool_add(pool, &pool_cursor, "plain");
    text_hi = pool_add(pool, &pool_cursor, "Hi");
    /* Class and token names are sorted in their own tables below. */
    name_ink = pool_add(pool, &pool_cursor, "ink");
    name_pad = pool_add(pool, &pool_cursor, "pad");
    name_size = pool_add(pool, &pool_cursor, "size");
    name_t_ink = pool_add(pool, &pool_cursor, "--ink");
    name_t_pad = pool_add(pool, &pool_cursor, "--pad");
    name_t_size = pool_add(pool, &pool_cursor, "--size");
    value_ink = pool_add(pool, &pool_cursor, "#112233");
    value_pad = pool_add(pool, &pool_cursor, "4px");
    value_size = pool_add(pool, &pool_cursor, "16px");

    names = (uint32_t *)(data + names_offset);
    names[0] = name_root;
    names[1] = name_a;
    names[2] = name_b;
    names[3] = name_c;
    names[4] = name_d;
    names[5] = name_text;
    names[6] = name_plain;

    nodes = (WnBlobNode *)(data + nodes_offset);
    for (i = 0; i < TOKEN_NODES; ++i) {
        nodes[i].parent = -1;
        nodes[i].opacity = 1.0f;
        nodes[i].flex_shrink = 1.0f;
        nodes[i].flex_basis = -1.0f;
        nodes[i].font_size = 16.0f;
        nodes[i].text_color = 0xFF202020u;
        nodes[i].z_index = WN_BLOB_Z_INDEX_AUTO;
    }
    nodes[0].width = 400.0f;
    nodes[0].height = 300.0f;
    nodes[0].background = 0xFF101010u;
    for (i = 1; i <= 4; ++i) {
        nodes[i].parent = 0;
        nodes[i].kind = R2_NODE_BLOCK;
        nodes[i].width = 100.0f;
        nodes[i].height = 40.0f;
    }
    nodes[1].background = 0xFF112233u;
    nodes[1].class_mask[0] = 1u << 0; /* ink */
    nodes[2].background = 0xFF112233u;
    nodes[2].class_mask[0] = 1u << 0; /* ink */
    nodes[3].class_mask[0] = 1u << 2; /* size */
    nodes[4].padding[3] = 4.0f;
    nodes[4].class_mask[0] = 1u << 1; /* pad */
    nodes[5].parent = 3;
    nodes[5].kind = R2_NODE_TEXT;
    nodes[5].width = 20.0f;
    nodes[5].height = 18.0f;
    nodes[5].text = text_hi;
    nodes[6].parent = 0;
    nodes[6].kind = R2_NODE_BLOCK;
    nodes[6].width = 50.0f;
    nodes[6].height = 20.0f;
    nodes[6].background = 0xFF202020u;

    classes = (WnBlobClass *)(data + classes_offset);
    classes[0].name = name_ink;
    classes[0].class_id = 1u;
    classes[1].name = name_pad;
    classes[1].class_id = 2u;
    classes[2].name = name_size;
    classes[2].class_id = 3u;

    rules_header = (WnBlobRulesHeader *)(data + rules_offset);
    rules_header->rule_count = TOKEN_RULES;
    rules_header->decl_count = TOKEN_DECLS;
    rules = (WnBlobRule *)(rules_header + 1);
    for (i = 0; i < TOKEN_RULES; ++i) {
        rules[i].class_id = (uint32_t)i + 1u;
        rules[i].decl_offset = (uint32_t)i;
        rules[i].decl_count = 1u;
        rules[i].specificity = 0x010u;
    }
    decls = (WnBlobRuleDecl *)(rules + TOKEN_RULES);
    decls[0].property = WN_BLOB_PROP_BACKGROUND;
    decls[0].flags = WN_BLOB_DECL_TOKEN;
    decls[0].value_a = 0xFF112233u;
    decls[0].token_id = 1u;
    decls[1].property = WN_BLOB_PROP_PADDING_LEFT;
    decls[1].flags = WN_BLOB_DECL_UNIT_PX | WN_BLOB_DECL_TOKEN;
    decls[1].value_a = f32_bits(4.0f);
    decls[1].token_id = 2u;
    decls[2].property = WN_BLOB_PROP_FONT_SIZE;
    decls[2].flags = WN_BLOB_DECL_UNIT_PX | WN_BLOB_DECL_TOKEN;
    decls[2].value_a = f32_bits(16.0f);
    decls[2].token_id = 3u;

    tokens = (WnBlobToken *)(data + tokens_offset);
    tokens[0].name = name_t_ink;
    tokens[0].value = value_ink;
    tokens[1].name = name_t_pad;
    tokens[1].value = value_pad;
    tokens[2].name = name_t_size;
    tokens[2].value = value_size;

    *out_size = total;
    return data;
}

static int approx(float a, float b);

static float median_of(double *samples, int count)
{
    int i;
    int j;
    for (i = 1; i < count; ++i) {
        double item = samples[i];
        j = i - 1;
        while (j >= 0 && samples[j] > item) {
            samples[j + 1] = samples[j];
            --j;
        }
        samples[j + 1] = item;
    }
    return (float)samples[count / 2];
}

/* Runtime token changes: read API, paint-only vs relayout classification,
 * per-token independence, rejection, reset, and the view/doc-replacement
 * contract. */
static void run_token_checks(const char *out_dir)
{
    size_t size = 0;
    unsigned char *blob = build_token_blob(&size);
    wn_document *document;
    wn_core *core;
    int a;
    int b;
    int c;
    int d;
    int text;
    int plain;
    int passes;
    double *samples;

    check("token fixture built", blob != NULL && size > 0);
    if (blob == NULL) {
        return;
    }
    document = wn_document_load_blob_memory(blob, size);
    check("token fixture loads", document != NULL);
    if (document == NULL) {
        free(blob);
        return;
    }
    check("token table is readable",
          wn_document_token_count(document) == 3u &&
              wn_document_token_id(document, "--ink") == 1u &&
              wn_document_token_id(document, "--pad") == 2u &&
              wn_document_token_id(document, "--size") == 3u &&
              strcmp(wn_document_token_name(document, 1u), "--ink") == 0 &&
              strcmp(wn_document_token_value(document, 3u), "16px") == 0);

    core = wn_core_create(document);
    check("token core builds", core != NULL);
    if (core == NULL) {
        wn_document_destroy(document);
        free(blob);
        return;
    }
    a = wn_core_find_node(core, "a");
    b = wn_core_find_node(core, "b");
    c = wn_core_find_node(core, "c");
    d = wn_core_find_node(core, "d");
    text = wn_core_find_node(core, "text");
    plain = wn_core_find_node(core, "plain");
    check("token fixture nodes resolve",
          a >= 0 && b >= 0 && c >= 0 && d >= 0 && text >= 0 && plain >= 0);
    check("compiled token values are the base",
          wn_core_node_background(core, a) == 0xFF112233u &&
              wn_core_node_background(core, b) == 0xFF112233u &&
              approx(core->nodes[c].font_size, 16.0f) &&
              approx(core->nodes[d].padding[3], 4.0f));
    wn_core_clear_dirty(core);
    wn_core_build_display_list(core);
    passes = wn_core_layout_passes(core);
    check("base needs no layout", wn_core_needs_layout(core) == 0);

    /* Colour token: two nodes repaint, nothing relayouts. */
    check("set the colour token", wn_core_set_token(core, 1u, "#ff8800") == 0);
    check("both class users repaint",
          wn_core_node_background(core, a) == 0xFFFF8800u &&
              wn_core_node_background(core, b) == 0xFFFF8800u);
    check("nodes without the class keep their colour",
          wn_core_node_background(core, plain) == 0xFF202020u);
    check("colour token requests paint only", wn_core_needs_layout(core) == 0);
    wn_core_build_display_list(core);
    check("colour token adds no layout pass",
          wn_core_layout_passes(core) == passes);

    /* Theme-change cost: 10,000 alternations over 2 nodes, paint only. */
    samples = (double *)malloc(10000u * sizeof(double));
    if (samples != NULL) {
        int i;
        int layout_leaks = 0;
        for (i = 0; i < 10000; ++i) {
            double t0 = wn_now_ms();
            (void)wn_core_set_token(core, 1u, (i & 1) == 0 ? "#00aaee" : "#ff8800");
            samples[i] = (wn_now_ms() - t0) * 1000.0;
            layout_leaks += wn_core_needs_layout(core);
        }
        printf("  theme change: 2 nodes, median %.3f us, worst %.3f us "
               "(10000 changes, %d layout requests)\n",
               (double)median_of(samples, 10000), samples[9999], layout_leaks);
        check("theme change never requests layout", layout_leaks == 0);
        check("theme change keeps the last value",
              wn_core_node_background(core, a) == 0xFFFF8800u);
        free(samples);
    }

    /* Font-size token: relayout. */
    wn_core_build_display_list(core);
    passes = wn_core_layout_passes(core);
    check("set the font-size token", wn_core_set_token(core, 3u, "24px") == 0);
    check("font-size token updates the element and its text run",
          approx(core->nodes[c].font_size, 24.0f) &&
              approx(core->nodes[text].font_size, 24.0f));
    check("font-size token requests layout", wn_core_needs_layout(core) != 0);
    wn_core_build_display_list(core);
    check("font-size token runs one layout pass",
          wn_core_layout_passes(core) == passes + 1);

    /* Padding token: its own independent value. */
    passes = wn_core_layout_passes(core);
    check("set the padding token", wn_core_set_token(core, 2u, "20px") == 0);
    check("padding token updates only its node",
          approx(core->nodes[d].padding[3], 20.0f));
    check("padding token requests layout", wn_core_needs_layout(core) != 0);
    wn_core_build_display_list(core);
    check("padding token runs one layout pass",
          wn_core_layout_passes(core) == passes + 1);

    /* Independent tokens: changing one leaves the others alone. */
    check("changing the colour token again",
          wn_core_set_token(core, 1u, "#445566") == 0 &&
              wn_core_node_background(core, a) == 0xFF445566u);
    check("the other tokens keep their values",
          approx(core->nodes[c].font_size, 24.0f) &&
              approx(core->nodes[d].padding[3], 20.0f));

    /* Invalid values are rejected before anything changes. */
    wn_core_build_display_list(core);
    wn_core_clear_dirty(core);
    check("invalid colour is rejected",
          wn_core_set_token(core, 1u, "not-a-colour") == -1);
    check("invalid length is rejected",
          wn_core_set_token(core, 3u, "24furlongs") == -1);
    check("empty string is not a reset",
          wn_core_set_token(core, 1u, "") == -1);
    check("unknown ids are rejected",
          wn_core_set_token(core, 0u, "#ffffff") == -1 &&
              wn_core_set_token(core, 4u, "#ffffff") == -1);
    check("a rejected value changes no colour",
          wn_core_node_background(core, a) == 0xFF445566u);
    check("a rejected value changes no metric",
          approx(core->nodes[c].font_size, 24.0f));
    check("a rejected value marks nothing dirty",
          wn_core_dirty(core) == 0 && wn_core_needs_layout(core) == 0);

    /* Reset to the compiled value with NULL. */
    check("reset the colour token", wn_core_set_token(core, 1u, NULL) == 0);
    check("reset restores the compiled colour",
          wn_core_node_background(core, a) == 0xFF112233u &&
              wn_core_node_background(core, b) == 0xFF112233u);
    check("reset the font token", wn_core_set_token(core, 3u, NULL) == 0);
    check("reset restores the compiled font metrics",
          approx(core->nodes[c].font_size, 16.0f) &&
              approx(core->nodes[text].font_size, 16.0f));
    check("reset requests the matching layout",
          wn_core_set_token(core, 2u, NULL) == 0 &&
              approx(core->nodes[d].padding[3], 4.0f) &&
              wn_core_needs_layout(core) != 0);
    check("resetting an untouched token is a no-op",
          wn_core_set_token(core, 2u, NULL) == 0);
    wn_core_build_display_list(core);
    check("reset renders the compiled tree again",
          wn_core_node_background(core, a) == 0xFF112233u);
    wn_core_destroy(core);

    /* ------------------------------------------------ view ABI surface */
    if (out_dir != NULL) {
        wn_view *view = wn_view_create_offscreen(400, 300);
        wn_core *view_core;
        int va;
        check("token view", view != NULL);
        if (view != NULL) {
            check("replace with the token fixture",
                  wn_view_replace_document(view, document) == 0);
            view_core = (wn_core *)wn_view_core(view);
            va = wn_core_find_node(view_core, "a");
            check("token ABI set", va >= 0 &&
                  wn_view_set_token(view, 1u, "#00ff00") == WN_OK &&
                  wn_core_node_background(view_core, va) == 0xFF00FF00u);
            check("token ABI rejects invalid values",
                  wn_view_set_token(view, 1u, "nope") == WN_ERR_INVALID_ARGUMENT &&
                      wn_core_node_background(view_core, va) == 0xFF00FF00u);
            check("token ABI rejects unknown ids",
                  wn_view_set_token(view, 0u, "#ffffff") ==
                      WN_ERR_INVALID_ARGUMENT &&
                      wn_view_set_token(view, 99u, "#ffffff") ==
                          WN_ERR_INVALID_ARGUMENT);
            {
                int passes_before;
                wn_core_build_display_list(view_core);
                passes_before = wn_core_layout_passes(view_core);
                check("token ABI font-size relayout",
                      wn_view_set_token(view, 3u, "24px") == WN_OK &&
                          wn_core_needs_layout(view_core) != 0);
                /* The view consumes needs_layout through wn_core_relayout()
                 * before the list build, so count the pass on the core path
                 * the token API uses and then prove the frame renders. */
                wn_core_build_display_list(view_core);
                check("token ABI ran one layout pass",
                      wn_core_layout_passes(view_core) == passes_before + 1);
                check("token ABI render", wn_view_render(view) == WN_OK);
            }
            check("token ABI reset", wn_view_set_token(view, 1u, NULL) == WN_OK &&
                  wn_core_node_background(view_core, va) == 0xFF112233u);
            check("token ABI reset survives a document replacement",
                  wn_view_set_token(view, 1u, "#123456") == WN_OK &&
                  wn_view_replace_document(view, document) == 0 &&
                  wn_view_set_token(view, 3u, NULL) == WN_OK);
            {
                wn_core *replacement = (wn_core *)wn_view_core(view);
                int ra = wn_core_find_node(replacement, "a");
                check("replacement starts from the compiled token values",
                      ra >= 0 &&
                          wn_core_node_background(replacement, ra) == 0xFF112233u);
            }
            check("wn_app_set_token rejects a NULL app",
                  wn_app_set_token(NULL, 1u, "#ffffff") ==
                      WN_ERR_INVALID_ARGUMENT);
            wn_view_destroy(view);
        }
    }
    wn_document_destroy(document);
    free(blob);
}

static int approx(float a, float b)
{
    return fabsf(a - b) < 0.01f;
}

static int node_equal(const UiNode *a, const UiNode *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static uint32_t class_id(const wn_document *doc, const char *name)
{
    return wn_document_class_id(doc, name);
}

int main(int argc, char **argv)
{
    size_t size = 0;
    unsigned char *blob = build_fixture_blob(1, &size);
    wn_document *document;
    wn_core *core;
    int box;
    int text;
    UiNode box_before;
    UiNode text_before;
    int passes;
    uint32_t id_first;
    uint32_t id_important;
    uint32_t id_specific;
    uint32_t id_loose;
    uint32_t id_normal;
    uint32_t id_second;
    uint32_t id_order;
    uint32_t id_current;
    uint32_t id_em;
    uint32_t id_pct;
    uint32_t id_rem;
    uint32_t id_tint;
    uint32_t id_vh;
    uint32_t id_wide;
    uint32_t id_vw;
    double *samples;
    int measured = 0;
    int i;

    if (blob == NULL) {
        printf("FAIL: cannot build the fixture\n");
        return 1;
    }
    document = wn_document_load_blob_memory(blob, size);
    check("fixture loads", document != NULL);
    if (document == NULL) {
        printf("  error: %s\n", wn_last_error() != NULL ? wn_last_error() : "(none)");
        free(blob);
        return 1;
    }
    check("class count", wn_document_class_count(document) == (uint32_t)FIXTURE_CLASSES);
    id_first = class_id(document, "a_first");
    id_important = class_id(document, "a_important");
    id_specific = class_id(document, "a_specific");
    id_loose = class_id(document, "b_loose");
    id_normal = class_id(document, "b_normal");
    id_second = class_id(document, "b_second");
    id_order = class_id(document, "c_order");
    id_current = class_id(document, "current");
    id_em = class_id(document, "em_size");
    id_pct = class_id(document, "pct_size");
    id_rem = class_id(document, "rem_size");
    id_tint = class_id(document, "tint");
    id_vh = class_id(document, "vh_size");
    id_wide = class_id(document, "wide");
    id_vw = class_id(document, "vw_size");
    check("class ids resolve", id_first == 1u && id_specific == 3u &&
                                  id_vw == 14u && id_wide == 15u);

    core = wn_core_create(document);
    check("core builds", core != NULL);
    if (core == NULL) {
        wn_document_destroy(document);
        free(blob);
        return 1;
    }
    box = wn_core_find_node(core, "box");
    text = wn_core_find_node(core, "text");
    check("fixture nodes resolve", box >= 0 && text >= 0);
    box_before = core->nodes[box];
    text_before = core->nodes[text];
    check("compiled base is untouched",
          wn_core_node_background(core, box) == 0xFF202020u &&
              approx(core->nodes[box].width, 100.0f) &&
              wn_core_class_mask_word(core, box, 0) == 0u);

    /* Colour class: paint-only. */
    passes = wn_core_layout_passes(core);
    check("toggle colour class", wn_core_set_class_id(core, box, id_first, 1) == 0);
    check("colour class changes the paint colour",
          wn_core_node_background(core, box) == 0xFFAA0000u);
    check("colour class requests paint, not layout", wn_core_needs_layout(core) == 0);
    wn_core_build_display_list(core);
    check("colour class adds no layout pass", wn_core_layout_passes(core) == passes);
    check("colour class is visible in the mask",
          wn_core_class_mask_word(core, box, 0) == 1u &&
              wn_core_class_mask_word(core, box, 1) == 0u);
    check("toggle colour class off",
          wn_core_set_class_id(core, box, id_first, 0) == 0 &&
              wn_core_node_background(core, box) == 0xFF202020u);

    /* Size class: relayout. */
    passes = wn_core_layout_passes(core);
    check("toggle size class", wn_core_set_class_id(core, box, id_wide, 1) == 0);
    check("size class requests layout", wn_core_needs_layout(core) != 0);
    wn_core_build_display_list(core);
    check("size class runs one layout pass",
          wn_core_layout_passes(core) == passes + 1);
    check("size class changes geometry",
          approx(core->nodes[box].width, 200.0f) && approx(core->rects[box].w, 200.0f));
    check("clear the size class",
          wn_core_clear_classes(core, box) == 0 &&
              approx(core->nodes[box].width, 100.0f));

    /* Specificity beats a later, lower-specificity class. */
    check("enable low-specificity class",
          wn_core_set_class_id(core, box, id_loose, 1) == 0);
    check("enable high-specificity class",
          wn_core_set_class_id(core, box, id_specific, 1) == 0);
    check("specificity wins over RULES order",
          wn_core_node_background(core, box) == 0xFF00FF00u);
    wn_core_clear_classes(core, box);

    /* Equal specificity: later RULES index wins. */
    check("enable first ordered class",
          wn_core_set_class_id(core, box, id_first, 1) == 0);
    check("enable second ordered class",
          wn_core_set_class_id(core, box, id_second, 1) == 0);
    check("RULES order breaks the specificity tie",
          wn_core_node_background(core, box) == 0xFF0000BBu);
    wn_core_clear_classes(core, box);

    /* Source order inside one class. */
    check("enable source-order class",
          wn_core_set_class_id(core, box, id_order, 1) == 0);
    check("later declaration in one class wins",
          wn_core_node_background(core, box) == 0xFF040506u);
    wn_core_clear_classes(core, box);

    /* !important beats a later normal class. */
    check("enable important class",
          wn_core_set_class_id(core, box, id_important, 1) == 0);
    check("enable later normal class",
          wn_core_set_class_id(core, box, id_normal, 1) == 0);
    check("important wins over a later normal class",
          wn_core_node_background(core, box) == 0xFF00AA00u);
    check("re-enabling the normal class does not displace important",
          wn_core_set_class_id(core, box, id_normal, 0) == 0 &&
              wn_core_set_class_id(core, box, id_normal, 1) == 0 &&
              wn_core_node_background(core, box) == 0xFF00AA00u);
    wn_core_clear_classes(core, box);

    /* Host inline override still wins over any class. */
    check("inline background", wn_core_set_background(core, box, 0xFFABCDEFu) == 0);
    check("enable class under an inline override",
          wn_core_set_class_id(core, box, id_first, 1) == 0);
    check("inline override beats the class",
          wn_core_node_background(core, box) == 0xFFABCDEFu);
    check("reset inline style falls back to the class",
          wn_core_reset_style(core, box, WN_STYLE_BACKGROUND) == 0 &&
              wn_core_node_background(core, box) == 0xFFAA0000u);
    wn_core_clear_classes(core, box);

    /* Relative units and currentColor. */
    check("em resolves against the node font size",
          wn_core_set_class_id(core, box, id_em, 1) == 0 &&
              approx(core->nodes[box].width, 160.0f));
    wn_core_clear_classes(core, box);
    check("rem resolves against the root font size",
          wn_core_set_class_id(core, box, id_rem, 1) == 0 &&
              approx(core->nodes[box].width, 80.0f));
    wn_core_clear_classes(core, box);
    check("vw resolves against the viewport",
          wn_core_set_class_id(core, box, id_vw, 1) == 0 &&
              approx(core->nodes[box].width, 100.0f));
    wn_core_clear_classes(core, box);
    check("vh resolves against the viewport",
          wn_core_set_class_id(core, box, id_vh, 1) == 0 &&
              approx(core->nodes[box].height, 30.0f));
    wn_core_clear_classes(core, box);
    check("percentage width uses the engine percentage lane",
          wn_core_set_class_id(core, box, id_pct, 1) == 0 &&
              approx(core->nodes[box].width_pct, 50.0f) &&
              approx(core->nodes[box].width, -1.0f));
    wn_core_clear_classes(core, box);
    check("currentColor resolves against the node colour",
          wn_core_set_class_id(core, box, id_current, 1) == 0 &&
              core->nodes[box].text_color == 0xFF123456u &&
              core->nodes[box].border_color == 0xFF123456u &&
              approx(core->nodes[box].border_width, 2.0f));
    wn_core_clear_classes(core, box);

    /* A generated text run follows its owner's class. */
    check("text colour class", wn_core_set_class_id(core, box, id_tint, 1) == 0);
    check("text run inherits the class colour",
          core->nodes[text].text_color == 0xFFABCDEFu &&
              wn_core_node_text_color(core, text) == 0xFFABCDEFu);
    wn_core_clear_classes(core, box);
    check("text run restores its compiled colour",
          core->nodes[text].text_color == 0xFF202020u);

    /* Invalid ids and dead nodes change nothing. */
    check("class id 0 is rejected", wn_core_set_class_id(core, box, 0u, 1) == -1);
    check("class id above the table is rejected",
          wn_core_set_class_id(core, box, FIXTURE_CLASSES + 1u, 1) == -1);
    check("dead node is rejected", wn_core_set_class_id(core, -1, id_first, 1) == -1);
    check("rejected ids leave the mask empty",
          wn_core_class_mask_word(core, box, 0) == 0u);

    /* clear_classes restores the compiled node exactly. */
    check("restore fixture before clear",
          wn_core_set_class_id(core, box, id_first, 1) == 0 &&
              wn_core_set_class_id(core, box, id_wide, 1) == 0 &&
              wn_core_set_class_id(core, box, id_em, 1) == 0);
    check("clear_classes", wn_core_clear_classes(core, box) == 0);
    wn_core_relayout(core);
    check("clear restores the compiled box", node_equal(&core->nodes[box], &box_before));
    check("clear restores the compiled text run",
          node_equal(&core->nodes[text], &text_before));

    /* Toggle cost: 10,000 colour toggles, no allocation in the steady state. */
    samples = (double *)malloc(10000u * sizeof(double));
    if (samples != NULL) {
        for (i = 0; i < 10000; ++i) {
            double t0 = wn_now_ms();
            (void)wn_core_set_class_id(core, box, id_first, (i & 1) == 0);
            samples[i] = (wn_now_ms() - t0) * 1000.0;
        }
        {
            int j;
            for (i = 1; i < 10000; ++i) {
                double item = samples[i];
                j = i - 1;
                while (j >= 0 && samples[j] > item) {
                    samples[j + 1] = samples[j];
                    --j;
                }
                samples[j + 1] = item;
            }
            printf("  toggle cost: median %.3f us, worst %.3f us (10000 toggles)\n",
                   samples[5000], samples[9999]);
        }
        measured = 1;
        free(samples);
        (void)wn_core_clear_classes(core, box);
    }
    check("toggle cost measured", measured != 0);

    /* One layout after a size-changing toggle. */
    (void)wn_core_set_class_id(core, box, id_wide, 1);
    {
        double t0 = wn_now_ms();
        wn_core_relayout(core);
        printf("  layout after size toggle: %.3f ms\n", wn_now_ms() - t0);
    }
    (void)wn_core_clear_classes(core, box);
    wn_core_destroy(core);

    /* Blob v10 runtime tokens: colour/size classification, independence,
     * rejection, reset and the ABI surface. */
    run_token_checks(argc > 1 ? argv[1] : NULL);

    /* ---------------------------------------------------- ABI + pixels */
    if (argc > 1) {
        char path[512];
        wn_view *view = wn_view_create_offscreen(400, 300);
        wn_node_id handle;
        wn_node_id stale;
        size_t second_size = 0;
        unsigned char *second_blob = build_fixture_blob(0, &second_size);
        wn_document *second = NULL;
        check("offscreen view", view != NULL);
        if (view != NULL) {
            check("replace with the fixture",
                  wn_view_replace_document(view, document) == 0);
            handle = wn_view_find(view, "box");
            check("fixture handle", handle != WN_NODE_INVALID);
            check("ABI set class", wn_view_node_set_class(view, handle, id_first, 1) == WN_OK);
            check("ABI mask", wn_view_node_class_mask(view, handle, 0) == 1u);
            check("ABI class name resolves",
                  wn_view_node_set_class_name(view, handle, "wide", 1) == WN_OK &&
                      wn_view_node_class_mask(view, handle, 0) ==
                          (1u | (1u << (id_wide - 1u))));
            check("ABI clear", wn_view_node_clear_classes(view, handle) == WN_OK &&
                                   wn_view_node_class_mask(view, handle, 0) == 0u);
            check("ABI rejects id 0",
                  wn_view_node_set_class(view, handle, 0u, 1) == WN_ERR_INVALID_ARGUMENT);
            check("ABI rejects an out-of-range id",
                  wn_view_node_set_class(view, handle, FIXTURE_CLASSES + 1u, 1) ==
                      WN_ERR_INVALID_ARGUMENT);
            check("ABI rejects a dead handle",
                  wn_view_node_set_class(view, WN_NODE_INVALID, id_first, 1) ==
                      WN_ERR_INVALID_ARGUMENT);
            check("ABI rejects an unknown class name",
                  wn_view_node_set_class_name(view, handle, "nope", 1) ==
                      WN_ERR_INVALID_ARGUMENT);

            snprintf(path, sizeof(path), "%s/class_base.png", argv[1]);
            check("render base", wn_view_render(view) == WN_OK &&
                                     wn_view_readback(view, path) == WN_OK);
            check("toggle colour class on the view",
                  wn_view_node_set_class(view, handle, id_first, 1) == WN_OK);
            snprintf(path, sizeof(path), "%s/class_colour.png", argv[1]);
            check("render colour", wn_view_render(view) == WN_OK &&
                                       wn_view_readback(view, path) == WN_OK);
            check("clear before the size probe",
                  wn_view_node_clear_classes(view, handle) == WN_OK &&
                      wn_view_node_set_class(view, handle, id_wide, 1) == WN_OK);
            snprintf(path, sizeof(path), "%s/class_size.png", argv[1]);
            check("render size", wn_view_render(view) == WN_OK &&
                                     wn_view_readback(view, path) == WN_OK);
            check("clear before restore",
                  wn_view_node_clear_classes(view, handle) == WN_OK);
            snprintf(path, sizeof(path), "%s/class_restored.png", argv[1]);
            check("render restored", wn_view_render(view) == WN_OK &&
                                         wn_view_readback(view, path) == WN_OK);

            if (second_blob != NULL) {
                second = wn_document_load_blob_memory(second_blob, second_size);
            }
            check("second document loads", second != NULL);
            if (second != NULL) {
                check("replace the document",
                      wn_view_replace_document(view, second) == 0);
                stale = wn_view_find(view, "box");
                check("old numeric id is invalid on the new document",
                      wn_view_node_set_class(view, stale, id_first, 1) ==
                          WN_ERR_INVALID_ARGUMENT);
                check("old class name is unknown on the new document",
                      wn_view_node_set_class_name(view, stale, "a_first", 1) ==
                          WN_ERR_INVALID_ARGUMENT);
                check("no mask survives the replacement",
                      wn_view_node_class_mask(view, stale, 0) == 0u);
                wn_document_destroy(second);
            }
            wn_view_destroy(view);
            free(second_blob);
        }
    }
    wn_document_destroy(document);
    free(blob);

    if (failures != 0) {
        printf("class_cascade_test: FAIL (%d/%d checks)\n", failures, checks);
        return 1;
    }
    printf("class_cascade_test: PASS (%d checks)\n", checks);
    return 0;
}
