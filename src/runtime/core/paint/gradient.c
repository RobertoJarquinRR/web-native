/*
 * gradient.c - blob v10 gradient fill geometry.
 *
 * A node whose fill descriptor is linear or radial paints one SDF quad (the
 * same six vertices and rounded edge as a solid fill) plus one entry in the
 * core's gradient table. The vertex carries the table index in the free
 * `half_width` slot; the renderer uploads that entry's stops before drawing
 * the six vertices, so a gradient costs one small constant-buffer update and
 * a page without gradients emits no extra geometry.
 *
 * The CSS-level descriptor is resolved to pixel-space terms here, once:
 *  - linear: the CSS angle (0 = to top, 90 = to right) becomes the unit
 *    screen direction (sin a, -cos a). The gradient line length
 *    L = |w sin a| + |h cos a| (CSS Images 3, "the gradient line's length"),
 *    so the axis follows the angle regardless of the box aspect ratio and a
 *    45 degree gradient stays 45 degrees on screen.
 *  - radial: the centre fractions become box fractions; an explicit radius
 *    fraction is a percentage of the gradient box (a circle resolves against
 *    the diagonal / sqrt(2), an ellipse against each axis). Radius 0 means
 *    farthest-corner: the circle through the farthest pixel corner, or the
 *    box-shaped ellipse scaled to reach it.
 *
 * The stops stay straight sRGB (CSS's default interpolation space); the
 * shaders premultiply before the lerp.
 */
#include <math.h>
#include <stdlib.h>

#include "paint_internal.h"

#define WN_GRADIENT_PI 3.14159265358979323846f

int wn_node_has_gradient(const wn_core *c, int node)
{
    const UiFill *fill;
    if (c == NULL || c->doc == NULL || node < 0 || node >= c->node_count) {
        return 0;
    }
    fill = &c->nodes[node].fill;
    if (fill->kind != WN_BLOB_FILL_LINEAR && fill->kind != WN_BLOB_FILL_RADIAL) {
        return 0;
    }
    if (fill->stop_count < 2u || fill->stop_count > WN_GRADIENT_MAX_STOPS) {
        return 0;
    }
    if (fill->stop_offset > c->doc->stop_count ||
        fill->stop_count > c->doc->stop_count - fill->stop_offset) {
        return 0; /* the loader rejects this; never paint a partial gradient */
    }
    return 1;
}

/* Grows the descriptor table and returns the next unused slot, or NULL. */
static wn_gradient *gradient_slot(wn_core *c)
{
    wn_gradient *grown;
    int capacity;
    if (c->gradient_count >= c->gradient_capacity) {
        capacity = c->gradient_capacity > 0 ? c->gradient_capacity * 2 : 8;
        grown = (wn_gradient *)realloc(c->gradients,
                                       (size_t)capacity * sizeof(wn_gradient));
        if (grown == NULL) {
            return NULL;
        }
        c->gradients = grown;
        c->gradient_capacity = capacity;
    }
    return &c->gradients[c->gradient_count++];
}

static void linear_axis(wn_gradient *g, float degrees, float w, float h)
{
    float radians = degrees * (WN_GRADIENT_PI / 180.0f);
    float dx = sinf(radians);
    float dy = -cosf(radians);
    /* CSS: the gradient line's length is the projection of the box diagonal
     * on the direction, |w sin a| + |h cos a|. Every pixel of the box then
     * maps to t in [0, 1] between the two corners farthest along the axis. */
    float length = fabsf(w * dx) + fabsf(h * dy);
    if (!(length > 0.0f)) {
        length = 1.0f;
    }
    g->axis[0] = dx * w / length;
    g->axis[1] = dy * h / length;
    g->axis[2] = 0.0f;
    g->axis[3] = 0.0f;
}

static void radial_axis(wn_gradient *g, const UiFill *fill, float w, float h)
{
    float cx = fill->p0;
    float cy = fill->p1;
    float fraction = fill->p2;
    int circle = (fill->flags & WN_BLOB_FILL_CIRCLE) != 0;
    float rx;
    float ry;
    if (fraction > 0.0f) {
        if (circle) {
            float radius = fraction * sqrtf((w * w + h * h) * 0.5f);
            rx = radius / w;
            ry = radius / h;
        } else {
            rx = fraction;
            ry = fraction;
        }
    } else if (circle) {
        float dx = fmaxf(cx, 1.0f - cx) * w;
        float dy = fmaxf(cy, 1.0f - cy) * h;
        float radius = sqrtf(dx * dx + dy * dy);
        rx = radius / w;
        ry = radius / h;
    } else {
        /* Farthest corner of the box-shaped ellipse: scale the box until its
         * corner reaches the farthest pixel corner. */
        float sx = fmaxf(cx, 1.0f - cx);
        float sy = fmaxf(cy, 1.0f - cy);
        rx = sqrtf(sx * sx + sy * sy);
        ry = rx;
    }
    if (!(rx > 1e-6f)) {
        rx = 1e-6f;
    }
    if (!(ry > 1e-6f)) {
        ry = 1e-6f;
    }
    g->axis[0] = cx;
    g->axis[1] = cy;
    g->axis[2] = rx;
    g->axis[3] = ry;
}

int push_gradient_quad(wn_core *c, int node, float x, float y, float w, float h,
                       float radius)
{
    const UiFill *fill;
    const WnBlobStop *stops;
    wn_gradient *g;
    int index;
    int i;
    uint8_t alpha;

    if (!wn_node_has_gradient(c, node) || w <= 0.0f || h <= 0.0f) {
        return 0;
    }
    alpha = wn_paint_alpha(c, 255u);
    if (alpha == 0u) {
        return 0;
    }
    g = gradient_slot(c);
    if (g == NULL) {
        return 0; /* out of memory: paint nothing rather than a blank fill */
    }
    index = c->gradient_count - 1;
    fill = &c->nodes[node].fill;
    stops = c->doc->stops + fill->stop_offset;
    g->kind = fill->kind == WN_BLOB_FILL_RADIAL ? WN_GRADIENT_RADIAL
                                                : WN_GRADIENT_LINEAR;
    g->stop_count = (int)fill->stop_count;
    g->repeating = (fill->flags & WN_BLOB_FILL_REPEATING) != 0u;
    if (g->kind == WN_GRADIENT_LINEAR) {
        linear_axis(g, fill->p0, w, h);
    } else {
        radial_axis(g, fill, w, h);
    }
    for (i = 0; i < g->stop_count; ++i) {
        unsigned int argb = stops[i].argb;
        g->stop_pos[i] = stops[i].pos;
        g->stop_rgba[i][0] = (float)((argb >> 16) & 0xFFu) / 255.0f;
        g->stop_rgba[i][1] = (float)((argb >> 8) & 0xFFu) / 255.0f;
        g->stop_rgba[i][2] = (float)(argb & 0xFFu) / 255.0f;
        g->stop_rgba[i][3] = (float)((argb >> 24) & 0xFFu) / 255.0f;
    }
    wn_paint_shape_quad(c, x, y, w, h, radius, (float)index,
                        g->kind == WN_GRADIENT_RADIAL ? WN_SHAPE_GRADIENT_RADIAL
                                                      : WN_SHAPE_GRADIENT_LINEAR,
                        (float)c->width, (float)c->height,
                        255u, 255u, 255u, alpha);
    return 1;
}
