/*
 * class.c - blob v8 runtime class cascade: per-slot overlay and recompute.
 *
 * Step 1 stored CLASSES/RULES and the compiled per-node mask. This unit makes
 * set_class real: a node's effective style is rebuilt from
 *
 *   1. the compiled base (the document node, or a clone snapshot),
 *   2. inherited class values for generated text runs,
 *   3. the active class rules (class_apply.c), ordered by
 *      (specificity, RULES order), with !important per property,
 *   4. the host's inline overrides: colours/fonts through the style layer at
 *      read time, geometry through WnNodeClass.geom here.
 *
 * The compiled mask is a document fact and stays in the base: the runtime
 * layer starts empty, so a document that never toggles a class renders
 * byte-identically. Clearing every class restores the compiled style.
 * No allocation happens per toggle: the rule-order scratch lives on the core
 * and only a dynamic node's first class use takes a one-time base snapshot.
 */
#include <stdlib.h>
#include <string.h>

#include "class_internal.h"
#include "model_internal.h"

static int overlay_active(const WnNodeClass *state)
{
    int word;
    if (state->fields != 0u) {
        return 1;
    }
    for (word = 0; word < WN_MAX_DOC_CLASS_WORDS; ++word) {
        if (state->mask[word] != 0u) {
            return 1;
        }
    }
    return 0;
}

/* The compiled base of a slot. Compiled nodes borrow the immutable document;
 * a dynamic node keeps one snapshot, taken lazily on its first class use. */
static const UiNode *node_base(wn_core *c, int node)
{
    if (node < c->doc->node_count && !c->dynamic_node[node]) {
        return &c->doc->nodes[node];
    }
    if (c->class_base[node] == NULL) {
        UiNode *snapshot = (UiNode *)malloc(sizeof(UiNode));
        if (snapshot == NULL) {
            return NULL;
        }
        *snapshot = c->nodes[node];
        c->class_base[node] = snapshot;
    }
    return c->class_base[node];
}

int wn_core_class_overlay_active(const wn_core *c, int node)
{
    if (c == NULL || c->class_state == NULL || node < 0 ||
        node >= c->node_count || !c->alive[node]) {
        return 0;
    }
    return overlay_active(&c->class_state[node]);
}

void wn_core_class_free_slot(wn_core *c, int node)
{
    if (c == NULL || c->class_state == NULL || node < 0 ||
        node >= c->node_count) {
        return;
    }
    free(c->class_base[node]);
    c->class_base[node] = NULL;
    memset(&c->class_state[node], 0, sizeof(c->class_state[node]));
}

int wn_core_class_clone(wn_core *c, int src, int dst)
{
    const UiNode *base = NULL;
    c->class_state[dst] = c->class_state[src];
    c->class_base[dst] = NULL;
    if (!overlay_active(&c->class_state[src])) {
        /* No runtime class on the template: the clone needs no snapshot. A
         * later first toggle takes it from the (still compiled) fields. */
        return 0;
    }
    if (src < c->doc->node_count && !c->dynamic_node[src]) {
        base = &c->doc->nodes[src];
    } else if (c->class_base[src] != NULL) {
        base = c->class_base[src];
    } else {
        base = &c->nodes[src];
    }
    {
        UiNode *snapshot = (UiNode *)malloc(sizeof(UiNode));
        if (snapshot == NULL) {
            return -1;
        }
        *snapshot = *base;
        c->class_base[dst] = snapshot;
    }
    return 0;
}

uint32_t wn_core_class_mask_word(const wn_core *c, int node, int word)
{
    if (c == NULL || c->class_state == NULL || word < 0 ||
        word >= WN_MAX_DOC_CLASS_WORDS || !wn_core_node_is_alive(c, node)) {
        return 0u;
    }
    return c->class_state[node].mask[word];
}

uint32_t wn_core_class_id(const wn_core *c, const char *name)
{
    if (c == NULL || c->doc == NULL) {
        return 0u;
    }
    return wn_document_class_id(c->doc, name);
}

int wn_core_class_has_field(const wn_core *c, int node, unsigned int field)
{
    if (c == NULL || c->class_state == NULL || node < 0 ||
        node >= c->node_count || !c->alive[node]) {
        return 0;
    }
    return (c->class_state[node].fields & field) != 0u;
}

static void reset_from_base(UiNode *n, const UiNode *base)
{
    n->kind = base->kind;
    n->direction = base->direction;
    n->justify = base->justify;
    n->align = base->align;
    n->wrap = base->wrap;
    n->width = base->width;
    n->height = base->height;
    n->width_pct = base->width_pct;
    n->height_pct = base->height_pct;
    memcpy(n->margin, base->margin, sizeof(n->margin));
    memcpy(n->padding, base->padding, sizeof(n->padding));
    n->background = base->background;
    n->text_color = base->text_color;
    n->gap = base->gap;
    n->font_size = base->font_size;
    n->grid_mode = base->grid_mode;
    n->grid_column_px = base->grid_column_px;
    n->grid_auto_rows = base->grid_auto_rows;
    n->row_gap = base->row_gap;
    n->column_gap = base->column_gap;
    n->overflow = base->overflow;
    n->object_fit = base->object_fit;
    n->border_width = base->border_width;
    n->border_color = base->border_color;
    n->border_radius = base->border_radius;
    n->shadow_x = base->shadow_x;
    n->shadow_y = base->shadow_y;
    n->shadow_blur = base->shadow_blur;
    n->shadow_spread = base->shadow_spread;
    n->shadow_color = base->shadow_color;
    n->text_align = base->text_align;
    n->line_height = base->line_height;
    n->margin_auto = base->margin_auto;
    n->box_sizing = base->box_sizing;
    n->flex_grow = base->flex_grow;
    n->flex_shrink = base->flex_shrink;
    n->flex_basis = base->flex_basis;
    n->font_family = base->font_family;
    n->font_weight = base->font_weight;
    n->opacity = base->opacity;
    n->z_index = base->z_index;
    memcpy(n->inset, base->inset, sizeof(n->inset));
    n->inset_mask = base->inset_mask;
    n->calc_flags = base->calc_flags;
    n->text_flags = base->text_flags;
    /* Blob v10: a class toggle resets to the compiled base and must keep the
     * gradient/aspect-ratio payload (no class rule changes them yet). */
    n->fill = base->fill;
    n->aspect_ratio = base->aspect_ratio;
    n->aspect_declared = base->aspect_declared;
}

/* A generated text run follows the owner's class for the inherited fields. */
static void apply_inherited(wn_core *c, int node)
{
    int parent = c->parent[node];
    const WnNodeClass *owner;
    const UiNode *source;
    UiNode *n = &c->nodes[node];
    WnNodeClass *state = &c->class_state[node];
    if (parent < 0) {
        return;
    }
    owner = &c->class_state[parent];
    source = &c->nodes[parent];
    if ((owner->fields & WN_CLASS_FIELD_TEXT_COLOR) != 0u) {
        n->text_color = source->text_color;
        state->fields |= WN_CLASS_FIELD_TEXT_COLOR;
    }
    if ((owner->fields & WN_CLASS_FIELD_FONT_SIZE) != 0u) {
        n->font_size = source->font_size;
        state->fields |= WN_CLASS_FIELD_FONT_SIZE;
    }
    if ((owner->fields & WN_CLASS_FIELD_FONT_FAMILY) != 0u) {
        n->font_family = source->font_family;
        state->fields |= WN_CLASS_FIELD_FONT_FAMILY;
    }
    if ((owner->fields & WN_CLASS_FIELD_FONT_WEIGHT) != 0u) {
        n->font_weight = source->font_weight;
        state->fields |= WN_CLASS_FIELD_FONT_WEIGHT;
    }
    if ((owner->fields & WN_CLASS_FIELD_LINE_HEIGHT) != 0u) {
        n->line_height = source->line_height;
        state->fields |= WN_CLASS_FIELD_LINE_HEIGHT;
    }
    if ((owner->fields & WN_CLASS_FIELD_TEXT_ALIGN) != 0u) {
        n->text_align = source->text_align;
        state->fields |= WN_CLASS_FIELD_TEXT_ALIGN;
    }
    if ((owner->fields & WN_CLASS_FIELD_TEXT_OVERFLOW) != 0u) {
        /* The compiled flag lives on the generated run and requires a clipped
         * owner, exactly like the frontend's text_extras. */
        if ((source->text_flags & WN_TEXT_FLAG_ELLIPSIS) != 0u &&
            source->overflow == R2_OVERFLOW_HIDDEN) {
            n->text_flags |= WN_TEXT_FLAG_ELLIPSIS;
        } else {
            n->text_flags &= ~(unsigned int)WN_TEXT_FLAG_ELLIPSIS;
        }
        state->fields |= WN_CLASS_FIELD_TEXT_OVERFLOW;
    }
}

static void apply_geom(wn_core *c, int node)
{
    WnNodeClass *state = &c->class_state[node];
    UiNode *n = &c->nodes[node];
    if ((state->geom & WN_CLASS_GEOM_WIDTH) != 0u) {
        n->width = state->width;
        n->width_pct = 0.0f;
    }
    if ((state->geom & WN_CLASS_GEOM_HEIGHT) != 0u) {
        n->height = state->height;
        n->height_pct = 0.0f;
    }
    if ((state->geom & WN_CLASS_GEOM_INSET_X) != 0u) {
        n->inset[1] = state->inset[1];
        n->inset[3] = state->inset[3];
        n->inset_mask = (n->inset_mask & ~WN_CLASS_INSET_X_BITS) |
                        (state->inset_mask & WN_CLASS_INSET_X_BITS);
    }
    if ((state->geom & WN_CLASS_GEOM_INSET_Y) != 0u) {
        n->inset[0] = state->inset[0];
        n->inset[2] = state->inset[2];
        n->inset_mask = (n->inset_mask & ~WN_CLASS_INSET_Y_BITS) |
                        (state->inset_mask & WN_CLASS_INSET_Y_BITS);
    }
}


static void recompute_node(wn_core *c, int node, int inherit)
{
    const UiNode *base;
    WnClassLayoutKey before;
    WnClassLayoutKey after;
    int child;
    if (!wn_core_node_is_alive(c, node)) {
        return;
    }
    base = node_base(c, node);
    if (base == NULL) {
        return; /* out of memory: leave the node untouched */
    }
    wn_class_fill_layout_key(c, node, &before);
    c->class_state[node].fields = 0u;
    reset_from_base(&c->nodes[node], base);
    if (inherit) {
        apply_inherited(c, node);
    }
    wn_class_merge_style(c, node, base);
    /* Blob v10: token overrides are a document layer above the class rules;
     * inline geometry is still applied last and keeps priority. */
    wn_class_apply_token_decls(c, node, base);
    apply_geom(c, node);
    wn_class_fill_layout_key(c, node, &after);
    if (memcmp(&before, &after, sizeof(before)) != 0) {
        c->needs_layout = 1;
    }
    c->dirty = 1;
    for (child = c->first_child[node]; child >= 0;
         child = c->next_sibling[child]) {
        if (c->alive[child] && c->nodes[child].kind == R2_NODE_TEXT) {
            recompute_node(c, child, 1);
        }
    }
}

void wn_core_class_recompute(wn_core *c, int node)
{
    recompute_node(c, node, 0);
}

/* --------------------------------------------------------------- public */

int wn_core_set_class_id(wn_core *c, int node, uint32_t class_id, int enabled)
{
    WnNodeClass *state;
    uint32_t bit;
    if (c == NULL || !wn_core_node_is_alive(c, node)) {
        return -1;
    }
    if (class_id == 0u || c->doc == NULL || c->doc->classes == NULL ||
        class_id > (uint32_t)c->doc->class_count) {
        return -1;
    }
    state = &c->class_state[node];
    bit = class_id - 1u;
    if (enabled) {
        if (((state->mask[bit >> 5] >> (bit & 31u)) & 1u) != 0u) {
            return 0;
        }
        if (node_base(c, node) == NULL) {
            return -2;
        }
        state->mask[bit >> 5] |= (uint32_t)(1u << (bit & 31u));
    } else {
        if (((state->mask[bit >> 5] >> (bit & 31u)) & 1u) == 0u) {
            return 0;
        }
        if (node_base(c, node) == NULL) {
            return -2;
        }
        state->mask[bit >> 5] &= ~(uint32_t)(1u << (bit & 31u));
    }
    wn_core_class_recompute(c, node);
    return 0;
}

int wn_core_clear_classes(wn_core *c, int node)
{
    WnNodeClass *state;
    int word;
    int any = 0;
    if (c == NULL || !wn_core_node_is_alive(c, node)) {
        return -1;
    }
    state = &c->class_state[node];
    for (word = 0; word < WN_MAX_DOC_CLASS_WORDS; ++word) {
        any |= state->mask[word] != 0u;
    }
    if (!any) {
        return 0;
    }
    if (node_base(c, node) == NULL) {
        return -2;
    }
    memset(state->mask, 0, sizeof(state->mask));
    wn_core_class_recompute(c, node);
    return 0;
}

