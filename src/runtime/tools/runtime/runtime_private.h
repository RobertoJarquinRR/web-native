/*
 * runtime_private.h - private surface shared by the runtime_r2 tool modules.
 *
 * The reference driver is an internal tool, not part of the SDK: nothing here
 * is exported from webnative.dll and no consumer may include it. The split
 * keeps one CLI owner (runtime_r2.c) and one module per report shape so each
 * file stays readable; the program state lives in state.c and is visible
 * here so the modules do not need a global registry of their own.
 */
#ifndef WN_RUNTIME_R2_PRIVATE_H
#define WN_RUNTIME_R2_PRIVATE_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

#include "document/wn_document_internal.h"
#include "wn_clipboard.h"
#include "wn_core.h"
#include "wn_internal.h"
#include "wn_view.h"

#define ARRAY_LEN(a) ((size_t)(sizeof(a) / sizeof((a)[0])))

typedef wn_rect Rect;
typedef wn_vertex Vertex;
typedef wn_glyph_vertex GlyphVertex;

/* Program state owned by state.c (CLI + document/core lifetime). */
extern wn_core *g_core;
extern const wn_document *g_document;
extern int g_vertex_count;
extern int g_glyph_vertex_count;
extern int g_image_vertex_count;
extern int g_last_image_cache;
extern int g_wheel_active;
extern float g_wheel_x;
extern float g_wheel_y;
extern float g_wheel_dy;
extern int g_window_width;
extern int g_window_height;
extern int g_max_frames;
extern int g_resize_demo;
extern int g_input_demo;
extern const wn_clipboard_ops *g_clipboard; /* NULL = desktop clipboard */

#define g_rects (wn_core_rects(g_core, NULL))
#define g_hover (wn_core_hover(g_core))
#define g_press (wn_core_press(g_core))
#define g_selected (wn_core_selected(g_core))

/* support.c */
double r2_now_ms(void);
void r2_json_escape(FILE *f, const char *text);
int r2_parse_size(const char *text, int *w, int *h);

/* render.c */
void r2_layout_page(float viewport_w, float viewport_h);
void r2_build_geometry(float viewport_w, float viewport_h);
void r2_set_state_from_arg(int state, int node);
int r2_render_offscreen_vt(int width, int height, const wchar_t *path,
                           double *layout_ms_out, double *frame_ms_out,
                           int *vertices_out, int *glyphs_out, int *images_out);
void r2_core_view_close(void);
int r2_render_core_png(int width, int height, const wchar_t *path,
                       double *layout_ms_out, double *frame_ms_out);

/* report.c */
const char *r2_kind_name(int kind);
int r2_write_layout_report(const char *path, const int *widths,
                           const int *heights, int count);
void r2_print_layout_summary(float w, float h);
void r2_print_scroll_summary(void);

/* fixtures.c */
int r2_first_interactive_node(void);
int r2_first_input_node(void);
int r2_find_node_contains(const char *fragment);

/* states.c, window.c, demo_dynamic.c, input.c */
int r2_run_states(const char *prefix, int node, int width, int height);
int r2_run_window(void);
int r2_run_dynamic(const char *prefix);
int r2_run_input(const char *prefix);

#endif /* WN_RUNTIME_R2_PRIVATE_H */
