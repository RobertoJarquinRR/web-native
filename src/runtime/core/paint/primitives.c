/*
 * primitives.c - solid, rounded, glyph, image and video geometry.
 *
 * Every push_* helper converts viewport pixels to clip space here and appends
 * to the stream owned by the core (solid, glyph, image or video). The helpers
 * apply the active paint item (transform and opacity) and grow their arrays by
 * doubling; a failed growth drops the whole primitive instead of emitting a
 * partial quad. Identity transform and opacity 1 take the early path with no
 * float math so pages without groups stay byte-identical.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "paint_internal.h"

static void ensure_vertex_capacity(wn_core *c, int needed)
{
    if (needed <= c->vertex_capacity) {
        return;
    }
    int capacity = c->vertex_capacity > 0 ? c->vertex_capacity : 64;
    while (capacity < needed) {
        capacity *= 2;
    }
    wn_vertex *grown = (wn_vertex *)realloc(c->vertices, (size_t)capacity * sizeof(wn_vertex));
    if (grown != NULL) {
        c->vertices = grown;
        c->vertex_capacity = capacity;
    }
}

static void ensure_glyph_capacity(wn_core *c, int needed)
{
    if (needed <= c->glyph_vertex_capacity) {
        return;
    }
    int capacity = c->glyph_vertex_capacity > 0 ? c->glyph_vertex_capacity : 64;
    while (capacity < needed) {
        capacity *= 2;
    }
    wn_glyph_vertex *grown = (wn_glyph_vertex *)realloc(
        c->glyph_vertices, (size_t)capacity * sizeof(wn_glyph_vertex));
    if (grown != NULL) {
        c->glyph_vertices = grown;
        c->glyph_vertex_capacity = capacity;
    }
}

static void ensure_image_capacity(wn_core *c, int needed)
{
    if (needed <= c->image_vertex_capacity) {
        return;
    }
    int capacity = c->image_vertex_capacity > 0 ? c->image_vertex_capacity : 64;
    while (capacity < needed) {
        capacity *= 2;
    }
    wn_image_vertex *grown = (wn_image_vertex *)realloc(
        c->image_vertices, (size_t)capacity * sizeof(wn_image_vertex));
    if (grown != NULL) {
        c->image_vertices = grown;
        c->image_vertex_capacity = capacity;
    }
}

static void ensure_image_batch_capacity(wn_core *c, int needed)
{
    if (needed <= c->image_batch_capacity) {
        return;
    }
    int capacity = c->image_batch_capacity > 0 ? c->image_batch_capacity : 16;
    while (capacity < needed) {
        capacity *= 2;
    }
    wn_image_batch *grown = (wn_image_batch *)realloc(
        c->image_batches, (size_t)capacity * sizeof(wn_image_batch));
    if (grown != NULL) {
        c->image_batches = grown;
        c->image_batch_capacity = capacity;
    }
}

static void ensure_video_batch_capacity(wn_core *c, int needed)
{
    if (needed <= c->video_batch_capacity) {
        return;
    }
    int capacity = c->video_batch_capacity > 0 ? c->video_batch_capacity : 8;
    while (capacity < needed) {
        capacity *= 2;
    }
    wn_video_batch *grown = (wn_video_batch *)realloc(
        c->video_batches, (size_t)capacity * sizeof(wn_video_batch));
    if (grown != NULL) {
        c->video_batches = grown;
        c->video_batch_capacity = capacity;
    }
}

/* Item fast paths. The identity/opaque case returns before any float math so
 * coordinates and colors stay bit-identical to the pre-paint-list builders. */
static int paint_transform_identity(const wn_core *c)
{
    const wn_transform *t;
    if (c->paint_item == NULL) {
        return 1;
    }
    t = &c->paint_item->transform;
    return t->m0 == 1.0f && t->m1 == 0.0f && t->m2 == 0.0f &&
           t->m3 == 1.0f && t->m4 == 0.0f && t->m5 == 0.0f;
}

/* Pixel-space transform, before the clip-space projection. The node clip stays
 * screen-space: transformed-node clipping stays axis-aligned for now. */
static void paint_map_point(const wn_core *c, float *x, float *y)
{
    const wn_transform *t;
    float px, py;
    if (paint_transform_identity(c)) {
        return;
    }
    t = &c->paint_item->transform;
    px = *x;
    py = *y;
    *x = t->m0 * px + t->m2 * py + t->m4;
    *y = t->m1 * px + t->m3 * py + t->m5;
}

/* Effective item opacity. Document opacity < 1 is carried by the item's group
 * layer (the item itself stays 1.0); this factor is the flat path and the
 * layer-cap fallback, plus the per-item value tests inject directly. Identity
 * returns 1.0 with no float math so the fast path stays byte-identical. */
static float paint_opacity(const wn_core *c)
{
    float opacity;
    if (c->paint_item == NULL) {
        return 1.0f;
    }
    opacity = c->paint_item->opacity;
    if (!(opacity > 0.0f)) {
        return 0.0f;
    }
    return opacity > 1.0f ? 1.0f : opacity;
}

/* Solid/glyph alpha multiplier. Identity returns the byte untouched. Shared
 * with gradient.c so a gradient quad fades with the item exactly like a solid
 * quad. */
uint8_t wn_paint_alpha(wn_core *c, uint8_t a)
{
    float opacity = paint_opacity(c);
    if (opacity == 1.0f || a == 0u) {
        return a;
    }
    if (opacity <= 0.0f) {
        return 0;
    }
    return (uint8_t)((float)a * opacity + 0.5f);
}

void wn_paint_use_item(wn_core *c, const WnPaintItem *item)
{
    if (c != NULL) {
        c->paint_item = item;
    }
}

static void push_vertex(wn_core *c, float x, float y, float vw, float vh,
                        uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    wn_vertex *v;
    paint_map_point(c, &x, &y);
    ensure_vertex_capacity(c, c->vertex_count + 1);
    if (c->vertex_count >= c->vertex_capacity) {
        return;
    }
    v = &c->vertices[c->vertex_count++];
    v->x = (x / vw) * 2.0f - 1.0f;
    v->y = 1.0f - (y / vh) * 2.0f;
    v->r = r;
    v->g = g;
    v->b = b;
    v->a = a;
    v->rect[0] = 0.0f;
    v->rect[1] = 0.0f;
    v->rect[2] = 0.0f;
    v->rect[3] = 0.0f;
    v->radius = 0.0f;
    v->half_width = 0.0f;
    v->aa = 0.0f;
    v->mode = WN_SHAPE_QUAD;
}

void push_quad(wn_core *c, float x, float y, float w, float h,
                      float vw, float vh, unsigned int argb)
{
    uint8_t a;
    uint8_t r, g, b;
    float x1, y1;
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }
    a = wn_paint_alpha(c, (uint8_t)((argb >> 24) & 0xFFu));
    if (a == 0) {
        return;
    }
    /* Reserve the whole quad before writing: a partial quad would paint a
     * degenerate triangle if the growth failed mid-way. */
    ensure_vertex_capacity(c, c->vertex_count + 6);
    if (c->vertex_count + 6 > c->vertex_capacity) {
        return;
    }
    r = (uint8_t)((argb >> 16) & 0xFFu);
    g = (uint8_t)((argb >> 8) & 0xFFu);
    b = (uint8_t)(argb & 0xFFu);
    x1 = x + w;
    y1 = y + h;
    push_vertex(c, x, y, vw, vh, r, g, b, a);
    push_vertex(c, x1, y, vw, vh, r, g, b, a);
    push_vertex(c, x1, y1, vw, vh, r, g, b, a);
    push_vertex(c, x, y, vw, vh, r, g, b, a);
    push_vertex(c, x1, y1, vw, vh, r, g, b, a);
    push_vertex(c, x, y1, vw, vh, r, g, b, a);
}

/* Rounded corners are a signed distance field, not a polygon: a rounded box
 * costs one quad (6 vertices) and the pixel shader keeps the 1 px band around
 * the analytic edge. The polygon below survives only for the textured image
 * clip, which needs UVs along the outline. */
#define WN_CORNER_SEGMENTS 8
#define WN_ROUND_POINTS (4 * (WN_CORNER_SEGMENTS + 1))
#define WN_PI_ 3.14159265358979323846f

static void rounded_outline(float x, float y, float w, float h, float radius,
                            float points[WN_ROUND_POINTS][2])
{
    const float half_pi = WN_PI_ * 0.5f;
    float centers_x[4];
    float centers_y[4];
    float start[4];
    int corner;
    int step;
    int count = 0;
    centers_x[0] = x + w - radius;
    centers_x[1] = x + w - radius;
    centers_x[2] = x + radius;
    centers_x[3] = x + radius;
    centers_y[0] = y + radius;
    centers_y[1] = y + h - radius;
    centers_y[2] = y + h - radius;
    centers_y[3] = y + radius;
    start[0] = -half_pi;
    start[1] = 0.0f;
    start[2] = half_pi;
    start[3] = WN_PI_;
    for (corner = 0; corner < 4; ++corner) {
        for (step = 0; step <= WN_CORNER_SEGMENTS; ++step) {
            float angle = start[corner] +
                          half_pi * ((float)step / (float)WN_CORNER_SEGMENTS);
            points[count][0] = centers_x[corner] + radius * cosf(angle);
            points[count][1] = centers_y[corner] + radius * sinf(angle);
            ++count;
        }
    }
}

/* Antialias width in pixels stored on every SDF vertex. */
#define WN_SDF_AA_PX 1.0f

/* Shape vertex: `rect` is in view pixels after the item transform so the
 * shader can evaluate the field against SV_Position. Identity (the only
 * transform the paint list produces today) skips the float math entirely. */
static void push_shape_vertex(wn_core *c, float x, float y,
                              float rx0, float ry0, float rx1, float ry1,
                              float radius, float half_width, float mode,
                              float vw, float vh,
                              uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    wn_vertex *v;
    paint_map_point(c, &x, &y);
    ensure_vertex_capacity(c, c->vertex_count + 1);
    if (c->vertex_count >= c->vertex_capacity) {
        return;
    }
    v = &c->vertices[c->vertex_count++];
    v->x = (x / vw) * 2.0f - 1.0f;
    v->y = 1.0f - (y / vh) * 2.0f;
    v->r = r;
    v->g = g;
    v->b = b;
    v->a = a;
    v->rect[0] = rx0;
    v->rect[1] = ry0;
    v->rect[2] = rx1;
    v->rect[3] = ry1;
    v->radius = radius;
    v->half_width = half_width;
    v->aa = WN_SDF_AA_PX;
    v->mode = mode;
}

/* One quad covering the outer box; the shader clips the corners. A nonzero
 * `half_width` turns a filled box into a hollow ring: the band
 * |sd| <= half_width around the box inset by half_width, i.e. the same
 * outer/inner pair the tessellated ring used to draw. Gradient quads reuse
 * the same SDF edge and put their descriptor index in `half_width`
 * (gradient.c). */
void wn_paint_shape_quad(wn_core *c, float x, float y, float w, float h,
                            float radius, float half_width, float mode,
                            float vw, float vh,
                            uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    static const float corner_u[6] = { 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f };
    static const float corner_v[6] = { 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f };
    float rx0 = x, ry0 = y, rx1 = x + w, ry1 = y + h;
    int i;
    if (!paint_transform_identity(c)) {
        float sx, sy;
        paint_map_point(c, &rx0, &ry0);
        paint_map_point(c, &rx1, &ry1);
        if (rx1 < rx0) {
            float swap = rx0;
            rx0 = rx1;
            rx1 = swap;
        }
        if (ry1 < ry0) {
            float swap = ry0;
            ry0 = ry1;
            ry1 = swap;
        }
        sx = w > 0.0f ? (rx1 - rx0) / w : 1.0f;
        sy = h > 0.0f ? (ry1 - ry0) / h : 1.0f;
        radius *= fminf(sx, sy);
    }
    /* Reserve the whole quad before writing (a partial one would paint a
     * degenerate triangle if the growth failed mid-way). */
    ensure_vertex_capacity(c, c->vertex_count + 6);
    if (c->vertex_count + 6 > c->vertex_capacity) {
        return;
    }
    for (i = 0; i < 6; ++i) {
        push_shape_vertex(c, x + corner_u[i] * w, y + corner_v[i] * h,
                          rx0, ry0, rx1, ry1, radius, half_width, mode,
                          vw, vh, r, g, b, a);
    }
}

/* Filled rounded box: one SDF quad. A zero/negative radius keeps the exact
 * 6-vertex push_quad path so pages without border-radius stay byte-identical
 * (and keep the cheaper solid pipeline). */
void push_rounded_quad(wn_core *c, float x, float y, float w, float h,
                              float radius, float vw, float vh,
                              unsigned int argb)
{
    uint8_t a, r, g, b;
    float limit;
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }
    a = wn_paint_alpha(c, (uint8_t)((argb >> 24) & 0xFFu));
    if (a == 0) {
        return;
    }
    limit = 0.5f * fminf(w, h);
    if (radius > limit) {
        radius = limit;
    }
    if (radius <= 0.5f) {
        push_quad(c, x, y, w, h, vw, vh, argb);
        return;
    }
    r = (uint8_t)((argb >> 16) & 0xFFu);
    g = (uint8_t)((argb >> 8) & 0xFFu);
    b = (uint8_t)(argb & 0xFFu);
    wn_paint_shape_quad(c, x, y, w, h, radius, 0.0f, WN_SHAPE_FILL,
                        vw, vh, r, g, b, a);
}

void push_box_shape(wn_core *c, float x, float y, float w, float h,
                           float radius, unsigned int argb)
{
    push_rounded_quad(c, x, y, w, h, radius,
                      (float)c->width, (float)c->height, argb);
}

void wn_paint_box(wn_core *c, float x, float y, float w, float h,
                  float radius, unsigned int argb)
{
    push_box_shape(c, x, y, w, h, radius, argb);
}

/* Hollow rounded ring (input focus ring): band between the outer rounded rect
 * and the same rect inset by `ring`. The SDF form centers the band on the rect
 * inset by half the ring width, which reproduces the old inner radius
 * (radius - ring, clamped) exactly. A square box keeps the exact 4-quad path
 * so inputs without border-radius stay byte-identical. */
void push_rounded_ring(wn_core *c, float x, float y, float w, float h,
                              float radius, float ring, unsigned int argb)
{
    uint8_t a, r, g, b;
    float limit;
    if (w <= 0.0f || h <= 0.0f || ring <= 0.0f) {
        return;
    }
    a = wn_paint_alpha(c, (uint8_t)((argb >> 24) & 0xFFu));
    if (a == 0u) {
        return;
    }
    if (radius <= 0.5f) {
        const float vw = (float)c->width;
        const float vh = (float)c->height;
        push_quad(c, x, y, w, ring, vw, vh, argb);
        push_quad(c, x, y + h - ring, w, ring, vw, vh, argb);
        push_quad(c, x, y, ring, h, vw, vh, argb);
        push_quad(c, x + w - ring, y, ring, h, vw, vh, argb);
        return;
    }
    if (w - ring * 2.0f <= 0.0f || h - ring * 2.0f <= 0.0f) {
        return;
    }
    limit = 0.5f * fminf(w, h);
    if (radius > limit) {
        radius = limit;
    }
    r = (uint8_t)((argb >> 16) & 0xFFu);
    g = (uint8_t)((argb >> 8) & 0xFFu);
    b = (uint8_t)(argb & 0xFFu);
    wn_paint_shape_quad(c, x, y, w, h, radius, ring * 0.5f, WN_SHAPE_RING,
                        (float)c->width, (float)c->height, r, g, b, a);
}

/* Approximate the first non-inset box-shadow with three translucent layers:
 * the outer one is the blur-cap (lowest alpha), the inner one the spread-only
 * box. They are painted largest first so overlap accumulates towards the box.
 * v1 draws filled layers behind the node; an opaque background hides the part
 * under the border box (documented limitation for semi-transparent fills). */
void push_box_shadow(wn_core *c, const UiNode *n, const wn_rect *r)
{
    static const float layer_alpha[3] = { 0.50f, 0.35f, 0.25f };
    static const float layer_expand[3] = { 1.00f, 0.50f, 0.00f };
    unsigned int color = n->shadow_color;
    unsigned int a = (color >> 24) & 0xFFu;
    float blur;
    int layer;
    if (a == 0u) {
        return;
    }
    blur = fmaxf(n->shadow_blur, 0.0f);
    for (layer = 0; layer < 3; ++layer) {
        float expand = n->shadow_spread + blur * layer_expand[layer];
        unsigned int alpha = (unsigned int)((float)a * layer_alpha[layer] + 0.5f);
        unsigned int layer_color = (alpha << 24) | (color & 0x00FFFFFFu);
        push_box_shape(c,
                       r->x + n->shadow_x - expand,
                       r->y + n->shadow_y - expand,
                       r->w + expand * 2.0f,
                       r->h + expand * 2.0f,
                       n->border_radius + expand,
                       layer_color);
    }
}


static void push_glyph_vertex(wn_core *c, float x, float y, float u, float v,
                              float vw, float vh,
                              uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    wn_glyph_vertex *out;
    paint_map_point(c, &x, &y);
    ensure_glyph_capacity(c, c->glyph_vertex_count + 1);
    if (c->glyph_vertex_count >= c->glyph_vertex_capacity) {
        return;
    }
    out = &c->glyph_vertices[c->glyph_vertex_count++];
    out->x = (x / vw) * 2.0f - 1.0f;
    out->y = 1.0f - (y / vh) * 2.0f;
    out->u = u;
    out->v = v;
    out->r = r;
    out->g = g;
    out->b = b;
    out->a = a;
}

void push_glyph_quad(wn_core *c, float x, float y, float w, float h,
                            float u0, float v0, float u1, float v1,
                            float vw, float vh,
                            uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    float x1 = x + w, y1 = y + h;
    a = wn_paint_alpha(c, a);
    if (a == 0u) {
        return;
    }
    /* Reserve the whole glyph up front: a half-written quad would paint a
     * degenerate triangle if the growth failed mid-way. */
    ensure_glyph_capacity(c, c->glyph_vertex_count + 6);
    if (c->glyph_vertex_count + 6 > c->glyph_vertex_capacity) {
        return;
    }
    push_glyph_vertex(c, x, y, u0, v0, vw, vh, r, g, b, a);
    push_glyph_vertex(c, x1, y, u1, v0, vw, vh, r, g, b, a);
    push_glyph_vertex(c, x1, y1, u1, v1, vw, vh, r, g, b, a);
    push_glyph_vertex(c, x, y, u0, v0, vw, vh, r, g, b, a);
    push_glyph_vertex(c, x1, y1, u1, v1, vw, vh, r, g, b, a);
    push_glyph_vertex(c, x, y1, u0, v1, vw, vh, r, g, b, a);
}

static void push_image_vertex(wn_core *c, float x, float y, float u, float v,
                              float vw, float vh, float a)
{
    wn_image_vertex *out;
    paint_map_point(c, &x, &y);
    ensure_image_capacity(c, c->image_vertex_count + 1);
    if (c->image_vertex_count >= c->image_vertex_capacity) {
        return;
    }
    out = &c->image_vertices[c->image_vertex_count++];
    out->x = (x / vw) * 2.0f - 1.0f;
    out->y = 1.0f - (y / vh) * 2.0f;
    out->u = u;
    out->v = v;
    out->a = a;
}

/* An image is clipped by its own border-radius, or by the radius of a parent
 * with overflow:hidden (the media-library pilot cards rely on this). The
 * parent radius is reduced by its border width, matching the padding-box clip.
 * Uniform radius only; the same value rounds all corners. */
static float image_corner_radius(const wn_core *c, int node, float w, float h)
{
    const UiNode *n = &c->nodes[node];
    float radius = n->border_radius;
    if (radius <= 0.0f && c->parent[node] >= 0) {
        const UiNode *parent = &c->nodes[c->parent[node]];
        if (parent->overflow == R2_OVERFLOW_HIDDEN && parent->border_radius > 0.0f) {
            radius = parent->border_radius - parent->border_width;
        }
    }
    if (radius > 0.0f) {
        float limit = 0.5f * fminf(w, h);
        if (radius > limit) {
            radius = limit;
        }
    }
    return radius > 0.5f ? radius : 0.0f;
}

static void push_image_textured(wn_core *c, float x, float y, float w, float h,
                                float u0, float v0, float u1, float v1,
                                float radius)
{
    float vw = (float)c->width;
    float vh = (float)c->height;
    float x1 = x + w;
    float y1 = y + h;
    float a = paint_opacity(c);
    int needed = radius > 0.5f ? WN_ROUND_POINTS * 3 : 6;
    if (a <= 0.0f) {
        return;
    }
    ensure_image_capacity(c, c->image_vertex_count + needed);
    if (c->image_vertex_count + needed > c->image_vertex_capacity) {
        return;
    }
    if (radius <= 0.5f) {
        push_image_vertex(c, x, y, u0, v0, vw, vh, a);
        push_image_vertex(c, x1, y, u1, v0, vw, vh, a);
        push_image_vertex(c, x1, y1, u1, v1, vw, vh, a);
        push_image_vertex(c, x, y, u0, v0, vw, vh, a);
        push_image_vertex(c, x1, y1, u1, v1, vw, vh, a);
        push_image_vertex(c, x, y1, u0, v1, vw, vh, a);
    } else {
        float points[WN_ROUND_POINTS][2];
        float cx = x + w * 0.5f;
        float cy = y + h * 0.5f;
        float cu = (u0 + u1) * 0.5f;
        float cv = (v0 + v1) * 0.5f;
        int i;
        rounded_outline(x, y, w, h, radius, points);
        for (i = 0; i < WN_ROUND_POINTS; ++i) {
            int next = (i + 1) % WN_ROUND_POINTS;
            float u_a = u0 + (points[i][0] - x) / w * (u1 - u0);
            float v_a = v0 + (points[i][1] - y) / h * (v1 - v0);
            float u_b = u0 + (points[next][0] - x) / w * (u1 - u0);
            float v_b = v0 + (points[next][1] - y) / h * (v1 - v0);
            push_image_vertex(c, cx, cy, cu, cv, vw, vh, a);
            push_image_vertex(c, points[i][0], points[i][1], u_a, v_a, vw, vh, a);
            push_image_vertex(c, points[next][0], points[next][1], u_b, v_b, vw, vh, a);
        }
    }
}

/* object-fit fill/cover/contain -> destination quad + source UVs. The same
 * math serves `<img>` and the `<video>` poster: the caller supplies the
 * resource path and its intrinsic size. `intrinsic_w/h <= 0` means unknown and
 * fill is used without cropping. */
static void push_replaced_quad(wn_core *c, int node, const wn_rect *clip,
                               const char *src, float iw, float ih)
{
    const UiNode *n = &c->nodes[node];
    const wn_rect *r = &c->rects[node];
    wn_image_batch *batch;
    float x = r->x + n->padding[3];
    float y = r->y + n->padding[0];
    float w = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
    float h = fmaxf(r->h - n->padding[0] - n->padding[2], 0.0f);
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    float radius;
    int vertices;

    if (src == NULL || src[0] == '\0' || w <= 0.0f || h <= 0.0f) {
        return;
    }
    if (paint_opacity(c) <= 0.0f) {
        return; /* opacity: 0 contributes no geometry (and no empty batch) */
    }
    if (iw > 0.0f && ih > 0.0f) {
        if (n->object_fit == R2_OBJECT_FIT_COVER) {
            float sx = w / iw;
            float sy = h / ih;
            float scale = sx > sy ? sx : sy;
            float vis_w = w / scale;
            float vis_h = h / scale;
            u0 = ((iw - vis_w) * 0.5f) / iw;
            v0 = ((ih - vis_h) * 0.5f) / ih;
            u1 = 1.0f - u0;
            v1 = 1.0f - v0;
        } else if (n->object_fit == R2_OBJECT_FIT_CONTAIN) {
            float sx = w / iw;
            float sy = h / ih;
            float scale = sx < sy ? sx : sy;
            float draw_w = iw * scale;
            float draw_h = ih * scale;
            x += (w - draw_w) * 0.5f;
            y += (h - draw_h) * 0.5f;
            w = draw_w;
            h = draw_h;
        }
    }
    radius = image_corner_radius(c, node, w, h);
    vertices = radius > 0.5f ? WN_ROUND_POINTS * 3 : 6;

    ensure_image_batch_capacity(c, c->image_batch_count + 1);
    if (c->image_batch_count >= c->image_batch_capacity) {
        return;
    }
    if (c->image_batch_count > 0) {
        wn_image_batch *last = &c->image_batches[c->image_batch_count - 1];
        if (last->src != NULL && strcmp(last->src, src) == 0 &&
            last->clip_x == clip->x && last->clip_y == clip->y &&
            last->clip_w == clip->w && last->clip_h == clip->h) {
            last->count += vertices;
            batch = last;
            goto push_vertices;
        }
    }
    batch = &c->image_batches[c->image_batch_count++];
    batch->first = c->image_vertex_count;
    batch->count = vertices;
    batch->clip_x = clip->x;
    batch->clip_y = clip->y;
    batch->clip_w = clip->w;
    batch->clip_h = clip->h;
    batch->src = src;

push_vertices:
    (void)batch;
    push_image_textured(c, x, y, w, h, u0, v0, u1, v1, radius);
}

void push_image_quad(wn_core *c, int node, const wn_rect *clip)
{
    const UiNode *n = &c->nodes[node];
    push_replaced_quad(c, node, clip, wn_core_node_image_src(c, node),
                       n->image_width, n->image_height);
}

/* A video poster is painted through the same image path; the poster file is
 * part of the document's media intent and the renderer's path-keyed cache. */
#define WN_VIDEO_INTRINSIC_W 300.0f
#define WN_VIDEO_INTRINSIC_H 150.0f

void push_video_poster(wn_core *c, int node, const wn_rect *clip)
{
    const WnMediaNode *m = &c->media[node];
    float iw = m->intrinsic_w > 0.0f ? m->intrinsic_w : WN_VIDEO_INTRINSIC_W;
    float ih = m->intrinsic_h > 0.0f ? m->intrinsic_h : WN_VIDEO_INTRINSIC_H;
    push_replaced_quad(c, node, clip, wn_core_node_media_poster(c, node), iw, ih);
}

/* The latest decoded frame, uploaded by the renderer's video sink. The quad
 * reuses the image vertex stream; the batch carries the opaque texture id. */
void push_video_frame(wn_core *c, int node, const wn_rect *clip)
{
    const UiNode *n = &c->nodes[node];
    const WnMediaNode *m = &c->media[node];
    const wn_rect *r = &c->rects[node];
    wn_video_batch *batch;
    float x = r->x + n->padding[3];
    float y = r->y + n->padding[0];
    float w = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
    float h = fmaxf(r->h - n->padding[0] - n->padding[2], 0.0f);
    float iw = (float)m->frame_width;
    float ih = (float)m->frame_height;
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    float radius;
    int vertices;
    int first;

    if (m->frame_texture == 0 || iw <= 0.0f || ih <= 0.0f ||
        w <= 0.0f || h <= 0.0f || paint_opacity(c) <= 0.0f) {
        return;
    }
    if (n->object_fit == R2_OBJECT_FIT_COVER) {
        float sx = w / iw;
        float sy = h / ih;
        float scale = sx > sy ? sx : sy;
        float vis_w = w / scale;
        float vis_h = h / scale;
        u0 = ((iw - vis_w) * 0.5f) / iw;
        v0 = ((ih - vis_h) * 0.5f) / ih;
        u1 = 1.0f - u0;
        v1 = 1.0f - v0;
    } else if (n->object_fit == R2_OBJECT_FIT_CONTAIN) {
        float sx = w / iw;
        float sy = h / ih;
        float scale = sx < sy ? sx : sy;
        float draw_w = iw * scale;
        float draw_h = ih * scale;
        x += (w - draw_w) * 0.5f;
        y += (h - draw_h) * 0.5f;
        w = draw_w;
        h = draw_h;
    }
    radius = image_corner_radius(c, node, w, h);
    vertices = radius > 0.5f ? WN_ROUND_POINTS * 3 : 6;
    ensure_video_batch_capacity(c, c->video_batch_count + 1);
    if (c->video_batch_count >= c->video_batch_capacity) {
        return;
    }
    first = c->image_vertex_count;
    if (c->video_batch_count > 0) {
        wn_video_batch *last = &c->video_batches[c->video_batch_count - 1];
        if (last->texture == m->frame_texture &&
            last->rotation_deg == m->frame_rotation &&
            last->clip_x == clip->x && last->clip_y == clip->y &&
            last->clip_w == clip->w && last->clip_h == clip->h) {
            last->count += vertices;
            push_image_textured(c, x, y, w, h, u0, v0, u1, v1, radius);
            return;
        }
    }
    batch = &c->video_batches[c->video_batch_count++];
    batch->first = first;
    batch->count = vertices;
    batch->clip_x = clip->x;
    batch->clip_y = clip->y;
    batch->clip_w = clip->w;
    batch->clip_h = clip->h;
    batch->texture = m->frame_texture;
    batch->format = m->frame_format;
    batch->color = m->frame_color;
    batch->rotation_deg = m->frame_rotation;
    batch->flags = 0;
    push_image_textured(c, x, y, w, h, u0, v0, u1, v1, radius);
}

int video_has_frame(const wn_core *c, int node)
{
    return c->media != NULL && c->media[node].frame_texture != 0;
}

/* Neutral fill used while a video has no poster. It is not a frame and not a
 * player: it exists so the replaced box is visible and testable. The color is
 * deliberately neutral (no engine copy/i18n). */
#define WN_VIDEO_PLACEHOLDER_COLOR 0xFF232A36u

void push_video_placeholder(wn_core *c, int node, const wn_rect *clip)
{
    const UiNode *n = &c->nodes[node];
    const wn_rect *r = &c->rects[node];
    float x = r->x + n->padding[3];
    float y = r->y + n->padding[0];
    float w = fmaxf(r->w - n->padding[1] - n->padding[3], 0.0f);
    float h = fmaxf(r->h - n->padding[0] - n->padding[2], 0.0f);
    float radius;
    if (w <= 0.0f || h <= 0.0f || paint_opacity(c) <= 0.0f) {
        return;
    }
    radius = image_corner_radius(c, node, w, h);
    set_solid_clip(c, clip);
    push_box_shape(c, x, y, w, h, radius, WN_VIDEO_PLACEHOLDER_COLOR);
}
