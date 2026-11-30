/*
 * hit_test.c - the pointer state machine and media-controls priority routing.
 *
 * Reverse paint-order testing keeps the original press > hover > selected
 * priority. Native media controls are tested before the DOM node on every
 * pointer phase, so a press on play/seek/mute/volume is a control event, never
 * a node click that bubbles to an actionable ancestor. Node resolution lives
 * in hit/nodes.c and the rect/clip/scroll queries in hit/geometry.c; this unit
 * is the TU that carries the recorded core -> media/media_controls.h edge.
 */
#include "media/media_controls.h"
#include "wn_core_internal.h"

/* Keep the pre-v6 click rule: a select click replaces the selection. The
 * per-node mask still lets a host mark several nodes selected directly. */
static void clear_selected(wn_core *core)
{
    int i;
    for (i = 0; i < core->node_count; ++i) {
        if (core->alive[i] && (core->state[i] & WN_STATE_SELECTED) != 0u) {
            core->state[i] = WN_STATE_CLEAR(core->state[i], WN_STATE_SELECTED);
        }
    }
}

int wn_core_pointer_up(wn_core *core, float px, float py)
{
    int hit;
    if (core == NULL) {
        return -1;
    }
    /* End a seek/volume drag first; a release over the bar always belongs to
     * the video, even when the press started on a control with no drag. */
    hit = wn_media_controls_pointer_up(core, px, py);
    if (hit >= 0) {
        core->press = -1;
        core->input_drag = -1;
        return hit;
    }
    hit = wn_core_hit_test(core, px, py);
    if (core->hover >= 0 && core->hover != hit) {
        core->state[core->hover] = WN_STATE_CLEAR(core->state[core->hover], WN_STATE_HOVER);
    }
    if (hit >= 0) {
        core->state[hit] |= (unsigned char)WN_STATE_HOVER;
    }
    core->hover = hit;
    if (core->press >= 0 && hit == core->press &&
        core->nodes[core->press].action == ACTION_SELECT) {
        clear_selected(core);
        core->state[core->press] |= (unsigned char)WN_STATE_SELECTED;
    }
    if (core->press >= 0 && input_record(core, core->press) != NULL &&
        core->input_anchor[core->press] == core->input_cursor[core->press]) {
        /* A plain click leaves no selection. */
        core->input_anchor[core->press] = -1;
    }
    if (core->press >= 0) {
        core->state[core->press] = WN_STATE_CLEAR(core->state[core->press], WN_STATE_PRESS);
    }
    core->press = -1;
    core->input_drag = -1;
    core->dirty = 1;
    return hit;
}

/* The pointer left the window or capture was lost: no node may stay hovered
 * or pressed. A drag in progress ends without touching the selection. */
void wn_core_pointer_leave(wn_core *core)
{
    if (core == NULL) {
        return;
    }
    if (core->hover >= 0 || core->press >= 0 || core->input_drag >= 0) {
        core->dirty = 1;
    }
    if (core->hover >= 0) {
        core->state[core->hover] = WN_STATE_CLEAR(core->state[core->hover], WN_STATE_HOVER);
    }
    if (core->press >= 0) {
        core->state[core->press] = WN_STATE_CLEAR(core->state[core->press], WN_STATE_PRESS);
    }
    core->hover = -1;
    core->press = -1;
    core->input_drag = -1;
    wn_media_controls_pointer_leave(core);
}

int wn_core_pointer_move(wn_core *core, float px, float py)
{
    int hit;
    int previous;
    if (core == NULL) {
        return -1;
    }
    /* A control drag keeps receiving moves outside the bar (clamped), and a
     * move over the bar hovers the owning video instead of an ancestor. */
    hit = wn_media_controls_pointer_move(core, px, py);
    if (hit >= 0) {
        return hit;
    }
    previous = core->hover;
    hit = wn_core_hit_test(core, px, py);
    if (previous >= 0 && previous != hit) {
        core->state[previous] = WN_STATE_CLEAR(core->state[previous], WN_STATE_HOVER);
    }
    if (hit >= 0) {
        core->state[hit] |= (unsigned char)WN_STATE_HOVER;
    }
    core->hover = hit;
    if (hit != previous) {
        core->dirty = 1;
    }
    /* Button held on the focused input: extend the selection from the anchor. */
    if (core->input_drag >= 0 && core->press == core->input_drag &&
        core->input_focus == core->input_drag) {
        wn_core_input_drag_to(core, core->input_drag, px);
    }
    return hit;
}

int wn_core_pointer_down(wn_core *core, float px, float py)
{
    int hit;
    if (core == NULL) {
        return -1;
    }
    /* Native media controls are tested before the DOM/video node: a press on
     * play/seek/mute/volume is a control event, never a node click that could
     * bubble to an actionable ancestor. */
    hit = wn_media_controls_pointer_down(core, px, py);
    if (hit >= 0) {
        if (core->hover >= 0 && core->hover != hit) {
            core->state[core->hover] =
                WN_STATE_CLEAR(core->state[core->hover], WN_STATE_HOVER);
        }
        if (core->press >= 0) {
            core->state[core->press] =
                WN_STATE_CLEAR(core->state[core->press], WN_STATE_PRESS);
        }
        core->hover = hit;
        core->press = -1;
        core->input_drag = -1;
        core->state[hit] |= (unsigned char)WN_STATE_HOVER;
        return hit;
    }
    hit = wn_core_hit_test(core, px, py);
    /* Pressing anywhere inside a controls video (frame included) gives it the
     * internal media keyboard focus; any other interactive press releases it.
     * The topmost painted node is used because a frame click may bubble to an
     * actionable ancestor with no media meaning of its own. */
    {
        int top = wn_core_node_at(core, px, py);
        if (top >= 0 && wn_core_node_is_video(core, top) &&
            (core->nodes[top].media_flags & WN_MEDIA_FLAG_CONTROLS) != 0u) {
            wn_media_controls_focus(core, top);
        } else {
            wn_media_controls_blur(core);
        }
    }
    if (core->hover >= 0 && core->hover != hit) {
        core->state[core->hover] = WN_STATE_CLEAR(core->state[core->hover], WN_STATE_HOVER);
    }
    if (hit >= 0) {
        core->state[hit] |= (unsigned char)WN_STATE_HOVER;
    }
    core->hover = hit;
    if (core->press >= 0 && core->press != hit) {
        core->state[core->press] = WN_STATE_CLEAR(core->state[core->press], WN_STATE_PRESS);
    }
    if (hit >= 0) {
        core->state[hit] |= (unsigned char)WN_STATE_PRESS;
    }
    core->press = hit;
    core->input_drag = -1;
    core->dirty = 1;
    if (hit >= 0 && input_record(core, hit) != NULL) {
        wn_core_focus_input(core, hit, px);
        /* Drag-select anchor starts where the click landed. */
        core->input_anchor[hit] = core->input_cursor[hit];
        core->input_drag = hit;
    } else {
        wn_core_blur_input(core);
    }
    return hit;
}
