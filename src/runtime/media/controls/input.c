/*
 * input.c - pointer, keyboard and drag routing for the native video bar.
 *
 * A press on play/seek/mute/volume is a control event, never a node click that
 * bubbles to an actionable ancestor. Seek and volume keep receiving moves
 * outside the bar (clamped) until release. Focus is internal to media: one
 * video owns it at a time and Space toggles play/pause.
 */
#include "media/controls_internal.h"

static void clear_drag(wn_core *core)
{
    int i;
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO) {
            core->media[i].control_drag = 0;
        }
    }
}

void wn_media_controls_focus(wn_core *core, int node)
{
    int i;
    if (core == NULL || !wn_media_controls_available(core, node)) {
        return;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO) {
            core->media[i].control_focus = (unsigned char)(i == node ? 1 : 0);
        }
    }
    core->dirty = 1;
}

void wn_media_controls_blur(wn_core *core)
{
    int i;
    int changed = 0;
    if (core == NULL) {
        return;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO &&
            core->media[i].control_focus) {
            core->media[i].control_focus = 0;
            changed = 1;
        }
    }
    if (changed) {
        core->dirty = 1;
    }
}

int wn_media_controls_focused(const wn_core *core)
{
    int i;
    if (core == NULL) {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && core->nodes[i].kind == R2_NODE_VIDEO &&
            core->media[i].control_focus) {
            return i;
        }
    }
    return -1;
}

static void toggle_play(wn_core *core, int node, const wn_media_controls_layout *layout,
                        int *changed)
{
    int state = layout->state;
    if (!layout->play_enabled) {
        return;
    }
    if (state == WN_MEDIA_STATE_PLAYING || state == WN_MEDIA_STATE_BUFFERING) {
        (void)wn_core_media_pause(core, node);
    } else {
        (void)wn_core_media_play(core, node);
    }
    if (changed != NULL) {
        *changed = 1;
    }
}

static void apply_seek(wn_core *core, int node,
                       const wn_media_controls_layout *layout, float x)
{
    float t;
    int64_t target;
    if (!layout->seek_enabled || layout->seek.w <= 0.0f ||
        layout->duration_us <= 0) {
        return;
    }
    t = (x - layout->seek.x) / layout->seek.w;
    t = clampf(t, 0.0f, 1.0f);
    target = (int64_t)((double)t * (double)layout->duration_us + 0.5);
    if (target < 0) {
        target = 0;
    }
    if (target > layout->duration_us) {
        target = layout->duration_us;
    }
    (void)wn_core_media_seek(core, node, target);
}

static void apply_volume(wn_core *core, int node,
                         const wn_media_controls_layout *layout, float x)
{
    float t;
    if (!layout->audio_enabled || !layout->shows_volume ||
        layout->volume.w <= 0.0f) {
        return;
    }
    t = (x - layout->volume.x) / layout->volume.w;
    t = clampf(t, 0.0f, 1.0f);
    (void)wn_core_media_set_volume(core, node, t);
}

int wn_media_controls_pointer_down(wn_core *core, float x, float y)
{
    wn_media_control_part part;
    wn_media_controls_layout layout;
    int node;
    if (core == NULL) {
        return -1;
    }
    node = wn_media_controls_node_at(core, x, y, &part);
    if (node < 0) {
        return -1;
    }
    wn_core_blur_input(core);
    wn_media_controls_focus(core, node);
    clear_drag(core);
    if (wn_media_controls_resolve(core, node, &layout) != 0) {
        return node;
    }
    switch (part) {
    case WN_MEDIA_CONTROL_PLAY:
        toggle_play(core, node, &layout, NULL);
        break;
    case WN_MEDIA_CONTROL_MUTE:
        if (layout.audio_enabled) {
            (void)wn_core_media_set_muted(core, node, !layout.muted);
        }
        break;
    case WN_MEDIA_CONTROL_SEEK:
        if (layout.seek_enabled) {
            core->media[node].control_drag = WN_MEDIA_CONTROL_SEEK;
            apply_seek(core, node, &layout, x);
        }
        break;
    case WN_MEDIA_CONTROL_VOLUME:
        if (layout.audio_enabled) {
            core->media[node].control_drag = WN_MEDIA_CONTROL_VOLUME;
            apply_volume(core, node, &layout, x);
        }
        break;
    case WN_MEDIA_CONTROL_BAR:
    case WN_MEDIA_CONTROL_TIME:
    case WN_MEDIA_CONTROL_NONE:
    default:
        break;
    }
    core->dirty = 1;
    return node;
}

int wn_media_controls_pointer_move(wn_core *core, float x, float y)
{
    int i;
    if (core == NULL) {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        wn_media_controls_layout layout;
        if (!core->alive[i] || core->nodes[i].kind != R2_NODE_VIDEO ||
            core->media[i].control_drag == 0) {
            continue;
        }
        if (wn_media_controls_resolve(core, i, &layout) != 0 || !layout.visible) {
            core->media[i].control_drag = 0;
            return -1;
        }
        if (core->media[i].control_drag == WN_MEDIA_CONTROL_SEEK) {
            apply_seek(core, i, &layout, x);
        } else if (core->media[i].control_drag == WN_MEDIA_CONTROL_VOLUME) {
            apply_volume(core, i, &layout, x);
        }
        return i;
    }
    {
        wn_media_control_part part;
        int node = wn_media_controls_node_at(core, x, y, &part);
        if (node >= 0) {
            int previous = core->hover;
            if (previous >= 0 && previous != node) {
                core->state[previous] =
                    WN_STATE_CLEAR(core->state[previous], WN_STATE_HOVER);
            }
            core->state[node] |= (unsigned char)WN_STATE_HOVER;
            core->hover = node;
            if (previous != node) {
                core->dirty = 1;
            }
            return node;
        }
    }
    return -1;
}

int wn_media_controls_pointer_up(wn_core *core, float x, float y)
{
    int i;
    if (core == NULL) {
        return -1;
    }
    for (i = 0; i < core->node_count; ++i) {
        wn_media_controls_layout layout;
        if (!core->alive[i] || core->nodes[i].kind != R2_NODE_VIDEO ||
            core->media[i].control_drag == 0) {
            continue;
        }
        if (wn_media_controls_resolve(core, i, &layout) == 0 && layout.visible) {
            if (core->media[i].control_drag == WN_MEDIA_CONTROL_SEEK) {
                apply_seek(core, i, &layout, x);
            } else if (core->media[i].control_drag ==
                       WN_MEDIA_CONTROL_VOLUME) {
                apply_volume(core, i, &layout, x);
            }
        }
        core->media[i].control_drag = 0;
        core->dirty = 1;
        return i;
    }
    {
        wn_media_control_part part;
        int node = wn_media_controls_node_at(core, x, y, &part);
        if (node >= 0) {
            wn_media_controls_focus(core, node);
            return node;
        }
    }
    return -1;
}

void wn_media_controls_pointer_leave(wn_core *core)
{
    if (core == NULL) {
        return;
    }
    clear_drag(core);
}

int wn_media_controls_key(wn_core *core, int key, uint32_t modifiers,
                          int *changed)
{
    int node;
    wn_media_controls_layout layout;
    if (changed != NULL) {
        *changed = 0;
    }
    if (core == NULL) {
        return -1;
    }
    node = wn_media_controls_focused(core);
    if (node < 0) {
        return -1;
    }
    if (key != WN_KEY_SPACE || modifiers != 0u) {
        return -1;
    }
    if (wn_media_controls_resolve(core, node, &layout) != 0 || !layout.visible) {
        return -1;
    }
    if (layout.play_enabled) {
        toggle_play(core, node, &layout, changed);
    }
    return node;
}

/* Public core entry point used by wn_view's key dispatch. */
int wn_core_media_key(wn_core *core, int key, uint32_t modifiers, int *changed)
{
    return wn_media_controls_key(core, key, modifiers, changed);
}
