/*
 * paint_internal.h - private surface of the core paint modules.
 *
 * One display-list build walks the ordered paint list and appends to the
 * streams declared in core/wn_core_internal.h: primitives.c owns boxes, rings,
 * shadows, images and video; glyphs.c turns text runs into glyph quads;
 * state.c resolves the effective state colors and weight; clip.c opens the
 * scissor batches; overlay.c paints the synthetic scrollbars. paint.c keeps
 * the builder and the E8 controls overlay, the only pass that calls media.
 *
 * Never exported from the engine and never installed under include/; only the
 * paint modules include it.
 */
#ifndef WN_PAINT_INTERNAL_H
#define WN_PAINT_INTERNAL_H

#include "core/wn_core_internal.h"

/* state.c: CSS state-table lookup (state.c is its only caller today). */
const UiStateStyle *wn_core_state_entry(const UiNode *n, int code);

/* primitives.c: per-item geometry, already in viewport pixels. */
void push_rounded_quad(wn_core *c, float x, float y, float w, float h,
                       float radius, float vw, float vh, unsigned int argb);
void push_box_shape(wn_core *c, float x, float y, float w, float h,
                    float radius, unsigned int argb);
void push_box_shadow(wn_core *c, const UiNode *n, const wn_rect *r);
void push_image_quad(wn_core *c, int node, const wn_rect *clip);
void push_video_poster(wn_core *c, int node, const wn_rect *clip);
void push_video_frame(wn_core *c, int node, const wn_rect *clip);
void push_video_placeholder(wn_core *c, int node, const wn_rect *clip);
int video_has_frame(const wn_core *c, int node);

/* glyphs.c: one text pass over the paint items into the glyph stream. */
void build_text_geometry(wn_core *c, float viewport_w, float viewport_h);

/* overlay.c: synthetic scrollbar post-pass (not nodes, never hit tested). */
void build_scrollbars(wn_core *c);
/* overlay.c: E7b subtitle box/glyphs for the nodes whose view resolved one. */
void build_subtitles(wn_core *c);

/* clip.c: closes the vertex span of one batch list. */
void finalize_draw_batches(wn_draw_batch *batches, int *count, int vertex_count);

#endif /* WN_PAINT_INTERNAL_H */
