/*
 * state.c - interaction state, classes and visibility.
 *
 * The mask is the source of truth; hover/press cache the single pointer-driven
 * node and FOCUS_WITHIN is derived from FOCUSED. A state transition only
 * requests a relayout when an additive state font-weight can change, so
 * color-only transitions keep the compiled geometry.
 */
#include <string.h>

#include "model_internal.h"
#include "wn_internal.h"

/* Does this node carry an additive state font-weight for `code`? State weight
 * changes layout, unlike the color fields, so state transitions must request a
 * relayout only when a weight can actually change. */
static int node_state_weight(const UiNode *n, int code)
{
    unsigned char i;
    for (i = 0; i < n->state_style_count; ++i) {
        const UiStateStyle *style = &n->state_styles[i];
        if (style->state == (unsigned char)code &&
            (style->present & R2_STATE_FIELD_FONT_WEIGHT) != 0u) {
            return 1;
        }
    }
    return 0;
}

/* `node` plus its generated text runs (the runs follow the owner's state). */
static int owner_or_text_weight(const wn_core *c, int node, int code)
{
    int child;
    if (node_state_weight(&c->nodes[node], code)) {
        return 1;
    }
    for (child = c->first_child[node]; child >= 0;
         child = c->next_sibling[child]) {
        if (c->alive[child] && c->nodes[child].kind == R2_NODE_TEXT &&
            node_state_weight(&c->nodes[child], code)) {
            return 1;
        }
    }
    return 0;
}

/* Any weight in the disabled subtree? A disabled ancestor switches every
 * descendant to its disabled entry, so the whole subtree matters. */
static int subtree_has_weight(const wn_core *c, int node, int code)
{
    int child;
    if (node_state_weight(&c->nodes[node], code)) {
        return 1;
    }
    for (child = c->first_child[node]; child >= 0;
         child = c->next_sibling[child]) {
        if (c->alive[child] && subtree_has_weight(c, child, code)) {
            return 1;
        }
    }
    return 0;
}

static int ancestor_within_weight(const wn_core *c, int node)
{
    int walk = c->parent[node];
    while (walk >= 0) {
        if (node_state_weight(&c->nodes[walk], R2_STATE_STYLE_FOCUS_WITHIN)) {
            return 1;
        }
        walk = c->parent[walk];
    }
    return 0;
}

/* Disabling clears hover/press/focus across the subtree, so any state weight
 * in it can change, not only the disabled entry. */
static int subtree_any_weight(const wn_core *c, int node)
{
    int code;
    for (code = 0; code < R2_STATE_STYLE_COUNT; ++code) {
        if (subtree_has_weight(c, node, code)) {
            return 1;
        }
    }
    return 0;
}

/* Sets needs_layout when a state transition can change the effective weight. */
static void mark_state_layout(wn_core *c, int node, int state)
{
    int needs = 0;
    if (state == WN_STATE_DISABLED) {
        needs = subtree_any_weight(c, node) || ancestor_within_weight(c, node);
    } else if (state == WN_STATE_FOCUSED || state == WN_STATE_FOCUS_VISIBLE) {
        /* A focused node also carries the derived FOCUS_WITHIN bit, so its own
         * :focus-within weight can change even though no ancestor is focused. */
        needs = owner_or_text_weight(c, node, R2_STATE_STYLE_FOCUS) ||
                owner_or_text_weight(c, node, R2_STATE_STYLE_FOCUS_VISIBLE) ||
                owner_or_text_weight(c, node, R2_STATE_STYLE_FOCUS_WITHIN) ||
                ancestor_within_weight(c, node);
    } else if (state == WN_STATE_FOCUS_WITHIN) {
        needs = owner_or_text_weight(c, node, R2_STATE_STYLE_FOCUS_WITHIN);
    } else if (state == WN_STATE_HOVER) {
        needs = owner_or_text_weight(c, node, R2_STATE_STYLE_HOVER);
    } else if (state == WN_STATE_PRESS) {
        needs = owner_or_text_weight(c, node, R2_STATE_STYLE_PRESS);
    }
    if (needs) {
        c->needs_layout = 1;
    }
}

/* Drops hover/press/focused from `node` and every descendant and blurs the
 * input focus when it points inside. Disabling a container must not leave a
 * focused (blinking, editable) input behind in its subtree. */
static void clear_interaction_subtree(wn_core *c, int node)
{
    int child;
    if (c == NULL || c->state == NULL || node < 0 || node >= c->node_count ||
        !c->alive[node]) {
        return;
    }
    c->state[node] = WN_STATE_CLEAR(c->state[node], WN_STATE_HOVER);
    c->state[node] = WN_STATE_CLEAR(c->state[node], WN_STATE_PRESS);
    c->state[node] = WN_STATE_CLEAR(c->state[node], WN_STATE_FOCUSED);
    c->state[node] = WN_STATE_CLEAR(c->state[node], WN_STATE_FOCUS_VISIBLE);
    if (c->hover == node) {
        c->hover = -1;
    }
    if (c->press == node) {
        c->press = -1;
    }
    if (c->input_focus == node) {
        if (c->input_anchor != NULL) {
            c->input_anchor[node] = -1;
        }
        c->input_focus = -1;
        /* Closing the input behind a composition must not leave the platform
         * IME (or its text) alive. */
        wn_core_ime_abort(c);
    }
    for (child = c->first_child[node]; child >= 0; child = c->next_sibling[child]) {
        clear_interaction_subtree(c, child);
    }
}

/* Test/debug hook: OR a mask without the single-hover/press rule. The
 * offscreen fixture driver uses it to render several state combinations in one
 * frame; the public ABI keeps the exclusive pointer semantics. */
void wn_core_force_state_mask(wn_core *core, int node, unsigned int mask)
{
    if (core == NULL || core->state == NULL || node < 0 ||
        node >= core->node_count || !core->alive[node]) {
        return;
    }
    core->state[node] |= (unsigned char)(mask & 0x7Fu);
    core->dirty = 1;
    /* Fixture hook: a forced state may carry a font-weight, so relayout. */
    core->needs_layout = 1;
}

void wn_core_set_state(wn_core *core, int node, int state, int enabled)
{
    if (core == NULL || core->state == NULL || node < 0 ||
        node >= core->node_count || !core->alive[node]) {
        return;
    }
    /* A disabled node (or one inside a disabled subtree) refuses the
     * interactive bits: hosts may keep driving state, but it must not make the
     * node look hovered/focused. Clearing is always allowed. */
    if (enabled && (state == WN_STATE_HOVER || state == WN_STATE_PRESS ||
                    state == WN_STATE_FOCUSED ||
                    state == WN_STATE_FOCUS_VISIBLE) &&
        wn_core_node_disabled(core, node)) {
        return;
    }
    if (state == WN_STATE_HOVER) {
        if (enabled) {
            if (core->hover >= 0 && core->hover != node) {
                core->state[core->hover] = WN_STATE_CLEAR(core->state[core->hover], WN_STATE_HOVER);
            }
            core->state[node] |= (unsigned char)WN_STATE_HOVER;
            core->hover = node;
        } else {
            core->state[node] = WN_STATE_CLEAR(core->state[node], WN_STATE_HOVER);
            if (core->hover == node) {
                core->hover = -1;
            }
        }
    } else if (state == WN_STATE_PRESS) {
        if (enabled) {
            if (core->press >= 0 && core->press != node) {
                core->state[core->press] = WN_STATE_CLEAR(core->state[core->press], WN_STATE_PRESS);
            }
            core->state[node] |= (unsigned char)WN_STATE_PRESS;
            core->press = node;
        } else {
            core->state[node] = WN_STATE_CLEAR(core->state[node], WN_STATE_PRESS);
            if (core->press == node) {
                core->press = -1;
            }
        }
    } else if (state == WN_STATE_SELECTED) {
        if (enabled) {
            core->state[node] |= (unsigned char)WN_STATE_SELECTED;
        } else {
            core->state[node] = WN_STATE_CLEAR(core->state[node], WN_STATE_SELECTED);
        }
    } else if (state == WN_STATE_FOCUSED) {
        /* Per-node, like selected: the host may mark any node focused. Input
         * focus is the only engine-driven producer. A pointer focus clears the
         * visible bit; keyboard/programmatic focus sets it separately. */
        if (enabled) {
            core->state[node] |= (unsigned char)WN_STATE_FOCUSED;
        } else {
            core->state[node] = WN_STATE_CLEAR(core->state[node], WN_STATE_FOCUSED);
            core->state[node] =
                WN_STATE_CLEAR(core->state[node], WN_STATE_FOCUS_VISIBLE);
        }
        wn_core_refresh_focus_within(core);
    } else if (state == WN_STATE_FOCUS_VISIBLE) {
        /* `:focus-visible` only makes sense while focused. A host marks a
         * keyboard/programmatic focus by passing both bits (or by using the
         * programmatic focus entry point, which sets them together). */
        if (enabled) {
            core->state[node] |= (unsigned char)WN_STATE_FOCUSED;
            core->state[node] |= (unsigned char)WN_STATE_FOCUS_VISIBLE;
        } else {
            core->state[node] =
                WN_STATE_CLEAR(core->state[node], WN_STATE_FOCUS_VISIBLE);
        }
        wn_core_refresh_focus_within(core);
    } else if (state == WN_STATE_FOCUS_WITHIN) {
        /* Derived from FOCUSED; accepted for diagnostics/fixtures without a
         * recompute so a forced ancestor style can be tested directly. */
        if (enabled) {
            core->state[node] |= (unsigned char)WN_STATE_FOCUS_WITHIN;
        } else {
            core->state[node] =
                WN_STATE_CLEAR(core->state[node], WN_STATE_FOCUS_WITHIN);
        }
    } else if (state == WN_STATE_DISABLED) {
        if (enabled) {
            /* A node that becomes disabled cannot stay hovered/pressed/focused,
             * and neither can its subtree: a focused input inside it would keep
             * its caret and accept edits. Clear both and blur the input focus
             * when it points inside. The pointer machine also refuses disabled
             * targets; this keeps the reported mask consistent for hosts that
             * drive states directly. */
            clear_interaction_subtree(core, node);
            core->state[node] |= (unsigned char)WN_STATE_DISABLED;
            wn_core_refresh_focus_within(core);
        } else {
            core->state[node] = WN_STATE_CLEAR(core->state[node], WN_STATE_DISABLED);
        }
    } else {
        return;
    }
    mark_state_layout(core, node, state);
    core->dirty = 1;
}

/* ---------------------------------------------------------------- classes */

int wn_core_set_class(wn_core *core, int node, const char *class_name, int enabled)
{
    int i;
    int slot = -1;
    int count;
    if (core == NULL || class_name == NULL || class_name[0] == '\0' ||
        node < 0 || node >= core->node_count || !core->alive[node]) {
        return -1;
    }
    if (strcmp(class_name, "hover") == 0) {
        wn_core_set_state(core, node, WN_STATE_HOVER, enabled);
        return 0;
    }
    if (strcmp(class_name, "press") == 0) {
        wn_core_set_state(core, node, WN_STATE_PRESS, enabled);
        return 0;
    }
    if (strcmp(class_name, "selected") == 0) {
        wn_core_set_state(core, node, WN_STATE_SELECTED, enabled);
        return 0;
    }
    if (strcmp(class_name, "focus") == 0) {
        wn_core_set_state(core, node, WN_STATE_FOCUSED, enabled);
        return 0;
    }
    if (strcmp(class_name, "disabled") == 0) {
        wn_core_set_state(core, node, WN_STATE_DISABLED, enabled);
        return 0;
    }

    count = core->class_count[node];
    for (i = 0; i < count; ++i) {
        if (strcmp(core->classes[node * WN_MAX_CLASSES + i], class_name) == 0) {
            slot = i;
            break;
        }
    }
    if (enabled) {
        if (slot >= 0) {
            return 0;
        }
        if (count >= WN_MAX_CLASSES) {
            return 1;
        }
        core->classes[node * WN_MAX_CLASSES + count] = wn_strdup_(class_name);
        if (core->classes[node * WN_MAX_CLASSES + count] == NULL) {
            return 1;
        }
        core->class_count[node] = (unsigned char)(count + 1);
    } else if (slot >= 0) {
        wn_free_(core->classes[node * WN_MAX_CLASSES + slot]);
        for (i = slot; i + 1 < count; ++i) {
            core->classes[node * WN_MAX_CLASSES + i] =
                core->classes[node * WN_MAX_CLASSES + i + 1];
        }
        core->classes[node * WN_MAX_CLASSES + count - 1] = NULL;
        core->class_count[node] = (unsigned char)(count - 1);
    }
    core->dirty = 1;
    return 0;
}

int wn_core_set_visible(wn_core *core, int node, int visible)
{
    int i;
    if (core == NULL || !wn_core_node_is_alive(core, node)) {
        return -1;
    }
    core->visible[node] = visible != 0 ? 1 : 0;
    if (!core->visible[node]) {
        /* Drop any state bit owned by a node inside the hidden subtree. */
        for (i = 0; i < core->node_count; ++i) {
            int walk;
            if (core->state[i] == 0u) {
                continue;
            }
            walk = i;
            while (walk >= 0 && walk != node) {
                walk = core->parent[walk];
            }
            if (walk == node) {
                core->state[i] = 0;
                if (core->hover == i) {
                    core->hover = -1;
                }
                if (core->press == i) {
                    core->press = -1;
                }
            }
        }
        if (core->input_focus >= 0) {
            int walk = core->input_focus;
            while (walk >= 0) {
                if (walk == node) {
                    core->input_anchor[core->input_focus] = -1;
                    core->input_focus = -1;
                    wn_core_ime_abort(core);
                    break;
                }
                walk = core->parent[walk];
            }
        }
    }
    wn_model_mark_dirty(core);
    return 0;
}
