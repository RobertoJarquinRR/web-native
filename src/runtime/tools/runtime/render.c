/*
 * render.c - offscreen view lifecycle and PNG rendering for runtime_r2.
 *
 * One persistent view per process keeps the renderer and its image cache alive
 * across the multi-stage suites; the one-shot path creates and destroys a view
 * per call. Both paths are byte-for-byte the same as the former single file.
 */
#include "tools/runtime/runtime_private.h"

#include <string.h>

void r2_layout_page(float viewport_w, float viewport_h)
{
    wn_core_resize(g_core, (int)viewport_w, (int)viewport_h);
    wn_core_relayout(g_core);
}

void r2_build_geometry(float viewport_w, float viewport_h)
{
    const wn_display_list *list;
    (void)viewport_w;
    (void)viewport_h;
    wn_core_build_display_list(g_core);
    list = wn_core_display_list(g_core);
    g_vertex_count = list != NULL ? list->vertex_count : 0;
    g_glyph_vertex_count = list != NULL ? list->glyph_vertex_count : 0;
    g_image_vertex_count = list != NULL ? list->image_vertex_count : 0;
}

void r2_set_state_from_arg(int state, int node)
{
    if (node < 0) {
        wn_core_set_state(g_core, 0, state, 0);
    } else {
        wn_core_set_state(g_core, node, state, 1);
    }
}

int r2_render_offscreen_vt(int width, int height, const wchar_t *path,
                               double *layout_ms_out, double *frame_ms_out,
                               int *vertices_out, int *glyphs_out, int *images_out)
{
    wn_view *view;
    wn_view_stats stats;
    char narrow[MAX_PATH];
    double t0, t1;
    int wheel_x = 0;
    int wheel_y = 0;
    int wheel_dy = 0;
    int wheel_active = g_wheel_active;

    if (width <= 0 || height <= 0) {
        fprintf(stderr, "error: bad render size %dx%d\n", width, height);
        return 1;
    }
    if (wheel_active) {
        wheel_x = (int)g_wheel_x;
        wheel_y = (int)g_wheel_y;
        wheel_dy = (int)g_wheel_dy;
        g_wheel_active = 0;
    }
    t0 = r2_now_ms();
    view = wn_view_create_offscreen_with_core(g_core, width, height);
    if (view == NULL) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        return 1;
    }
    if (wn_view_load(view, "", NULL, NULL) != WN_OK) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        wn_view_destroy(view);
        return 1;
    }
    if (g_hover >= 0) wn_view_set_state(view, g_hover, WN_STATE_HOVER, 1);
    if (g_press >= 0) wn_view_set_state(view, g_press, WN_STATE_PRESS, 1);
    if (g_selected >= 0) wn_view_set_state(view, g_selected, WN_STATE_SELECTED, 1);
    if (wheel_active) {
        /* Hit testing needs the first layout, so lay out once before wheeling. */
        int container;
        if (wn_view_render(view) != 0) {
            fprintf(stderr, "error: %s\n", wn_last_error());
            wn_view_destroy(view);
            return 1;
        }
        container = wn_view_wheel_node(view, (float)wheel_x, (float)wheel_y, 0.0f,
                                       (float)wheel_dy);
        if (container >= 0) {
            printf("wheel: (%d,%d) delta_y=%d -> node=%d %s scroll=%.1f/%.1f\n", wheel_x,
                   wheel_y, wheel_dy, container, g_document->names[container],
                   wn_core_scroll_offset(g_core, container),
                   wn_core_scroll_max(g_core, container));
        } else {
            printf("wheel: (%d,%d) delta_y=%d -> no scrollable container\n", wheel_x,
                   wheel_y, wheel_dy);
        }
        fflush(stdout);
    }
    if (wn_view_render(view) != 0) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        wn_view_destroy(view);
        return 1;
    }
    t1 = r2_now_ms();
    if (frame_ms_out != NULL) *frame_ms_out = t1 - t0;

    memset(&stats, 0, sizeof(stats));
    if (wn_view_get_stats(view, &stats) == 0) {
        if (layout_ms_out != NULL) *layout_ms_out = stats.last_layout_ms;
    } else if (layout_ms_out != NULL) {
        *layout_ms_out = 0.0;
    }
    wn_view_display_counts(view, vertices_out, glyphs_out, images_out);

    if (WideCharToMultiByte(CP_ACP, 0, path, -1, narrow, MAX_PATH, NULL, NULL) <= 0) {
        wn_view_destroy(view);
        return 1;
    }
    if (wn_view_readback(view, narrow) != WN_OK) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        wn_view_destroy(view);
        return 1;
    }
    printf("adapter: backend=%s\n",
           wn_view_backend(view) != NULL ? wn_view_backend(view) : "(unknown)");
    printf("adapter: device=%s\n",
           wn_view_device(view) != NULL ? wn_view_device(view) : "(unknown)");
    wn_view_destroy(view);
    return 0;
}

/* Persistent offscreen view for the multi-stage suites: the renderer (and its
 * image cache) survives across stages. */
static wn_view *g_core_view = NULL;
static int g_core_view_w = 0;
static int g_core_view_h = 0;

static int r2_core_view_open(int width, int height)
{
    if (g_core_view != NULL && g_core_view_w == width && g_core_view_h == height) {
        return 0;
    }
    if (g_core_view != NULL) {
        wn_view_destroy(g_core_view);
        g_core_view = NULL;
    }
    g_core_view = wn_view_create_offscreen_with_core(g_core, width, height);
    if (g_core_view == NULL) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        return 1;
    }
    if (wn_view_load(g_core_view, "", NULL, NULL) != WN_OK) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        wn_view_destroy(g_core_view);
        g_core_view = NULL;
        return 1;
    }
    g_core_view_w = width;
    g_core_view_h = height;
    return 0;
}

void r2_core_view_close(void)
{
    if (g_core_view != NULL) {
        wn_view_destroy(g_core_view);
        g_core_view = NULL;
        g_core_view_w = 0;
        g_core_view_h = 0;
    }
}

/* Render the current g_core state to a PNG through the vtable, without touching
 * hover/press/selected (the caller already set them). */
int r2_render_core_png(int width, int height, const wchar_t *path,
                           double *layout_ms_out, double *frame_ms_out)
{
    wn_view_stats stats;
    char narrow[MAX_PATH];

    if (width <= 0 || height <= 0) {
        return 1;
    }
    if (r2_core_view_open(width, height) != 0) {
        return 1;
    }
    if (wn_view_render(g_core_view) != 0) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        return 1;
    }
    memset(&stats, 0, sizeof(stats));
    if (wn_view_get_stats(g_core_view, &stats) == 0 && layout_ms_out != NULL) {
        *layout_ms_out = stats.last_layout_ms;
    }
    if (frame_ms_out != NULL) {
        *frame_ms_out = stats.frame_total_ms;
    }
    if (WideCharToMultiByte(CP_ACP, 0, path, -1, narrow, MAX_PATH, NULL, NULL) <= 0 ||
        wn_view_readback(g_core_view, narrow) != WN_OK) {
        fprintf(stderr, "error: %s\n", wn_last_error());
        return 1;
    }
    wn_view_display_counts(g_core_view, &g_vertex_count, &g_glyph_vertex_count,
                           &g_image_vertex_count);
    g_last_image_cache = wn_view_image_cache_count(g_core_view);
    return 0;
}
