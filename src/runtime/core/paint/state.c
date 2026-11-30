/*
 * state.c - effective state colors and font weight for paint and layout.
 *
 * CSS state styles take precedence over the data-* sugar, and the ABI v7 style
 * override layer wins over both (inline-style priority). Generated text runs
 * follow the state of their owning element instead of their own mask. Layout,
 * paint, input decorations and the native controls all read the result here;
 * nothing is cached, so a state change needs no invalidation.
 */
#include "paint_internal.h"

/* Generated text runs follow the state of their owning element (their parent
 * in the runtime tree); every other node uses its own mask. */
unsigned char wn_core_effective_state(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    if (n->kind == R2_NODE_TEXT && c->parent[node] >= 0) {
        return c->state[c->parent[node]];
    }
    return c->state[node];
}

const UiStateStyle *wn_core_state_entry(const UiNode *n, int code)
{
    unsigned char i;
    for (i = 0; i < n->state_style_count; ++i) {
        if (n->state_styles[i].state == (unsigned char)code) {
            return &n->state_styles[i];
        }
    }
    return NULL;
}

static int state_color(const UiNode *n, int code, unsigned char field,
                       unsigned int *out)
{
    const UiStateStyle *style = wn_core_state_entry(n, code);
    if (style == NULL || (style->present & field) == 0u) {
        return 0;
    }
    switch (field) {
    case R2_STATE_FIELD_BACKGROUND:
        *out = style->background;
        break;
    case R2_STATE_FIELD_TEXT:
        *out = style->text;
        break;
    default:
        *out = style->border_color;
        break;
    }
    return 1;
}

/* State weight override. `reserved` is the additive v6 field; the present bit
 * says whether it applies. */
static int state_weight(const UiNode *n, int code, int *out)
{
    const UiStateStyle *style = wn_core_state_entry(n, code);
    if (style == NULL || (style->present & R2_STATE_FIELD_FONT_WEIGHT) == 0u) {
        return 0;
    }
    *out = (int)style->reserved;
    return 1;
}

/* CSS state styles take precedence; data-* attributes remain the sugar for
 * variants without CSS. Selected is the app's base color: it shows when no
 * higher-priority state overrides the field. */
unsigned int wn_core_node_background(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    unsigned char state = wn_core_effective_state(c, node);
    unsigned int color;
    /* ABI v7: a host background override behaves like an inline style and wins
     * over the compiled state styles. It never inherits. */
    if (c->style != NULL &&
        (c->style[node].fields & WN_STYLE_BACKGROUND) != 0u) {
        return c->style[node].background;
    }
    /* A runtime class outranks the compiled state styles (inline still wins). */
    if (wn_core_class_has_field(c, node, WN_CLASS_FIELD_BACKGROUND)) {
        return n->background;
    }
    if ((state & WN_STATE_DISABLED) != 0u) {
        if (state_color(n, R2_STATE_STYLE_DISABLED, R2_STATE_FIELD_BACKGROUND,
                        &color)) {
            return color;
        }
        return n->background;
    }
    if ((state & WN_STATE_PRESS) != 0u &&
        state_color(n, R2_STATE_STYLE_PRESS, R2_STATE_FIELD_BACKGROUND, &color)) {
        return color;
    }
    if ((state & WN_STATE_HOVER) != 0u &&
        state_color(n, R2_STATE_STYLE_HOVER, R2_STATE_FIELD_BACKGROUND, &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUS_VISIBLE) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS_VISIBLE, R2_STATE_FIELD_BACKGROUND,
                    &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUSED) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS, R2_STATE_FIELD_BACKGROUND, &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUS_WITHIN) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS_WITHIN, R2_STATE_FIELD_BACKGROUND,
                    &color)) {
        return color;
    }
    if (n->action != ACTION_NONE) {
        if ((state & WN_STATE_PRESS) != 0u && n->press_bg != 0) {
            return n->press_bg;
        }
        if ((state & WN_STATE_HOVER) != 0u && n->hover_bg != 0) {
            return n->hover_bg;
        }
        if ((state & WN_STATE_SELECTED) != 0u && n->selected_bg != 0) {
            return n->selected_bg;
        }
    }
    return n->background;
}

unsigned int wn_core_node_text_color(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    unsigned char state = wn_core_effective_state(c, node);
    const WnNodeStyle *style;
    unsigned int color;
    /* ABI v7: text color inherits from the nearest self-or-ancestor override
     * and wins over the compiled state styles (inline-style priority). */
    style = wn_core_style_nearest(c, node, WN_STYLE_TEXT_COLOR);
    if (style != NULL) {
        return style->text_color;
    }
    if (wn_core_class_has_field(c, node, WN_CLASS_FIELD_TEXT_COLOR)) {
        return n->text_color;
    }
    if ((state & WN_STATE_DISABLED) != 0u) {
        if (state_color(n, R2_STATE_STYLE_DISABLED, R2_STATE_FIELD_TEXT, &color)) {
            return color;
        }
        return n->text_color;
    }
    if ((state & WN_STATE_PRESS) != 0u &&
        state_color(n, R2_STATE_STYLE_PRESS, R2_STATE_FIELD_TEXT, &color)) {
        return color;
    }
    if ((state & WN_STATE_HOVER) != 0u &&
        state_color(n, R2_STATE_STYLE_HOVER, R2_STATE_FIELD_TEXT, &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUS_VISIBLE) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS_VISIBLE, R2_STATE_FIELD_TEXT, &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUSED) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS, R2_STATE_FIELD_TEXT, &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUS_WITHIN) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS_WITHIN, R2_STATE_FIELD_TEXT, &color)) {
        return color;
    }
    return n->text_color;
}

unsigned int wn_core_node_border_color(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    unsigned char state = wn_core_effective_state(c, node);
    unsigned int color;
    if (wn_core_class_has_field(c, node, WN_CLASS_FIELD_BORDER_COLOR)) {
        return n->border_color;
    }
    if ((state & WN_STATE_DISABLED) != 0u) {
        if (state_color(n, R2_STATE_STYLE_DISABLED, R2_STATE_FIELD_BORDER, &color)) {
            return color;
        }
        return n->border_color;
    }
    if ((state & WN_STATE_PRESS) != 0u &&
        state_color(n, R2_STATE_STYLE_PRESS, R2_STATE_FIELD_BORDER, &color)) {
        return color;
    }
    if ((state & WN_STATE_HOVER) != 0u &&
        state_color(n, R2_STATE_STYLE_HOVER, R2_STATE_FIELD_BORDER, &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUS_VISIBLE) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS_VISIBLE, R2_STATE_FIELD_BORDER,
                    &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUSED) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS, R2_STATE_FIELD_BORDER, &color)) {
        return color;
    }
    if ((state & WN_STATE_FOCUS_WITHIN) != 0u &&
        state_color(n, R2_STATE_STYLE_FOCUS_WITHIN, R2_STATE_FIELD_BORDER,
                    &color)) {
        return color;
    }
    return n->border_color;
}

/* Effective font weight for layout, shaping, atlas and paint. Same priority as
 * the colors: disabled > press > hover > focus-visible > focus > focus-within
 * > base. Generated text runs read the owner's state through
 * wn_core_effective_state(). */
int wn_core_node_font_weight(const wn_core *c, int node)
{
    const UiNode *n = &c->nodes[node];
    unsigned char state = wn_core_effective_state(c, node);
    const WnNodeStyle *style;
    int weight;
    /* ABI v7: font weight follows the same inherited runtime layer and wins
     * over the compiled state weight. */
    style = wn_core_style_nearest(c, node, WN_STYLE_FONT_WEIGHT);
    if (style != NULL) {
        return style->font_weight;
    }
    if (wn_core_class_has_field(c, node, WN_CLASS_FIELD_FONT_WEIGHT)) {
        return n->font_weight;
    }
    if ((state & WN_STATE_DISABLED) != 0u) {
        if (state_weight(n, R2_STATE_STYLE_DISABLED, &weight)) {
            return weight;
        }
        return n->font_weight;
    }
    if ((state & WN_STATE_PRESS) != 0u &&
        state_weight(n, R2_STATE_STYLE_PRESS, &weight)) {
        return weight;
    }
    if ((state & WN_STATE_HOVER) != 0u &&
        state_weight(n, R2_STATE_STYLE_HOVER, &weight)) {
        return weight;
    }
    if ((state & WN_STATE_FOCUS_VISIBLE) != 0u &&
        state_weight(n, R2_STATE_STYLE_FOCUS_VISIBLE, &weight)) {
        return weight;
    }
    if ((state & WN_STATE_FOCUSED) != 0u &&
        state_weight(n, R2_STATE_STYLE_FOCUS, &weight)) {
        return weight;
    }
    if ((state & WN_STATE_FOCUS_WITHIN) != 0u &&
        state_weight(n, R2_STATE_STYLE_FOCUS_WITHIN, &weight)) {
        return weight;
    }
    return n->font_weight;
}
