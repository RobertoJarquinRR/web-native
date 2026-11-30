/*
 * report.c - layout report, node summaries and dump helpers.
 *
 * The JSON report and the one-line summaries are the machine-readable surface
 * used by tests/verify.py; keep their field order and formatting stable.
 */
#include "tools/runtime/runtime_private.h"

#include <string.h>

const char *r2_kind_name(int kind)
{
    switch (kind) {
    case R2_NODE_FLEX: return "flex";
    case R2_NODE_TEXT: return "text";
    case R2_NODE_GRID: return "grid";
    case R2_NODE_IMAGE: return "image";
    case R2_NODE_INPUT: return "input";
    case R2_NODE_VIDEO: return "video";
    default: return "block";
    }
}

int r2_write_layout_report(const char *path, const int *widths, const int *heights,
                               int count)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        fprintf(stderr, "error: cannot open report %s\n", path);
        return 1;
    }
    fprintf(f, "{\n  \"generated_by\": \"runtime_r2.c\",\n  \"node_count\": %d,\n", g_document->node_count);
    fprintf(f, "  \"sizes\": [\n");
    for (int s = 0; s < count; ++s) {
        const int w = widths[s], h = heights[s];
        const int iterations = 100;
        double best = 1e9, total = 0.0;
        for (int it = 0; it < iterations; ++it) {
            double t0 = r2_now_ms();
            r2_layout_page((float)w, (float)h);
            double dt = r2_now_ms() - t0;
            total += dt;
            if (dt < best) best = dt;
        }
        r2_layout_page((float)w, (float)h);
        fprintf(f, "    {\n");
        fprintf(f, "      \"width\": %d,\n      \"height\": %d,\n", w, h);
        fprintf(f, "      \"layout_ms_best\": %.4f,\n      \"layout_ms_avg\": %.4f,\n",
                best, total / (double)iterations);
        fprintf(f, "      \"nodes\": [\n");
        for (int i = 0; i < g_document->node_count; ++i) {
            const Rect *r = &g_rects[i];
            fprintf(f, "        {\"id\": %d, \"name\": ", i);
            r2_json_escape(f, g_document->names[i]);
            fprintf(f, ", \"kind\": \"%s\", \"x\": %.2f, \"y\": %.2f, \"w\": %.2f, \"h\": %.2f}%s\n",
                    r2_kind_name(g_document->nodes[i].kind), r->x, r->y, r->w, r->h,
                    i + 1 < g_document->node_count ? "," : "");
        }
        fprintf(f, "      ]\n    }%s\n", s + 1 < count ? "," : "");
    }
    fprintf(f, "  ]\n}\n");
    fclose(f);
    printf("report: wrote %s (%d size(s), %d nodes each)\n", path, count, g_document->node_count);
    return 0;
}

static int name_is(const char *name, const char *exact)
{
    return strcmp(name, exact) == 0;
}

static int is_card_node(const char *name)
{
    const char *tag = "/div.cards/div.card";
    const char *at = strstr(name, tag);
    if (at == NULL) {
        return 0;
    }
    const char *tail = at + strlen(tag);
    if (*tail == '[') {
        ++tail;
        while (*tail >= '0' && *tail <= '9') {
            ++tail;
        }
        if (*tail == ']') {
            ++tail;
        }
    }
    return *tail == '\0';
}

void r2_print_layout_summary(float w, float h)
{
    int sidebar = -1, content = -1, header = -1, cards[8], card_count = 0;
    for (int i = 0; i < g_document->node_count; ++i) {
        const char *name = g_document->names[i];
        if (name_is(name, "body.root/div.sidebar")) sidebar = i;
        else if (name_is(name, "body.root/div.content")) content = i;
        else if (name_is(name, "body.root/div.content/div.header")) header = i;
        else if (is_card_node(name) && card_count < 8) {
            cards[card_count++] = i;
        }
    }
    printf("layout %gx%g:", w, h);
    if (sidebar >= 0) printf(" sidebar=[%.1f,%.1f,%.1f,%.1f]",
                             g_rects[sidebar].x, g_rects[sidebar].y,
                             g_rects[sidebar].w, g_rects[sidebar].h);
    if (content >= 0) printf(" content=[%.1f,%.1f,%.1f,%.1f]",
                             g_rects[content].x, g_rects[content].y,
                             g_rects[content].w, g_rects[content].h);
    if (header >= 0) printf(" header_w=%.1f", g_rects[header].w);
    printf(" cards_y=");
    for (int i = 0; i < card_count; ++i) {
        printf("%s%.1f", i ? "," : "", g_rects[cards[i]].y);
    }
    printf(" cards_w=");
    for (int i = 0; i < card_count; ++i) {
        printf("%s%.1f", i ? "," : "", g_rects[cards[i]].w);
    }
    printf("\n");
}

/* One line per scroll container, machine-readable for the pilot verifier. */
void r2_print_scroll_summary(void)
{
    for (int i = 0; i < g_document->node_count; ++i) {
        if (g_document->nodes[i].overflow != R2_OVERFLOW_SCROLL) {
            continue;
        }
        printf("scroll: node=%d name=%s rect=[%.1f,%.1f,%.1f,%.1f] "
               "offset=%.2f max=%.2f\n",
               i, g_document->names[i], g_rects[i].x, g_rects[i].y,
               g_rects[i].w, g_rects[i].h,
               wn_core_scroll_offset(g_core, i),
               wn_core_scroll_max(g_core, i));
    }
}
