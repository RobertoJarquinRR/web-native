/*
 * states.c - hover/press/selected state sweep for runtime_r2 --states.
 *
 * Renders one PNG per state plus the small machine-readable state report used
 * by the CSS state verifier.
 */
#include "tools/runtime/runtime_private.h"

#include <string.h>

int r2_run_states(const char *prefix, int node, int width, int height)
{
    char path[MAX_PATH];
    double layout_ms = 0.0, frame_ms = 0.0;
    const char *suffixes[4] = {"normal", "hover", "press", "selected"};

    if (node < 0 || node >= g_document->node_count || g_document->nodes[node].action == ACTION_NONE) {
        fprintf(stderr, "error: node %d is not interactive\n", node);
        return 1;
    }

    wn_core_set_state(g_core, 0, WN_STATE_HOVER, 0);
    wn_core_set_state(g_core, 0, WN_STATE_PRESS, 0);
    wn_core_set_state(g_core, 0, WN_STATE_SELECTED, 0);
    for (int state = 0; state < 4; ++state) {
        wn_core_set_state(g_core, node, WN_STATE_HOVER, state == 1);
        wn_core_set_state(g_core, node, WN_STATE_PRESS, state == 2);
        wn_core_set_state(g_core, node, WN_STATE_SELECTED, state == 3);
        snprintf(path, sizeof(path), "%s_%s.png", prefix, suffixes[state]);
        wchar_t wide[MAX_PATH];
        MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
        if (r2_render_core_png(width, height, wide, &layout_ms, &frame_ms) != 0) {
            return 1;
        }
        printf("state %-8s node=%d %-40s layout=%.3fms frame=%.3fms -> %s\n",
               suffixes[state], node, g_document->names[node], layout_ms, frame_ms, path);
    }

    /* Small machine-readable state report for verify.py. */
    snprintf(path, sizeof(path), "%s_states.json", prefix);
    FILE *f = fopen(path, "wb");
    if (f != NULL) {
        const Rect *r = &g_rects[node];
        fprintf(f, "{\n  \"node\": %d,\n  \"name\": ", node);
        r2_json_escape(f, g_document->names[node]);
        fprintf(f, ",\n  \"rect\": {\"x\": %.2f, \"y\": %.2f, \"w\": %.2f, \"h\": %.2f},\n",
                r->x, r->y, r->w, r->h);
        fprintf(f, "  \"colors\": {\n");
        fprintf(f, "    \"normal\": \"#%06X\",\n", g_document->nodes[node].background & 0xFFFFFFu);
        fprintf(f, "    \"hover\": \"#%06X\",\n", g_document->nodes[node].hover_bg & 0xFFFFFFu);
        fprintf(f, "    \"press\": \"#%06X\",\n", g_document->nodes[node].press_bg & 0xFFFFFFu);
        fprintf(f, "    \"selected\": \"#%06X\"\n", g_document->nodes[node].selected_bg & 0xFFFFFFu);
        fprintf(f, "  },\n  \"pngs\": [");
        for (int state = 0; state < 4; ++state) {
            snprintf(path, sizeof(path), "%s_%s.png", prefix, suffixes[state]);
            fprintf(f, "%s\n    ", state ? "," : "");
            r2_json_escape(f, path);
        }
        fprintf(f, "\n  ]\n}\n");
        fclose(f);
        printf("states: wrote %s_states.json\n", prefix);
    }

    r2_core_view_close();
    return 0;
}
