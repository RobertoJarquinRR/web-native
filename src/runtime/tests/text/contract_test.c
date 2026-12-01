/*
 * contract_test.c - backend-independent text contracts.
 *
 * Every check runs against fake_text.c through wn_text_test_use_backend(), so
 * the contract logic exercises no DirectWrite and no fixture blob at run time.
 * The binary itself still compiles text_directwrite.cpp and wn_core.c, so it
 * links dwrite.lib and includes out/fixture/builtin_blob.h. What is locked here:
 *
 *   1. `max_width` in wn_text_ops.measure is a hint: the engine's greedy
 *      breaker owns line count, line width and node geometry.
 *   2. Greedy space breaking: exact slices, trailing spaces, overflow.
 *   3. `set_text` changes both measurement and the painted glyph geometry.
 *   4. Line layouts are keyed by text/family/size/weight/width (no bleed) and
 *      the cache counters behave.
 *   5. A failed line insert never consumes capacity or evicts a published
 *      entry (the probe finding, now without the real backend).
 *   6. A `set_text` relayout counts every flex child margin exactly once: the
 *      auto-height column grows by the text delta only, a bottom-aligned
 *      sibling moves by that delta (never by a margin sum), a tab keeps one
 *      4px count margin, and a second relayout is a no-op.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "document/wn_document_internal.h"
#include "text/text_runtime.h"
#include "wn_core.h"

/* Provided by fake_text.c; declared here so the test needs no extra header. */
const wn_text_ops *wn_text_fake(void);
const wn_text_ops *wn_text_fake_failing_init(void);
int wn_text_fake_failed_destroys(void);

#define FAKE "fake"
#define FAKE_SIZE 16.0f
#define FAKE_ADVANCE (FAKE_SIZE * 0.5f)      /* 8 px per codepoint */
#define FAKE_LINE (FAKE_SIZE * 1.25f)        /* 20 px line box */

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

static int near(float a, float b)
{
    return fabsf(a - b) < 0.01f;
}

/* Minimal two-node document: a block root with one text child. The document
 * stays alive for the whole run and is not tracked by the blob loader, so the
 * core never frees it. */
static wn_document g_doc;
static UiNode g_nodes[2];
static const char *const g_names[2] = {"body.root", "body.root/span.text"};

static wn_core *build_scene(void)
{
    memset(g_nodes, 0, sizeof(g_nodes));
    memset(&g_doc, 0, sizeof(g_doc));

    g_nodes[0].parent = -1;
    g_nodes[0].kind = R2_NODE_BLOCK;
    g_nodes[0].width = -1.0f;
    g_nodes[0].height = -1.0f;
    g_nodes[0].flex_shrink = 1.0f;
    g_nodes[0].opacity = 1.0f;

    g_nodes[1].parent = 0;
    g_nodes[1].kind = R2_NODE_TEXT;
    g_nodes[1].text = "aa bb";
    g_nodes[1].font_family = FAKE;
    g_nodes[1].font_size = FAKE_SIZE;
    g_nodes[1].font_weight = 400;
    g_nodes[1].text_color = 0xFF000000u;
    g_nodes[1].width = -1.0f;
    g_nodes[1].height = -1.0f;
    g_nodes[1].flex_shrink = 1.0f;
    g_nodes[1].opacity = 1.0f;

    g_doc.nodes = g_nodes;
    g_doc.node_count = 2;
    g_doc.names = g_names;
    g_doc.viewport_width = 320;
    g_doc.viewport_height = 200;
    g_doc.refs = WN_DOCUMENT_STATIC_REFS;

    return wn_core_create(&g_doc);
}

int main(void)
{
    const wn_text_line_layout *one;
    const wn_text_line_layout *wrapped;
    const wn_text_line_layout *long_word;
    const wn_text_line_layout *wide;
    const wn_text_line_layout *big;
    const wn_text_line_layout *again;
    const wn_text_line_layout *bold;
    const wn_text_line_layout *light;
    const wn_text_line_layout *medium;
    wn_text_metrics hint;
    wn_text_metrics plain;
    wn_text_metrics measured;
    wn_text_glyph glyphs[8];
    wn_text_shaped shaped;
    wn_text_bitmap bitmap;
    unsigned char pixels[4];
    char face[96];
    wn_core *core;

    wn_text_test_use_backend(wn_text_fake());

    /* ------------------------------------------------ fake backend metrics */
    memset(&shaped, 0, sizeof(shaped));
    check("fake shapes one glyph per codepoint",
          wn_text_shape_string("aa bb", FAKE, FAKE_SIZE, 400, glyphs, 8, &shaped) == 0 &&
              shaped.glyph_count == 5);
    check("fake advances are half the font size",
          shaped.glyph_count == 5 && near(glyphs[0].advance, FAKE_ADVANCE) &&
              near(glyphs[4].x, 4.0f * FAKE_ADVANCE));
    memset(&bitmap, 0, sizeof(bitmap));
    memset(pixels, 0, sizeof(pixels));
    check("fake rasterizes a 2x2 bitmap with ink",
          wn_text_rasterize_glyph(FAKE, FAKE_SIZE, 400, glyphs[0].glyph, pixels,
                                  (int)sizeof(pixels), &bitmap) == 0 &&
              bitmap.width == 2 && bitmap.height == 2 &&
              (int)pixels[0] + (int)pixels[1] + (int)pixels[2] + (int)pixels[3] > 0);
    check("fake claims only its own family",
          wn_text_resolve_family("nope, fake", face, (int)sizeof(face)) == 0 &&
              strcmp(face, FAKE) == 0);

    /* ------------------------------- 1. the backend hint is ignored by layout */
    memset(&hint, 0, sizeof(hint));
    check("the fake lies when asked for a width",
          wn_text_measure_string("aa bb", FAKE, FAKE_SIZE, 400, 1000.0f, &hint) == 0 &&
              near(hint.width, 1000.0f));
    check("the fake hint would report three line boxes",
          near(hint.height, 3.0f * FAKE_LINE));
    memset(&plain, 0, sizeof(plain));
    check("without a hint the fake measures its own advances",
          wn_text_measure_string("aa bb", FAKE, FAKE_SIZE, 400, 0.0f, &plain) == 0 &&
              near(plain.width, 5.0f * FAKE_ADVANCE) && near(plain.height, FAKE_LINE));

    one = wn_text_line_layout_get("aa bb", FAKE, FAKE_SIZE, 400, 1000.0f);
    check("a string that fits stays on one line despite the hint",
          one != NULL && one->line_count == 1);
    check("engine line width comes from advances, not max_width",
          one != NULL && near(one->width, 40.0f));
    check("engine line box comes from the meter, not the hint",
          one != NULL && near(one->line_height, FAKE_LINE) &&
              near(one->height, FAKE_LINE));
    check("engine metrics disagree with the hint on purpose",
          one != NULL && hint.width > one->width + 1.0f &&
              hint.height > one->height + 1.0f);

    /* ------------------------------------------- 2. greedy space breaking */
    wrapped = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 400, 45.0f);
    check("two words fit at 45px -> two lines",
          wrapped != NULL && wrapped->line_count == 2);
    if (wrapped != NULL && wrapped->line_count == 2) {
        check("first slice is \"aa bb\"", strcmp(wrapped->lines[0].text, "aa bb") == 0);
        check("first slice spans bytes 0..5",
              wrapped->lines[0].start == 0 && wrapped->lines[0].end == 5);
        check("first slice is 40px wide", near(wrapped->lines[0].width, 40.0f));
        check("second slice is \"cc\"", strcmp(wrapped->lines[1].text, "cc") == 0);
        check("second slice spans bytes 6..8",
              wrapped->lines[1].start == 6 && wrapped->lines[1].end == 8);
        check("second slice is 16px wide", near(wrapped->lines[1].width, 16.0f));
        check("wrapped width is the widest line", near(wrapped->width, 40.0f));
        check("wrapped height is lines * line box", near(wrapped->height, 2.0f * FAKE_LINE));
    }

    long_word = wn_text_line_layout_get("abcdefghij", FAKE, FAKE_SIZE, 400, 45.0f);
    check("a word wider than the box overflows on one line",
          long_word != NULL && long_word->line_count == 1);
    check("the overflowing word keeps its advance width",
          long_word != NULL && near(long_word->width, 80.0f) &&
              long_word->width > 45.0f);

    wide = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 400, 400.0f);
    check("a wide box keeps the same string on one line",
          wide != NULL && wide->line_count == 1 && near(wide->width, 64.0f));

    /* -------------------------------- 3. set_text drives measurement and paint */
    core = build_scene();
    check("minimal core created", core != NULL);
    if (core != NULL) {
        const wn_rect *rects = wn_core_rects(core, NULL);
        const wn_display_list *list;
        int glyph_vertices;

        check("text child is node 1", wn_core_node_is_text(core, 1) == 1);
        check("layout sizes text by the engine advance", near(rects[1].w, 40.0f));
        check("layout sizes the box by one line, not three",
              near(rects[1].h, FAKE_LINE));

        wn_core_build_display_list(core);
        list = wn_core_display_list(core);
        glyph_vertices = list != NULL ? list->glyph_vertex_count : 0;
        check("initial text paints 5 glyph quads", glyph_vertices == 5 * 6);
        check("painted quads have area",
              list != NULL && glyph_vertices >= 6 &&
                  list->glyph_vertices[1].x > list->glyph_vertices[0].x &&
                  list->glyph_vertices[5].y < list->glyph_vertices[0].y);
        check("painted glyphs use a batch", list != NULL && list->glyph_batch_count >= 1);

        check("set_text accepts a longer override",
              wn_core_set_text(core, 1, "webnative runtime engine") == 0);
        check("node_text reports the override",
              wn_core_node_text(core, 1) != NULL &&
                  strcmp(wn_core_node_text(core, 1), "webnative runtime engine") == 0);
        wn_core_relayout(core);
        rects = wn_core_rects(core, NULL);
        check("the laid-out rect grows with the override",
              near(rects[1].w, 24.0f * FAKE_ADVANCE) &&
                  rects[1].w > 40.0f);
        check("the override still ignores the backend hint",
              near(rects[1].h, FAKE_LINE));
        wn_core_build_display_list(core);
        list = wn_core_display_list(core);
        check("the display list paints the new glyph count",
              list != NULL && list->glyph_vertex_count == 24 * 6);

        check("set_text restores the original",
              wn_core_set_text(core, 1, "aa bb") == 0);
        wn_core_relayout(core);
        rects = wn_core_rects(core, NULL);
        wn_core_build_display_list(core);
        list = wn_core_display_list(core);
        check("restoring shrinks the rect back", near(rects[1].w, 40.0f));
        check("restoring paints 5 glyph quads again",
              list != NULL && list->glyph_vertex_count == 5 * 6);
    }

    /* ----------------------------------------- 4. cache isolation and stats */
    wn_text_test_use_backend(wn_text_fake());
    {
        wn_text_cache_stats stats;

        memset(&stats, 0, sizeof(stats));
        wn_text_runtime_cache_stats(&stats);
        check("the hook starts the backend stats cold",
              stats.hits == 0 && stats.misses == 0 && stats.evictions == 0);
        check("the hook starts the miss counter cold",
              wn_text_runtime_cache_misses() == 0);

        wrapped = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 400, 45.0f);
        wide = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 400, 400.0f);
        big = wn_text_line_layout_get("aa bb cc", FAKE, 32.0f, 400, 90.0f);
        bold = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 700, 45.0f);
        light = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 300, 45.0f);
        medium = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 500, 45.0f);
        again = wn_text_line_layout_get("aa bb cc", FAKE, FAKE_SIZE, 400, 45.0f);

        check("narrow layout wraps", wrapped != NULL && wrapped->line_count == 2);
        check("wide layout stays on one line",
              wide != NULL && wide->line_count == 1 && near(wide->width, 64.0f));
        check("a bigger size uses the bigger advance",
              big != NULL && big->line_count == 2 &&
                  near(big->lines[0].width, 80.0f) && near(big->line_height, 40.0f));
        check("weight is part of the layout key",
              bold != NULL && bold != wrapped && bold->line_count == 2);
        check("every requested weight gets its own layout entry",
              light != NULL && medium != NULL && light != wrapped && medium != wrapped &&
                  light != bold && medium != bold && light != medium);
        check("weight-keyed entries keep the same fake metrics",
              light != NULL && medium != NULL && near(light->width, medium->width) &&
                  near(light->line_height, medium->line_height));
        check("repeating a key returns the same entry", again == wrapped);
        check("the hit does not disturb the wide layout",
              wide != NULL && wide->line_count == 1 && near(wide->width, 64.0f));
        check("the hit keeps the narrow slices",
              again != NULL && again->line_count == 2 &&
                  strcmp(again->lines[1].text, "cc") == 0);

        memset(&stats, 0, sizeof(stats));
        wn_text_runtime_cache_stats(&stats);
        check("backend stats stay sane (misses only, no evictions)",
              stats.hits == 0 && stats.misses > 0 && stats.evictions == 0);
        check("cache_misses agrees with cache_stats",
              wn_text_runtime_cache_misses() == stats.misses);
    }

    /* ------------------ 5. failed inserts keep published line entries alive */
    wn_text_test_use_backend(wn_text_fake());
    {
        const wn_text_line_layout *saved[512];
        char warm_names[512][24];
        char storm_name[32];
        int filled = 0;
        int failed = 1;
        int survivors = 0;
        int added_ok = 1;
        int kept = 0;
        const wn_text_line_layout *added[8];
        char added_names[8][24];

        for (int i = 0; i < 512; ++i) {
            snprintf(warm_names[i], sizeof(warm_names[i]), "warm-line-%03d", i);
            saved[i] = wn_text_line_layout_get(warm_names[i], FAKE, FAKE_SIZE, 400, 0.0f);
            if (saved[i] != NULL) {
                filled += 1;
            }
        }
        check("line cache warms to 512 entries", filled == 512);

        wn_text_test_fail_next_lines(600);
        for (int i = 0; i < 600; ++i) {
            snprintf(storm_name, sizeof(storm_name), "warm-fail-%03d", i);
            if (wn_text_line_layout_get(storm_name, FAKE, FAKE_SIZE, 400, 0.0f) != NULL) {
                failed = 0;
            }
        }
        check("600 injected line failures all fail", failed);

        /* Reverse order: if a failed insert had flushed the cache, these
         * lookups would rebuild the entries in reverse and land in different
         * slots, so pointer identity could not match by accident. */
        for (int i = 511; i >= 0; --i) {
            if (wn_text_line_layout_get(warm_names[i], FAKE, FAKE_SIZE, 400, 0.0f) ==
                saved[i]) {
                survivors += 1;
            }
        }
        printf("  warm line cache survivors=%d/512 after 600 failures\n", survivors);
        check("no failed insert evicts a published line entry", survivors == 512);

        for (int i = 0; i < 8; ++i) {
            snprintf(added_names[i], sizeof(added_names[i]), "warm-after-%d", i);
            added[i] = wn_text_line_layout_get(added_names[i], FAKE, FAKE_SIZE, 400, 0.0f);
            if (added[i] == NULL) {
                added_ok = 0;
            }
        }
        check("valid inserts still work after the failure storm", added_ok);
        for (int i = 0; i < 8; ++i) {
            if (wn_text_line_layout_get(added_names[i], FAKE, FAKE_SIZE, 400, 0.0f) ==
                added[i]) {
                kept += 1;
            }
        }
        check("the post-storm inserts stay cached", kept == 8);
    }

    /* ---- 6. a set_text relayout keeps every flex margin counted once ---- */
    {
        /* The reported shape: a bottom-aligned, auto-height column (a row
         * parent with align:end) whose children carry different top/bottom
         * margins, plus a tab row whose count block carries margin-left. A
         * margin counted in the flex outer size twice, or again in the
         * placement cursor, changes these numbers. */
        static UiNode hero_nodes[7];
        static UiNode tab_nodes[6];
        static wn_document hero_doc;
        static wn_document tab_doc;
        static const char *const hero_names[7] = {
            "body.root", "body.root/inner", "body.root/inner/copy",
            "body.root/inner/copy/a", "body.root/inner/copy/b",
            "body.root/inner/copy/c", "body.root/inner/copy/d"};
        static const char *const tab_names[6] = {
            "body.tab", "body.tab/tabs", "body.tab/tabs/tab",
            "body.tab/tabs/tab/label", "body.tab/tabs/tab/count",
            "body.tab/tabs/tab/count/text"};
        static const char *const words[4] = {"one", "two", "three", "Alpha"};
        static const float margins[4][4] = {
            {12.0f, 14.0f, 13.0f, 15.0f},
            {16.0f, 10.0f, 9.0f, 11.0f},
            {5.0f, 6.0f, 7.0f, 8.0f},
            {4.0f, 3.0f, 2.0f, 1.0f}};
        wn_core *hero;
        wn_rect settled[7];
        const wn_rect *r;
        int count = 0;
        int i;

        memset(hero_nodes, 0, sizeof(hero_nodes));
        memset(tab_nodes, 0, sizeof(tab_nodes));
        for (i = 0; i < 7; ++i) {
            hero_nodes[i].parent = -1;
            hero_nodes[i].kind = R2_NODE_BLOCK;
            hero_nodes[i].width = -1.0f;
            hero_nodes[i].height = -1.0f;
            hero_nodes[i].flex_shrink = 1.0f;
            hero_nodes[i].flex_basis = -1.0f;
            hero_nodes[i].opacity = 1.0f;
        }
        hero_nodes[0].width = 400.0f;
        hero_nodes[0].height = 300.0f;
        hero_nodes[1].parent = 0;
        hero_nodes[1].kind = R2_NODE_FLEX;
        hero_nodes[1].direction = 0;
        hero_nodes[1].justify = JUSTIFY_START;
        hero_nodes[1].align = ALIGN_END;
        hero_nodes[1].width = 400.0f;
        hero_nodes[1].height = 300.0f;
        hero_nodes[2].parent = 1;
        hero_nodes[2].kind = R2_NODE_FLEX;
        hero_nodes[2].direction = 1;
        hero_nodes[2].justify = JUSTIFY_START;
        hero_nodes[2].align = ALIGN_STRETCH;
        hero_nodes[2].width = 200.0f;
        hero_nodes[2].height = -1.0f;
        for (i = 0; i < 4; ++i) {
            int id = 3 + i;
            hero_nodes[id].parent = 2;
            hero_nodes[id].kind = R2_NODE_TEXT;
            hero_nodes[id].text = words[i];
            hero_nodes[id].font_family = FAKE;
            hero_nodes[id].font_size = FAKE_SIZE;
            hero_nodes[id].font_weight = 400;
            hero_nodes[id].text_color = 0xFF000000u;
            hero_nodes[id].width = -1.0f;
            hero_nodes[id].height = -1.0f;
            hero_nodes[id].margin[0] = margins[i][0];
            hero_nodes[id].margin[1] = margins[i][1];
            hero_nodes[id].margin[2] = margins[i][2];
            hero_nodes[id].margin[3] = margins[i][3];
        }
        hero_doc.nodes = hero_nodes;
        hero_doc.node_count = 7;
        hero_doc.names = hero_names;
        hero_doc.viewport_width = 400;
        hero_doc.viewport_height = 300;
        hero_doc.refs = WN_DOCUMENT_STATIC_REFS;

        hero = wn_core_create(&hero_doc);
        check("flex margin scene builds", hero != NULL);
        if (hero != NULL) {
            wn_core_resize(hero, 400, 300);
            r = wn_core_rects(hero, &count);
            /* 4 x 20px of text plus 12+13, 16+9, 5+7 and 4+2 of margins. */
            check("a column flex counts each child margin once in its height",
                  count == 7 && near(r[2].h, 148.0f));
            check("children stack with one top margin each",
                  near(r[3].y - r[2].y, 12.0f) &&
                  near(r[4].y - r[2].y, 61.0f) &&
                  near(r[5].y - r[2].y, 95.0f) &&
                  near(r[6].y - r[2].y, 126.0f));
            check("the auto-height column is bottom-aligned in its row",
                  near(r[2].y, 152.0f));
            memcpy(settled, r, sizeof(settled));

            check("set_text accepts a wrapping replacement",
                  wn_core_set_text(hero, 4, "aaaaaaaa aaaaaaaa aaaaaaaa aaaaaaaa") == 0);
            wn_core_relayout(hero);
            r = wn_core_rects(hero, &count);
            /* Two lines at the 179px stretched width: +20px, nothing else. */
            check("the changed node grows by exactly the text delta",
                  near(r[4].h, 40.0f) && near(r[4].h - settled[4].h, 20.0f));
            check("the flex column grows by exactly the text delta",
                  near(r[2].h, 168.0f) && near(r[2].h - settled[2].h, 20.0f));
            check("sibling sizes never change on a text relayout",
                  near(r[3].w, settled[3].w) && near(r[3].h, settled[3].h) &&
                  near(r[5].w, settled[5].w) && near(r[5].h, settled[5].h) &&
                  near(r[6].w, settled[6].w) && near(r[6].h, settled[6].h));
            /* The column grew upwards: a child above the change moves up by
             * the delta, a child below keeps its absolute y, and the changed
             * node keeps its bottom edge. Nothing moves by a margin sum. */
            check("the child above shifts by the text delta",
                  near(r[3].y - settled[3].y, -20.0f));
            check("children below the change keep their absolute y",
                  near(r[5].y, settled[5].y) && near(r[6].y, settled[6].y));
            check("the changed node grows upwards, keeping its bottom edge",
                  near(r[4].y - settled[4].y, -20.0f) &&
                  near((r[4].y + r[4].h) - (settled[4].y + settled[4].h), 0.0f));
            memcpy(settled, r, sizeof(settled));
            wn_core_relayout(hero);
            r = wn_core_rects(hero, &count);
            check("a second relayout changes nothing",
                  count == 7 && memcmp(settled, r, sizeof(settled)) == 0);
            wn_core_destroy(hero);
        }

        /* The tab shape: margin-left on the count block is one gap, never two. */
        for (i = 0; i < 6; ++i) {
            tab_nodes[i].parent = -1;
            tab_nodes[i].kind = R2_NODE_BLOCK;
            tab_nodes[i].width = -1.0f;
            tab_nodes[i].height = -1.0f;
            tab_nodes[i].flex_shrink = 1.0f;
            tab_nodes[i].flex_basis = -1.0f;
            tab_nodes[i].opacity = 1.0f;
        }
        tab_nodes[0].width = 400.0f;
        tab_nodes[0].height = 60.0f;
        tab_nodes[1].parent = 0;
        tab_nodes[1].kind = R2_NODE_FLEX;
        tab_nodes[1].direction = 0;
        tab_nodes[1].justify = JUSTIFY_START;
        tab_nodes[1].align = ALIGN_START;
        tab_nodes[1].width = 400.0f;
        tab_nodes[1].height = 40.0f;
        tab_nodes[2].parent = 1;
        tab_nodes[2].kind = R2_NODE_FLEX;
        tab_nodes[2].direction = 0;
        tab_nodes[2].justify = JUSTIFY_START;
        tab_nodes[2].align = ALIGN_CENTER;
        tab_nodes[2].height = 34.0f;
        tab_nodes[2].padding[1] = 12.0f;
        tab_nodes[2].padding[3] = 12.0f;
        tab_nodes[3].parent = 2;
        tab_nodes[3].kind = R2_NODE_TEXT;
        tab_nodes[3].text = "Tab";
        tab_nodes[3].font_family = FAKE;
        tab_nodes[3].font_size = FAKE_SIZE;
        tab_nodes[3].font_weight = 400;
        tab_nodes[3].text_color = 0xFF000000u;
        tab_nodes[4].parent = 2;
        tab_nodes[4].margin[3] = 4.0f;
        tab_nodes[5].parent = 4;
        tab_nodes[5].kind = R2_NODE_TEXT;
        tab_nodes[5].text = "12";
        tab_nodes[5].font_family = FAKE;
        tab_nodes[5].font_size = FAKE_SIZE;
        tab_nodes[5].font_weight = 400;
        tab_nodes[5].text_color = 0xFF000000u;
        tab_doc.nodes = tab_nodes;
        tab_doc.node_count = 6;
        tab_doc.names = tab_names;
        tab_doc.viewport_width = 400;
        tab_doc.viewport_height = 60;
        tab_doc.refs = WN_DOCUMENT_STATIC_REFS;
        {
            wn_core *tabs = wn_core_create(&tab_doc);
            check("tab margin scene builds", tabs != NULL);
            if (tabs != NULL) {
                float tab_w;
                wn_core_resize(tabs, 400, 60);
                r = wn_core_rects(tabs, &count);
                tab_w = r[2].w;
                /* 12px padding + 24px label + one 4px margin + 16px count. */
                check("the count margin is one 4px slot after the label",
                      near(r[4].x - r[2].x, 40.0f));
                check("set_text accepts a longer count",
                      wn_core_set_text(tabs, 5, "123") == 0);
                wn_core_relayout(tabs);
                r = wn_core_rects(tabs, &count);
                check("the tab grows by the text delta only",
                      near(r[2].w - tab_w, 8.0f));
                check("the count margin keeps its single slot",
                      near(r[4].x - r[2].x, 40.0f));
                wn_core_destroy(tabs);
            }
        }
    }

    if (core != NULL) {
        wn_core_destroy(core);
    }

    /* ------------------- a failing init must destroy the context it assigned */
    wn_text_test_use_backend(wn_text_fake_failing_init());
    check("a failed init destroys the context it assigned",
          wn_text_fake_failed_destroys() == 1);
    check("a failed init leaves layout unavailable",
          wn_text_line_layout_get("aa", FAKE, FAKE_SIZE, 400, 0.0f) == NULL);

    /* -------------------------------------------- NULL restores unavailability */
    wn_text_test_use_backend(NULL);
    memset(&measured, 0, sizeof(measured));
    check("the NULL hook fails measurement closed",
          wn_text_measure_string("aa", FAKE, FAKE_SIZE, 400, 0.0f, &measured) != 0);
    check("the NULL hook leaves layout unavailable",
          wn_text_line_layout_get("aa", FAKE, FAKE_SIZE, 400, 0.0f) == NULL);

    if (failures != 0) {
        printf("contract_test: FAIL (%d checks, %d failed)\n", checks, failures);
        return 1;
    }
    printf("contract_test: PASS (%d checks)\n", checks);
    return 0;
}
