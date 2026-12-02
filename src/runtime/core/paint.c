/*
 * paint.c - the display list builder.
 *
 * One pass over the ordered paint list turns nodes into the solid, glyph,
 * image, video and overlay streams and publishes the display list the renderer
 * consumes. The geometry primitives live in paint/primitives.c, text runs in
 * paint/glyphs.c, state colors in paint/state.c, scissor batches in
 * paint/clip.c and the scrollbar post-pass in paint/overlay.c. This unit keeps
 * the ordering, the layer/command model and the E8 controls overlay, the only
 * pass that calls media/media_controls.h.
 */
#include <stdlib.h>
#include <string.h>

#include "media/media_controls.h"
#include "paint/paint_internal.h"

/* The native <video controls> bar reads the clock every paint, so a retarget
 * still repaints it on this cadence. 100 ms of media time keeps the bar within
 * a tenth of a second of the clock (sub-pixel for feature-length content) and
 * drops the per-frame rebuild. */
#define WN_CONTROLS_REPAINT_US 100000

static void paint_range_set(wn_paint_range *range, int first, int end,
                            wn_rect clip);

wn_paint_draw *wn_core_draw_for_item(wn_core *c, int index)
{
    if (c->paint_draws == NULL || index < 0 || index >= c->paint_draw_capacity) {
        return NULL;
    }
    return &c->paint_draws[index];
}

static void paint_range_set(wn_paint_range *range, int first, int end,
                            wn_rect clip)
{
    range->first = first;
    range->count = end > first ? end - first : 0;
    range->clip = clip;
}

void wn_core_build_display_list(wn_core *core)
{
    int i;
    int layered;
    unsigned int clear = 0xFF0B0E14u;
    int root = -1;
    if (core == NULL) {
        return;
    }
    core->display_builds += 1;
    if (core->needs_layout) {
        core->layout_passes += 1;
        layout_page(core, (float)core->width, (float)core->height);
        core->needs_layout = 0;
    }
    layered = core->paint_layer_count > 1 && core->paint_command_count > 0;
    if (layered) {
        if (core->paint_item_count > core->paint_draw_capacity) {
            wn_paint_draw *grown = (wn_paint_draw *)realloc(
                core->paint_draws,
                (size_t)core->paint_item_count * sizeof(wn_paint_draw));
            if (grown != NULL) {
                core->paint_draws = grown;
                core->paint_draw_capacity = core->paint_item_count;
            }
        }
        if (core->paint_draw_capacity < core->paint_item_count) {
            /* Out of memory for the command model: render flat. The group
             * alpha is lost, but a frame still comes out. */
            layered = 0;
        } else {
            memset(core->paint_draws, 0,
                   (size_t)core->paint_item_count * sizeof(wn_paint_draw));
            for (i = 0; i < core->paint_item_count; ++i) {
                wn_paint_draw *draw = &core->paint_draws[i];
                draw->node = core->paint_items[i].node;
                draw->layer = core->paint_items[i].layer;
                draw->solid.clip = core->paint_items[i].clip;
                draw->decoration.clip = core->paint_items[i].clip;
                draw->scrollbar.clip = core->paint_items[i].clip;
                draw->image.clip = core->paint_items[i].clip;
                draw->video.clip = core->paint_items[i].clip;
                draw->control.clip = core->paint_items[i].clip;
                draw->control_glyph.clip = core->paint_items[i].clip;
                draw->glyph.clip = core->paint_items[i].clip;
                draw->image_src = wn_core_node_image_src(core, draw->node);
            }
        }
    }
    core->vertex_count = 0;
    core->solid_batch_count = 0;
    core->gradient_count = 0;
    core->glyph_vertex_count = 0;
    core->glyph_batch_count = 0;
    core->image_vertex_count = 0;
    core->image_batch_count = 0;
    core->video_batch_count = 0;
    core->overlay_batch_count = 0;

    for (i = 0; i < core->paint_item_count; ++i) {
        const WnPaintItem *item = &core->paint_items[i];
        int node = item->node;
        const UiNode *n = &core->nodes[node];
        unsigned int color;
        unsigned int border_color;
        const wn_rect *r;
        wn_paint_draw *draw = wn_core_draw_for_item(core, i);
        int solid_first = core->vertex_count;
        wn_paint_use_item(core, item);
        r = &core->rects[node];
        if (((n->shadow_color >> 24) & 0xFFu) != 0u) {
            set_solid_clip(core, &item->clip);
            push_box_shadow(core, n, r);
        }
        color = wn_core_node_background(core, node);
        border_color = wn_core_node_border_color(core, node);
        /* Blob v10: a linear/radial fill is painted over the solid
         * background-color (CSS background-image over background-color).
         * Only gradient nodes take this lane, so a solid page keeps the exact
         * historical sequence of push_box_shape calls. */
        int gradient = wn_node_has_gradient(core, node);
        if (color != 0 || gradient) {
            set_solid_clip(core, &item->clip);
            if (n->border_width > 0.0f && ((border_color >> 24) & 0xFFu) != 0u &&
                (((color >> 24) & 0xFFu) == 0xFFu || gradient)) {
                /* Opaque fill: border ring first, then the background inset by
                 * the uniform border width. Children still paint over the
                 * border box (v1 has no layout change). */
                float bw = n->border_width;
                float inner_w = r->w - bw * 2.0f;
                float inner_h = r->h - bw * 2.0f;
                float inner_r = n->border_radius - bw;
                if (inner_r < 0.0f) {
                    inner_r = 0.0f;
                }
                push_box_shape(core, r->x, r->y, r->w, r->h,
                               n->border_radius, border_color);
                if (color != 0) {
                    push_box_shape(core, r->x + bw, r->y + bw, inner_w, inner_h,
                                   inner_r, color);
                }
                if (gradient) {
                    push_gradient_quad(core, node, r->x + bw, r->y + bw,
                                       inner_w, inner_h, inner_r);
                }
            } else {
                if (color != 0) {
                    push_box_shape(core, r->x, r->y, r->w, r->h,
                                   n->border_radius, color);
                }
                if (gradient) {
                    push_gradient_quad(core, node, r->x, r->y, r->w, r->h,
                                       n->border_radius);
                }
            }
        }
        /* A video with no poster and no frame paints a neutral placeholder in
         * its content box. It belongs to the solid pass so layered replay
         * (opacity/z-index) carries it with the rest of the node. Once a frame
         * was uploaded the frame covers the box and no placeholder is drawn. */
        if (n->kind == R2_NODE_VIDEO) {
            const char *poster = wn_core_node_media_poster(core, node);
            if ((poster == NULL || poster[0] == '\0') &&
                !video_has_frame(core, node)) {
                push_video_placeholder(core, node, &item->clip);
            }
        }
        if (draw != NULL) {
            paint_range_set(&draw->solid, solid_first, core->vertex_count,
                            item->clip);
        }
    }
    build_input_decorations(core);
    build_scrollbars(core);
    for (i = 0; i < core->paint_item_count; ++i) {
        const WnPaintItem *item = &core->paint_items[i];
        wn_paint_draw *draw;
        int image_first = core->image_vertex_count;
        int video_first = image_first;
        int video_made = 0;
        if (core->nodes[item->node].kind == R2_NODE_IMAGE) {
            wn_paint_use_item(core, item);
            push_image_quad(core, item->node, &item->clip);
        } else if (core->nodes[item->node].kind == R2_NODE_VIDEO) {
            const char *poster = wn_core_node_media_poster(core, item->node);
            if (video_has_frame(core, item->node)) {
                video_first = core->image_vertex_count;
                wn_paint_use_item(core, item);
                push_video_frame(core, item->node, &item->clip);
                video_made = core->image_vertex_count > video_first;
            } else if (poster != NULL && poster[0] != '\0') {
                wn_paint_use_item(core, item);
                push_video_poster(core, item->node, &item->clip);
            }
        }
        draw = wn_core_draw_for_item(core, i);
        if (draw != NULL) {
            paint_range_set(&draw->image, image_first, core->image_vertex_count,
                            item->clip);
            if (core->nodes[item->node].kind == R2_NODE_VIDEO) {
                const char *poster = wn_core_node_media_poster(core, item->node);
                draw->image_src =
                    video_has_frame(core, item->node) ? NULL : poster;
                draw->video_texture = core->media[item->node].frame_texture;
                if (video_made) {
                    paint_range_set(&draw->video, video_first,
                                    core->image_vertex_count, item->clip);
                }
            } else {
                draw->image_src = wn_core_node_image_src(core, item->node);
            }
        }
    }

    /* E8: native <video controls> overlay. It is built after the frame pass
     * and before text so the bar sits on the picture; the quads go to the
     * overlay batch list, which the renderers replay after video frames. The
     * regular solid batches end before these vertices so the bar is never
     * drawn twice (once in the solid pass, once as overlay). */
    int solid_vertex_end = core->vertex_count;
    for (i = 0; i < core->paint_item_count; ++i) {
        const WnPaintItem *item = &core->paint_items[i];
        int node = item->node;
        int control_first;
        wn_paint_draw *draw;
        if (core->nodes[node].kind != R2_NODE_VIDEO ||
            !wn_media_controls_available(core, node)) {
            continue;
        }
        draw = wn_core_draw_for_item(core, i);
        wn_paint_use_item(core, item);
        control_first = core->vertex_count;
        if (draw != NULL) {
            draw->control_glyph.first = core->glyph_vertex_count;
        }
        set_overlay_clip(core, &item->clip);
        wn_media_controls_paint(core, node, &item->clip);
        /* The bar is now consistent with this clock value; the next retarget
         * repaints it only after WN_CONTROLS_REPAINT_US of playback. */
        core->media[node].controls_paint_us = core->media[node].position_us;
        if (draw != NULL) {
            draw->control.first = control_first;
            draw->control.count = core->vertex_count - control_first;
            draw->control.clip = item->clip;
            draw->control_glyph.count = core->glyph_vertex_count -
                                        draw->control_glyph.first;
            draw->control_glyph.clip = item->clip;
        }
    }
    /* E7b: subtitle overlay. After the frame and the native controls (so the
     * cue sits on the picture), before the text pass (so its glyphs join the
     * same stream and our own box never needs a second draw list). It is not a
     * node: hit testing never sees it and the video keeps the pointer. */
    build_subtitles(core);
    wn_paint_use_item(core, NULL);
    build_text_geometry(core, (float)core->width, (float)core->height);
    build_input_text_geometry(core, (float)core->width, (float)core->height);
    wn_paint_use_item(core, NULL);

    finalize_draw_batches(core->solid_batches, &core->solid_batch_count,
                          solid_vertex_end);
    finalize_draw_batches(core->overlay_batches, &core->overlay_batch_count,
                          core->vertex_count);
    finalize_draw_batches(core->glyph_batches, &core->glyph_batch_count,
                          core->glyph_vertex_count);

    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->parent[i] < 0) {
            root = i;
            break;
        }
    }
    if (root >= 0) {
        unsigned int bg = core->nodes[root].background;
        if ((bg >> 24) != 0) {
            clear = bg;
        }
    }

    core->list.vertices = core->vertices;
    core->list.vertex_count = core->vertex_count;
    core->list.gradients = core->gradients;
    core->list.gradient_count = core->gradient_count;
    core->list.solid_batches = core->solid_batches;
    core->list.solid_batch_count = core->solid_batch_count;
    core->list.glyph_vertices = core->glyph_vertices;
    core->list.glyph_vertex_count = core->glyph_vertex_count;
    core->list.glyph_batches = core->glyph_batches;
    core->list.glyph_batch_count = core->glyph_batch_count;
    core->list.image_vertices = core->image_vertices;
    core->list.image_vertex_count = core->image_vertex_count;
    core->list.image_batches = core->image_batches;
    core->list.image_batch_count = core->image_batch_count;
    core->list.video_batches = core->video_batches;
    core->list.video_batch_count = core->video_batch_count;
    core->list.overlay_batches = core->overlay_batches;
    core->list.overlay_batch_count = core->overlay_batch_count;
    if (layered) {
        core->list.layers = core->paint_layers;
        core->list.layer_count = core->paint_layer_count;
        core->list.commands = core->paint_commands;
        core->list.command_count = core->paint_command_count;
        core->list.draws = core->paint_draws;
        core->list.draw_count = core->paint_item_count;
    } else {
        core->list.layers = NULL;
        core->list.layer_count = 0;
        core->list.commands = NULL;
        core->list.command_count = 0;
        core->list.draws = NULL;
        core->list.draw_count = 0;
    }
    core->list.atlas.pixels = wn_text_atlas_pixels(core->text_atlas);
    core->list.atlas.width = wn_text_atlas_width(core->text_atlas);
    core->list.atlas.height = wn_text_atlas_height(core->text_atlas);
    core->list.atlas.size = core->list.atlas.width * core->list.atlas.height;
    core->list.atlas.serial = wn_text_atlas_serial(core->text_atlas);
    core->list.clear_color[0] = (float)((clear >> 16) & 0xFFu) / 255.0f;
    core->list.clear_color[1] = (float)((clear >> 8) & 0xFFu) / 255.0f;
    core->list.clear_color[2] = (float)(clear & 0xFFu) / 255.0f;
    core->list.clear_color[3] = (float)((clear >> 24) & 0xFFu) / 255.0f;
    core->list.width = core->width;
    core->list.height = core->height;
    core->dirty = 0;
    core->media_dirty = 0;
}

/* A new decoded frame changes the batch texture id, not the quad: position and
 * UVs come from the node rect and object-fit. Rewriting the id in place reuses
 * the image vertices the renderer already holds, so the view skips both the
 * build and the upload. Returns 1 when the list is current and 0 when the
 * change needs the full builder (poster/placeholder transition, a batch merged
 * with its neighbour, or a controls bar due for its clock-driven repaint). */
int wn_core_media_retarget(wn_core *core)
{
    int i;
    int batch = 0;
    int textured = 0;
    if (core == NULL || core->paint_items == NULL || core->media == NULL) {
        return 0;
    }
    /* Each <video> with a frame owns exactly one batch, in paint-item order. */
    for (i = 0; i < core->paint_item_count; ++i) {
        int node = core->paint_items[i].node;
        if (core->nodes[node].kind == R2_NODE_VIDEO &&
            core->media[node].frame_texture != 0) {
            textured += 1;
        }
    }
    if (textured == 0 || textured != core->video_batch_count) {
        return 0;
    }
    for (i = 0; i < core->paint_item_count; ++i) {
        const WnPaintItem *item = &core->paint_items[i];
        WnMediaNode *m;
        wn_video_batch *out;
        wn_paint_draw *draw;
        if (core->nodes[item->node].kind != R2_NODE_VIDEO) {
            continue;
        }
        m = &core->media[item->node];
        if (m->frame_texture == 0) {
            continue;
        }
        if (wn_media_controls_available(core, item->node) &&
            (m->position_us - m->controls_paint_us > WN_CONTROLS_REPAINT_US ||
             m->controls_paint_us - m->position_us > WN_CONTROLS_REPAINT_US)) {
            return 0;
        }
        out = &core->video_batches[batch++];
        out->texture = m->frame_texture;
        out->format = m->frame_format;
        out->color = m->frame_color;
        out->rotation_deg = m->frame_rotation;
        draw = wn_core_draw_for_item(core, i);
        if (draw != NULL) {
            draw->video_texture = m->frame_texture;
        }
    }
    core->media_dirty = 0;
    return 1;
}
