/*
 * geometry.c - rect, clip and scroll queries for hit testing.
 *
 * Public pointer/hit entry points can run between a mutation and the next
 * frame, so ensure_layout_for_hit() brings geometry up to date first. The wheel
 * router bubbles to the nearest scrollable ancestor and lets the scroll service
 * clamp; the offsets reported here are vertical only (ABI v6), the x axis stays
 * internal until layout computes horizontal overflow.
 */
#include <math.h>

#include "core/scroll.h"
#include "core/wn_core_internal.h"

/* Public pointer/hit entry points can run between a mutation and the next
 * frame. Bring geometry up to date first so hidden/removed nodes never win a
 * hit even if the host has not rendered yet. */
void ensure_layout_for_hit(wn_core *core)
{
    if (core != NULL && core->needs_layout) {
        core->layout_passes += 1;
        layout_page(core, (float)core->width, (float)core->height);
        core->needs_layout = 0;
    }
}

int wn_core_wheel(wn_core *core, float x, float y, float delta_x, float delta_y)
{
    int node;
    int container = -1;
    if (core == NULL) {
        return -1;
    }
    node = wn_core_node_at(core, x, y);
    while (node >= 0) {
        if (core->nodes[node].overflow == R2_OVERFLOW_SCROLL &&
            (core->scroll_max_y[node] > 0.0f ||
             core->scroll_max_x[node] > 0.0f)) {
            container = node;
            break;
        }
        node = core->nodes[node].parent;
    }
    if (container < 0) {
        return -1;
    }
    /* x is inert while scroll_max_x == 0; the service makes it a no-op. */
    return wn_core_scroll_by(core, container, delta_x, delta_y) > 0
               ? container
               : -1;
}

/* ABI v6 diagnostics stay vertical-only; the x offset is internal. */
float wn_core_scroll_offset(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return -1.0f;
    }
    return core->scroll_y[node];
}

float wn_core_scroll_max(const wn_core *core, int node)
{
    if (!wn_core_node_is_alive(core, node)) {
        return -1.0f;
    }
    return core->scroll_max_y[node];
}

int wn_core_node_rect(wn_core *core, int node, wn_rect *out)
{
    if (core == NULL || out == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    ensure_layout_for_hit(core);
    *out = core->rects[node];
    return 0;
}

int wn_core_scroll_node_into_view(wn_core *core, int node, float margin)
{
    int container;
    wn_rect r;
    wn_rect content;
    const UiNode *cn;
    float left;
    float right;
    float top;
    float bottom;
    float next_x;
    float next_y;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    ensure_layout_for_hit(core);
    container = core->parent[node];
    while (container >= 0) {
        if (core->nodes[container].overflow == R2_OVERFLOW_SCROLL &&
            (core->scroll_max_y[container] > 0.0f ||
             core->scroll_max_x[container] > 0.0f)) {
            break;
        }
        container = core->parent[container];
    }
    if (container < 0) {
        return 0; /* nothing scrollable above: already "visible" */
    }
    r = core->rects[node];
    cn = &core->nodes[container];
    content.x = core->rects[container].x + cn->padding[3];
    content.y = core->rects[container].y + cn->padding[0];
    content.w = fmaxf(core->rects[container].w - cn->padding[1] - cn->padding[3], 0.0f);
    content.h = fmaxf(core->rects[container].h - cn->padding[0] - cn->padding[2], 0.0f);
    if (margin < 0.0f) {
        margin = 0.0f;
    }
    left = content.x + margin;
    right = content.x + content.w - margin;
    if (right < left) {
        left = content.x;
        right = content.x + content.w;
    }
    top = content.y + margin;
    bottom = content.y + content.h - margin;
    if (bottom < top) {
        top = content.y;
        bottom = content.y + content.h;
    }
    /* Same clamp for both axes. The x target is inert while max_x == 0. */
    next_x = core->scroll_x[container];
    if (r.x < left) {
        next_x -= left - r.x;
    } else if (r.x + r.w > right) {
        next_x += (r.x + r.w) - right;
    }
    next_y = core->scroll_y[container];
    if (r.y < top) {
        next_y -= top - r.y;
    } else if (r.y + r.h > bottom) {
        next_y += (r.y + r.h) - bottom;
    }
    next_x = wn_core_scroll_clamp(core, container, WN_SCROLL_X, next_x);
    next_y = wn_core_scroll_clamp(core, container, WN_SCROLL_Y, next_y);
    wn_core_scroll_by(core, container, next_x - core->scroll_x[container],
                      next_y - core->scroll_y[container]);
    return 0;
}

int wn_core_node_clip(const wn_core *core, int node, wn_rect *out)
{
    if (core == NULL || out == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    *out = core->clips[node];
    return 0;
}
