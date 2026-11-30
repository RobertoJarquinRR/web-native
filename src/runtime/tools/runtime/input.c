/*
 * input.c - the 10-stage text input demo (--input).
 *
 * Drives pointer, keyboard, selection and clipboard through the core input
 * API and records one PNG plus a JSON state per stage.
 */
#include "tools/runtime/runtime_private.h"

#include <string.h>

static int input_stage(FILE *report, const char *prefix, int stage,
                       const char *action, int node, int value_changes)
{
    char path[MAX_PATH];
    wchar_t wide[MAX_PATH];
    double layout_ms = 0.0;
    double frame_ms = 0.0;
    wn_input_state state;
    const wn_display_list *list;

    snprintf(path, sizeof(path), "%s_%02d.png", prefix, stage);
    MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH);
    if (r2_render_core_png(480, 240, wide, &layout_ms, &frame_ms) != 0) {
        fprintf(stderr, "error: input stage %d render failed\n", stage);
        return 1;
    }
    if (wn_core_input_state(g_core, node, &state) != 0) {
        fprintf(stderr, "error: input state failed\n");
        return 1;
    }
    list = wn_core_display_list(g_core);
    printf("input: stage=%d action=%s value=\"%s\" cursor=%d anchor=%d focus=%d "
           "caret=%.2f sel=(%.2f,%.2f) scroll=%.2f glyphs=%d layout=%.3fms\n",
           stage, action, state.value, state.cursor, state.anchor, state.focused,
           state.caret_x, state.selection_x0, state.selection_x1, state.scroll,
           list != NULL ? list->glyph_vertex_count : 0, layout_ms);
    fflush(stdout);
    fprintf(report,
            "%s{\"stage\":%d,\"action\":\"%s\",\"value\":",
            stage == 0 ? "" : ",\n    ", stage, action);
    r2_json_escape(report, state.value);
    fprintf(report,
            ",\"cursor\":%d,\"anchor\":%d,\"focused\":%d,"
            "\"caret_x\":%.3f,\"selection_x0\":%.3f,\"selection_x1\":%.3f,"
            "\"scroll\":%.3f,\"baseline\":%.3f,\"line_height\":%.3f,"
            "\"rect\":{\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f},"
            "\"content\":{\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f},"
            "\"value_changes\":%d,\"glyph_vertices\":%d,\"png\":",
            state.cursor, state.anchor, state.focused, state.caret_x,
            state.selection_x0, state.selection_x1, state.scroll, state.baseline,
            state.line_height, state.rect.x, state.rect.y, state.rect.w, state.rect.h,
            state.content.x, state.content.y, state.content.w, state.content.h,
            value_changes, list != NULL ? list->glyph_vertex_count : 0);
    r2_json_escape(report, path);
    fputc('}', report);
    return 0;
}

static int input_type(int node, const char *text, int *value_changes)
{
    int i;
    for (i = 0; text[i] != '\0'; ++i) {
        int changed = 0;
        int visual = 0;
        if (wn_core_input_char(g_core, (uint32_t)(unsigned char)text[i],
                               &changed, &visual) < 0) {
            return -1;
        }
        if (changed) {
            ++*value_changes;
        }
    }
    return node;
}

static int input_key(int node, int key, uint32_t mods, int *value_changes)
{
    int changed = 0;
    int visual = 0;
    if (wn_core_input_key(g_core, key, mods, &changed, &visual) < 0) {
        return -1;
    }
    if (changed) {
        ++*value_changes;
    }
    return node;
}

int r2_run_input(const char *prefix)
{

    FILE *report = NULL;
    char report_path[MAX_PATH];
    int node;
    int value_changes = 0;
    wn_rect rect;
    wn_input_state state;
    char clipboard[256];
    int copied;
    int paste_changed = 0;
    int paste_visual = 0;
    int rc = 1;

    if (g_core == NULL || prefix == NULL || prefix[0] == '\0') {
        fprintf(stderr, "error: --input needs an output prefix\n");
        return 1;
    }
    node = wn_core_find_node(g_core, "body.root/div.bar/input#search.search");
    if (node < 0) {
        node = wn_core_find_node(g_core, "input#search.search");
    }
    if (node < 0 || !wn_core_node_is_input(g_core, node)) {
        fprintf(stderr, "error: --input fixture has no input#search\n");
        return 1;
    }
    snprintf(report_path, sizeof(report_path), "%s_report.json", prefix);
    report = fopen(report_path, "wb");
    if (report == NULL) {
        fprintf(stderr, "error: cannot create %s\n", report_path);
        return 1;
    }
    {
        wn_rect content;
        if (wn_core_input_state(g_core, node, &state) != 0) {
            goto done;
        }
        content = state.content;
        fprintf(report,
                "{\n  \"fixture\": \"tests/input/page\",\n"
                "  \"viewport\": {\"width\": 480, \"height\": 240},\n"
                "  \"node\": %d,\n  \"field\": \"input#search\",\n"
                "  \"max_length\": %d,\n  \"stages\": [\n    ",
                node, state.max_length);
        (void)content;
    }

    if (input_stage(report, prefix, 0, "initial", node, value_changes) != 0) goto done;

    rect = wn_core_rects(g_core, NULL)[node];
    wn_core_pointer_down(g_core, rect.x + rect.w - 12.0f, rect.y + rect.h * 0.5f);
    wn_core_pointer_up(g_core, rect.x + rect.w - 12.0f, rect.y + rect.h * 0.5f);
    if (input_stage(report, prefix, 1, "click focuses", node, value_changes) != 0) goto done;

    if (input_type(node, "abc", &value_changes) < 0) goto done;
    if (input_stage(report, prefix, 2, "type abc", node, value_changes) != 0) goto done;

    /* Caret by click: Home+Right leaves the caret after 'a'; click 6 px past
     * that boundary to land after 'b', then insert X -> "abXc". */
    if (input_key(node, WN_KEY_HOME, 0, &value_changes) < 0) goto done;
    if (input_key(node, WN_KEY_RIGHT, 0, &value_changes) < 0) goto done;
    if (wn_core_input_state(g_core, node, &state) != 0) goto done;
    wn_core_pointer_down(g_core, state.caret_x + 6.0f, rect.y + rect.h * 0.5f);
    wn_core_pointer_up(g_core, state.caret_x + 6.0f, rect.y + rect.h * 0.5f);
    if (input_type(node, "X", &value_changes) < 0) goto done;
    if (input_stage(report, prefix, 3, "click caret + insert X", node,
                    value_changes) != 0) goto done;

    if (input_key(node, WN_KEY_BACKSPACE, 0, &value_changes) < 0) goto done;
    if (input_stage(report, prefix, 4, "backspace", node, value_changes) != 0) goto done;

    if (input_key(node, WN_KEY_HOME, 0, &value_changes) < 0) goto done;
    if (input_key(node, WN_KEY_RIGHT, WN_KEY_MOD_SHIFT, &value_changes) < 0) goto done;
    if (input_key(node, WN_KEY_RIGHT, WN_KEY_MOD_SHIFT, &value_changes) < 0) goto done;
    if (input_stage(report, prefix, 5, "shift selection", node,
                    value_changes) != 0) goto done;

    copied = wn_core_input_copy(g_core, clipboard, (int)sizeof(clipboard));
    printf("input: copy selection = \"%s\" (%d bytes)\n", clipboard, copied);
    fflush(stdout);
    if (input_key(node, WN_KEY_END, 0, &value_changes) < 0) goto done;
    if (wn_core_input_paste(g_core, clipboard, &paste_changed, &paste_visual) < 0) goto done;
    if (paste_changed) {
        ++value_changes;
    }
    if (input_stage(report, prefix, 6, "copy + paste", node,
                    value_changes) != 0) goto done;

    if (wn_core_input_select_all(g_core, NULL) < 0) goto done;
    if (input_key(node, WN_KEY_DELETE, 0, &value_changes) < 0) goto done;
    if (input_stage(report, prefix, 7, "select all + delete", node,
                    value_changes) != 0) goto done;

    if (input_type(node, "0123456789abcd", &value_changes) < 0) goto done;
    if (input_stage(report, prefix, 8, "max_length clamps at 12", node,
                    value_changes) != 0) goto done;

    if (input_key(node, WN_KEY_ESCAPE, 0, &value_changes) < 0) goto done;
    if (input_stage(report, prefix, 9, "escape blurs", node,
                    value_changes) != 0) goto done;

    fprintf(report, "\n  ]\n}\n");
    rc = 0;

done:
    if (rc != 0 && report != NULL) {
        fprintf(report, "\n  ]\n}\n");
    }
    if (report != NULL) {
        fclose(report);
    }
    r2_core_view_close();
    return rc;
}
