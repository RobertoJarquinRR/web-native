/*
 * state.c - program state shared by the runtime_r2 tool modules.
 *
 * One owner for the document/core pair and the run options. Modules read them
 * through runtime_private.h; only the CLI writes them.
 */
#include "tools/runtime/runtime_private.h"

wn_core *g_core;
const wn_document *g_document;
int g_vertex_count = 0;
int g_glyph_vertex_count = 0;
int g_image_vertex_count = 0;
int g_last_image_cache = -1;
int g_wheel_active = 0;
float g_wheel_x = 0.0f;
float g_wheel_y = 0.0f;
float g_wheel_dy = 0.0f;
int g_window_width = 960;
int g_window_height = 640;
int g_max_frames = 0;
int g_resize_demo = 0;
int g_input_demo = 0;
const wn_clipboard_ops *g_clipboard = NULL;
