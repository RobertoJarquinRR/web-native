/*
 * runtime_r2.c - reference driver for the R2 core: CLI parsing, document/core
 * lifetime and the run-mode dispatch. The report shapes and demos live in
 * the tools/runtime sources; this file is the small entry point.
 *
 * Usage:
 *   runtime_r2.exe --render 960 640 out.png
 *   runtime_r2.exe --render 960x640 out.png [--hover ID] [--press ID] [--selected ID]
 *   runtime_r2.exe --states out_prefix [--node ID] [--size 960x640]
 *   runtime_r2.exe --report layout_report.json [--sizes 960x640,720x640,560x640]
 *   runtime_r2.exe --dynamic out_prefix        (11-stage Dynamic UI v0 demo)
 *   runtime_r2.exe --input out_prefix          (10-stage text input v1 demo)
 *   runtime_r2.exe --frames 30 [--resize-demo] [--input-demo]
 *   runtime_r2.exe                      (window; Esc blurs an input, else closes)
 */

#include "tools/runtime/runtime_private.h"

#include <objbase.h>
#include <stdlib.h>
#include <string.h>

#if WN_WGPU
#include <wgpu.h>
#endif

#if WN_WGPU
static void fprint_view(FILE *stream, WGPUStringView view)
{
    if (view.data == NULL || view.length == 0) {
        fputs("(none)", stream);
    } else if (view.length == WGPU_STRLEN) {
        fputs(view.data, stream);
    } else {
        int n = view.length > 4096 ? 4096 : (int)view.length;
        fprintf(stream, "%.*s", n, view.data);
    }
}

static void print_view(const char *label, WGPUStringView view)
{
    fputs(label, stdout);
    fprint_view(stdout, view);
}

/* --------------------------------------------------------------- callbacks */

static void on_log(WGPULogLevel level, WGPUStringView message, void *userdata)
{
    (void)userdata;
    if (level <= WGPULogLevel_Warn) {
        fprintf(stderr, "[wgpu %d] ", (int)level);
        fprint_view(stderr, message);
        fputc('\n', stderr);
        fflush(stderr);
    }
}
#endif /* WN_WGPU */

static int parse_size_list(const char *text, int *widths, int *heights, int max_count)
{
    int count = 0;
    char buffer[512];
    snprintf(buffer, sizeof(buffer), "%s", text);
    char *save = NULL;
    for (char *token = strtok_s(buffer, ",", &save); token != NULL;
         token = strtok_s(NULL, ",", &save)) {
        int w = 0, h = 0;
        if (r2_parse_size(token, &w, &h) != 0) {
            fprintf(stderr, "error: bad size '%s' (expected WxH)\n", token);
            return -1;
        }
        if (count < max_count) {
            widths[count] = w;
            heights[count] = h;
            ++count;
        }
    }
    return count;
}

int main(int argc, char **argv)
{
    int exit_code = 1;
    int mode_render = 0, mode_states = 0, mode_report = 0, mode_dump = 0, mode_dynamic = 0;
    int mode_input = 0;
    const char *dynamic_prefix = "dynamic";
    const char *input_prefix = "input";
    int render_w = 0, render_h = 0;
    const char *render_path = "out.png";
    const char *states_prefix = "state";
    const char *report_path = "layout_report.json";
    int state_node = -1;
    int width_arg = 0, height_arg = 0;
    int default_sizes = 1;
    int widths[8] = {960, 720, 560, 0, 0, 0, 0, 0};
    int heights[8] = {640, 640, 640, 0, 0, 0, 0, 0};
    int size_count = 3;
    const char *document_path = NULL;
    const wn_document *document = NULL;
    int focus_node = -1;
    int select_all = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    SetProcessDPIAware();
#if WN_WGPU
    wgpuSetLogLevel(WGPULogLevel_Warn);
    wgpuSetLogCallback(on_log, NULL);
#endif

    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--document") == 0) {
            document_path = argv[i + 1];
        }
    }
    document = document_path != NULL ? wn_document_load_blob(document_path)
                                     : wn_document_builtin();
    if (document == NULL) {
        fprintf(stderr, "error: %s\n", wn_last_error() != NULL ? wn_last_error() : "no document");
        exit_code = 1;
        goto done;
    }
    g_document = document;
    render_w = document->viewport_width;
    render_h = document->viewport_height;
    g_core = wn_core_create(document);
    if (g_core == NULL) {
        fprintf(stderr, "error: wn_core_create failed\n");
        exit_code = 1;
        goto done;
    }

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--render") == 0) {
            mode_render = 1;
            if (i + 1 < argc && strchr(argv[i + 1], 'x') != NULL) {
                if (r2_parse_size(argv[i + 1], &render_w, &render_h) != 0) {
                    fprintf(stderr, "error: bad --render size\n");
                    return 1;
                }
                if (i + 2 >= argc) {
                    fprintf(stderr, "error: --render needs an output path\n");
                    return 1;
                }
                render_path = argv[i + 2];
                i += 2;
            } else {
                if (i + 3 >= argc) {
                    fprintf(stderr, "error: --render needs W H out.png\n");
                    return 1;
                }
                render_w = atoi(argv[i + 1]);
                render_h = atoi(argv[i + 2]);
                render_path = argv[i + 3];
                i += 3;
            }
        } else if (strcmp(argv[i], "--states") == 0) {
            mode_states = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                states_prefix = argv[++i];
            }
        } else if (strcmp(argv[i], "--node") == 0 && i + 1 < argc) {
            state_node = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--hover") == 0 && i + 1 < argc) {
            r2_set_state_from_arg(WN_STATE_HOVER, atoi(argv[++i]));
        } else if (strcmp(argv[i], "--press") == 0 && i + 1 < argc) {
            r2_set_state_from_arg(WN_STATE_PRESS, atoi(argv[++i]));
        } else if (strcmp(argv[i], "--selected") == 0 && i + 1 < argc) {
            r2_set_state_from_arg(WN_STATE_SELECTED, atoi(argv[++i]));
        } else if (strcmp(argv[i], "--focused") == 0 && i + 1 < argc) {
            r2_set_state_from_arg(WN_STATE_FOCUSED, atoi(argv[++i]));
        } else if (strcmp(argv[i], "--disabled") == 0 && i + 1 < argc) {
            r2_set_state_from_arg(WN_STATE_DISABLED, atoi(argv[++i]));
        } else if (strcmp(argv[i], "--force-state") == 0 && i + 1 < argc) {
            /* Offscreen fixture hook: N:MASK, repeatable, no exclusivity. */
            char spec[64];
            char *colon;
            snprintf(spec, sizeof(spec), "%s", argv[++i]);
            colon = strchr(spec, ':');
            if (colon != NULL) {
                *colon = '\0';
                wn_core_force_state_mask(g_core, atoi(spec),
                                         (unsigned int)strtoul(colon + 1, NULL, 0));
            }
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            if (r2_parse_size(argv[++i], &render_w, &render_h) != 0) {
                fprintf(stderr, "error: bad --size\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--dynamic") == 0) {
            mode_dynamic = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                dynamic_prefix = argv[++i];
            }
        } else if (strcmp(argv[i], "--input") == 0) {
            mode_input = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                input_prefix = argv[++i];
            }
        } else if (strcmp(argv[i], "--report") == 0) {
            mode_report = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                report_path = argv[++i];
            }
        } else if (strcmp(argv[i], "--sizes") == 0 && i + 1 < argc) {
            int n = parse_size_list(argv[++i], widths, heights, 8);
            if (n <= 0) {
                return 1;
            }
            size_count = n;
            default_sizes = 0;
        } else if (strcmp(argv[i], "--dump") == 0) {
            mode_dump = 1;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            g_max_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--resize-demo") == 0) {
            g_resize_demo = 1;
        } else if (strcmp(argv[i], "--input-demo") == 0) {
            g_input_demo = 1;
        } else if (strncmp(argv[i], "--clipboard=", 12) == 0) {
            /* Demo seam: "memory" keeps Ctrl+C/X/V in this process so a suite
             * never depends on another program owning the OS clipboard. */
            g_clipboard = wn_clipboard_by_name(argv[i] + 12);
            if (g_clipboard == NULL) {
                fprintf(stderr, "error: --clipboard expects windows or memory\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--wheel") == 0 && i + 3 < argc) {
            g_wheel_active = 1;
            g_wheel_x = (float)atof(argv[i + 1]);
            g_wheel_y = (float)atof(argv[i + 2]);
            g_wheel_dy = (float)atof(argv[i + 3]);
            i += 3;
        } else if (strcmp(argv[i], "--document") == 0 && i + 1 < argc) {
            /* Consumed by the pre-scan before the core exists; skip the value
             * here so it does not surface as an ignored argument. */
            ++i;
        } else if (strcmp(argv[i], "--focus") == 0 && i + 1 < argc) {
            focus_node = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--select-all") == 0) {
            select_all = 1;
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width_arg = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height_arg = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("usage: runtime_r2.exe [--document FILE] [--render W H out.png] "
                   "[--states PREFIX] [--report FILE] [--dynamic PREFIX] "
                   "[--input PREFIX] [--frames N] [--resize-demo] "
                   "[--input-demo] [--clipboard=windows|memory] "
                   "[--focus N] [--select-all]\n");
            CoUninitialize();
            return 0;
        } else {
            fprintf(stderr, "warning: ignoring argument '%s'\n", argv[i]);
        }
    }
    if (focus_node >= 0) {
        /* Test/debug hook: focus an input before an offscreen render so the
         * focus ring, selection and caret passes are exercised. */
        if (focus_node < document->node_count &&
            wn_core_node_is_input(g_core, focus_node)) {
            wn_core_focus_input_at_end(g_core, focus_node);
            if (select_all) {
                int visual_changed = 0;
                wn_core_input_select_all(g_core, &visual_changed);
            }
        } else {
            fprintf(stderr, "warning: --focus %d is not an input\n", focus_node);
        }
    }
    if (width_arg > 0 && height_arg > 0) {
        g_window_width = width_arg;
        g_window_height = height_arg;
        render_w = width_arg;
        render_h = height_arg;
    }
    (void)default_sizes;
    (void)height_arg;

    if (mode_dump) {
        printf("nodes: %d\n", g_document->node_count);
        for (int i = 0; i < g_document->node_count; ++i) {
            const UiNode *n = &g_document->nodes[i];
            printf("[%2d] parent=%2d %-42s kind=%s dir=%s justify=%d align=%d wrap=%d "
                   "w=%.1f h=%.1f wpct=%.1f hpct=%.1f gap=%.1f bg=0x%08X action=%d\n",
                   i, n->parent, g_document->names[i], r2_kind_name(n->kind),
                   n->direction ? "col" : "row", n->justify, n->align, n->wrap,
                   n->width, n->height, n->width_pct, n->height_pct, n->gap,
                   n->background, n->action);
        }
        exit_code = 0;
        goto done;
    }

    if (mode_report) {
        exit_code = r2_write_layout_report(report_path, widths, heights, size_count);
        goto done;
    }

    if (mode_dynamic) {
        exit_code = r2_run_dynamic(dynamic_prefix);
        goto done;
    }

    if (mode_input) {
        exit_code = r2_run_input(input_prefix);
        goto done;
    }

    if (mode_states) {
        if (state_node < 0) {
            state_node = r2_first_interactive_node();
        }
        exit_code = r2_run_states(states_prefix, state_node, render_w, render_h);
        goto done;
    }

    if (mode_render) {
        double layout_ms = 0.0, frame_ms = 0.0;
        int vertices = 0, glyphs = 0, images = 0;
        wchar_t wide[MAX_PATH];
        if (render_w <= 0 || render_h <= 0) {
            fprintf(stderr, "error: bad render size %dx%d\n", render_w, render_h);
            return 1;
        }
        MultiByteToWideChar(CP_ACP, 0, render_path, -1, wide, MAX_PATH);
        if (r2_render_offscreen_vt(render_w, render_h, wide, &layout_ms, &frame_ms,
                                &vertices, &glyphs, &images) != 0) {
            return 1;
        }
        r2_print_layout_summary((float)render_w, (float)render_h);
        r2_print_scroll_summary();
        printf("render: %s %dx%d nodes=%d vertices=%d glyph_vertices=%d "
               "image_vertices=%d layout=%.3fms frame=%.3fms\n",
               render_path, render_w, render_h, g_document->node_count, vertices, glyphs, images,
               layout_ms, frame_ms);
        printf("timings: layout=%.3fms | frame(build+upload+pass+readback+png)=%.3fms\n",
               layout_ms, frame_ms);
        exit_code = 0;
        goto done;
    }

    exit_code = r2_run_window();

done:
    wn_core_destroy(g_core);
    g_core = NULL;
    if (document_path != NULL) {
        wn_document_destroy((wn_document *)document);
        document = NULL;
    }
    CoUninitialize();
    return exit_code;
}

