/*
 * class_apply.c - declaration merge and value resolution for blob v8 classes.
 *
 * Reads the active RULES of one node, orders them by (specificity, RULES
 * order), resolves relative units against the node/root/viewport/containing
 * block, resolves currentColor, and materialises the result into the mutable
 * UiNode. !important wins per property; a later !important still wins.
 */
#include <math.h>
#include <string.h>

#include "class_internal.h"

typedef struct {
    wn_core *core;
    int node;
    UiNode *n;
    const UiNode *base;
    const WnBlobRule *rules;
    const WnBlobRuleDecl *decls;
    WnClassRuleOrder *order;
    int order_count;
    uint64_t important;
    uint32_t fields;
    float font_size;
    float parent_font;
    float root_font;
    float viewport_w;
    float viewport_h;
    float cb_w;
    float cb_h;
    unsigned int current_color;
    float border_w[4];
    int border_style[4];
    unsigned int border_color[4];
    unsigned int border_color_base; /* fallback when no side is visible */
    int border_color_set;
    float shadow_x;
    float shadow_y;
    float shadow_blur;
    float shadow_spread;
    unsigned int shadow_color;
    int kind;
} WnClassMerge;

static float bits_float(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static int decl_important(const WnBlobRuleDecl *decl)
{
    return (decl->flags & WN_BLOB_DECL_IMPORTANT) != 0u;
}

/* ------------------------------------------------------------ resolution */

static float root_font_size(const wn_core *c, int node, const UiNode *base)
{
    int i;
    float size = 0.0f;
    for (i = 0; i < c->node_count; ++i) {
        if (c->alive[i] && c->parent[i] < 0) {
            /* The root's own rem resolves against the value it is replacing,
             * never against itself. */
            size = i == node ? base->font_size : c->nodes[i].font_size;
            break;
        }
    }
    return size > 0.0f ? size : WN_CLASS_DEFAULT_FONT;
}

static float parent_font_size(const wn_core *c, int node)
{
    int parent = c->parent[node];
    float size = parent >= 0 ? c->nodes[parent].font_size : 0.0f;
    return size > 0.0f ? size : WN_CLASS_DEFAULT_FONT;
}

/* Parent content box, or the containing block for out-of-flow nodes. */
static void containing_block(const wn_core *c, int node, float *width,
                             float *height)
{
    const UiNode *n = &c->nodes[node];
    int parent = c->parent[node];
    if (n->position == R2_POSITION_FIXED) {
        *width = (float)c->width;
        *height = (float)c->height;
        return;
    }
    if (n->position == R2_POSITION_ABSOLUTE) {
        int walk = parent;
        while (walk >= 0 && c->nodes[walk].position == R2_POSITION_STATIC) {
            walk = c->parent[walk];
        }
        if (walk < 0) {
            *width = (float)c->width;
            *height = (float)c->height;
            return;
        }
        parent = walk;
    }
    if (parent < 0) {
        *width = (float)c->width;
        *height = (float)c->height;
        return;
    }
    *width = c->rects[parent].w - c->nodes[parent].padding[1] -
             c->nodes[parent].padding[3];
    *height = c->rects[parent].h - c->nodes[parent].padding[0] -
              c->nodes[parent].padding[2];
    if (!(*width > 0.0f)) {
        *width = (float)c->width;
    }
    if (!(*height > 0.0f)) {
        *height = (float)c->height;
    }
}

static float resolve_length(const WnClassMerge *m, uint16_t flags,
                            uint32_t bits, float pct_basis)
{
    float value = bits_float(bits);
    switch (flags & WN_BLOB_DECL_UNIT_MASK) {
    case WN_BLOB_DECL_UNIT_PX:
        return value;
    case WN_BLOB_DECL_UNIT_EM:
        return value * m->font_size;
    case WN_BLOB_DECL_UNIT_REM:
        return value * m->root_font;
    case WN_BLOB_DECL_UNIT_VH:
        return value * m->viewport_h * 0.01f;
    case WN_BLOB_DECL_UNIT_VW:
        return value * m->viewport_w * 0.01f;
    case WN_BLOB_DECL_UNIT_PCT:
        return value * pct_basis * 0.01f;
    case WN_BLOB_DECL_UNIT_NUMBER:
        return value;
    default:
        return 0.0f;
    }
}

static float resolve_font_size(const WnClassMerge *m, const WnBlobRuleDecl *d)
{
    float value = bits_float(d->value_a);
    switch (d->flags & WN_BLOB_DECL_UNIT_MASK) {
    case WN_BLOB_DECL_UNIT_EM:
        return value * m->parent_font;
    case WN_BLOB_DECL_UNIT_REM:
        return value * m->root_font;
    case WN_BLOB_DECL_UNIT_VH:
        return value * m->viewport_h * 0.01f;
    case WN_BLOB_DECL_UNIT_VW:
        return value * m->viewport_w * 0.01f;
    case WN_BLOB_DECL_UNIT_PCT:
        return value * m->parent_font * 0.01f;
    default:
        return value;
    }
}

/* --------------------------------------------------------------- cascade */

static const WnBlobRuleDecl *winning_decl(const WnClassMerge *m,
                                          uint16_t property)
{
    const WnBlobRuleDecl *winner = NULL;
    int important_seen = 0;
    int i;
    for (i = 0; i < m->order_count; ++i) {
        const WnBlobRule *rule = &m->rules[m->order[i].index];
        uint32_t d;
        for (d = 0; d < rule->decl_count; ++d) {
            const WnBlobRuleDecl *decl = &m->decls[rule->decl_offset + d];
            int important;
            if (decl->property != property) {
                continue;
            }
            important = decl_important(decl);
            if (important_seen && !important) {
                continue;
            }
            winner = decl;
            if (important) {
                important_seen = 1;
            }
        }
    }
    return winner;
}

static unsigned int effective_text_color(WnClassMerge *m)
{
    const WnNodeStyle *style =
        wn_core_style_nearest(m->core, m->node, WN_STYLE_TEXT_COLOR);
    const WnBlobRuleDecl *decl;
    if (style != NULL) {
        return style->text_color;
    }
    decl = winning_decl(m, WN_BLOB_PROP_COLOR);
    if (decl != NULL) {
        return decl->value_a;
    }
    if ((m->fields & WN_CLASS_FIELD_TEXT_COLOR) != 0u) {
        return m->n->text_color; /* inherited from the owner's class */
    }
    return wn_core_node_text_color(m->core, m->node);
}

static float effective_font_size(WnClassMerge *m)
{
    const WnNodeStyle *style =
        wn_core_style_nearest(m->core, m->node, WN_STYLE_FONT_SIZE);
    const WnBlobRuleDecl *decl;
    if (style != NULL) {
        return style->font_size;
    }
    decl = winning_decl(m, WN_BLOB_PROP_FONT_SIZE);
    if (decl != NULL) {
        return resolve_font_size(m, decl);
    }
    if ((m->fields & WN_CLASS_FIELD_FONT_SIZE) != 0u) {
        return m->n->font_size; /* inherited from the owner's class */
    }
    return m->base->font_size;
}

static void init_borders(WnClassMerge *m)
{
    int side;
    for (side = 0; side < 4; ++side) {
        m->border_w[side] = m->base->border_width;
        m->border_style[side] = m->base->border_width > 0.0f ? 1 : 0;
        m->border_color[side] = m->base->border_color;
    }
}

static void apply_decl(WnClassMerge *m, const WnBlobRuleDecl *d)
{
    uint16_t property = d->property;
    uint16_t flags = d->flags;
    uint16_t unit = (uint16_t)(flags & WN_BLOB_DECL_UNIT_MASK);
    int important = decl_important(d);
    uint64_t bit = WN_CLASS_PROP_BIT(property);
    UiNode *n = m->n;
    int side;

    if ((m->important & bit) != 0u && !important) {
        return;
    }
    if (property >= WN_BLOB_PROP_BORDER_TOP_COLOR &&
        property <= WN_BLOB_PROP_BORDER_LEFT_COLOR) {
        side = (int)(property - WN_BLOB_PROP_BORDER_TOP_COLOR);
        m->border_color[side] = (flags & WN_BLOB_DECL_CURRENT_COLOR) != 0u
                                    ? m->current_color
                                    : d->value_a;
        m->border_color_set = 1;
    } else if (property >= WN_BLOB_PROP_BORDER_TOP_WIDTH &&
               property <= WN_BLOB_PROP_BORDER_LEFT_WIDTH) {
        side = (int)(property - WN_BLOB_PROP_BORDER_TOP_WIDTH);
        m->border_w[side] = resolve_length(m, flags, d->value_a, m->cb_w);
    } else if (property >= WN_BLOB_PROP_BORDER_TOP_STYLE &&
               property <= WN_BLOB_PROP_BORDER_LEFT_STYLE) {
        side = (int)(property - WN_BLOB_PROP_BORDER_TOP_STYLE);
        m->border_style[side] = d->value_a != 0u ? 1 : 0;
        /* CSS gives a solid border style the initial medium width. */
        if (m->border_style[side] && !(m->border_w[side] > 0.0f)) {
            m->border_w[side] = 3.0f;
        }
    } else {
        switch (property) {
        case WN_BLOB_PROP_BACKGROUND:
            n->background = d->value_a;
            m->fields |= WN_CLASS_FIELD_BACKGROUND;
            break;
        case WN_BLOB_PROP_COLOR:
            n->text_color = d->value_a;
            m->fields |= WN_CLASS_FIELD_TEXT_COLOR;
            break;
        case WN_BLOB_PROP_BORDER_RADIUS:
            n->border_radius = resolve_length(
                m, flags, d->value_a, m->cb_w < m->cb_h ? m->cb_w : m->cb_h);
            break;
        case WN_BLOB_PROP_MARGIN_TOP:
        case WN_BLOB_PROP_MARGIN_RIGHT:
        case WN_BLOB_PROP_MARGIN_BOTTOM:
        case WN_BLOB_PROP_MARGIN_LEFT: {
            int index = (int)(property - WN_BLOB_PROP_MARGIN_TOP);
            unsigned int bit_auto = 1u << index;
            if ((flags & WN_BLOB_DECL_AUTO) != 0u) {
                n->margin[index] = 0.0f;
                n->margin_auto |= bit_auto;
            } else {
                n->margin[index] = resolve_length(m, flags, d->value_a, m->cb_w);
                n->margin_auto &= ~bit_auto;
            }
            break;
        }
        case WN_BLOB_PROP_PADDING_TOP:
        case WN_BLOB_PROP_PADDING_RIGHT:
        case WN_BLOB_PROP_PADDING_BOTTOM:
        case WN_BLOB_PROP_PADDING_LEFT:
            n->padding[(int)(property - WN_BLOB_PROP_PADDING_TOP)] =
                resolve_length(m, flags, d->value_a, m->cb_w);
            break;
        case WN_BLOB_PROP_WIDTH:
            if ((flags & WN_BLOB_DECL_AUTO) != 0u) {
                n->width = -1.0f;
                n->width_pct = 0.0f;
            } else if (unit == WN_BLOB_DECL_UNIT_PCT) {
                n->width = -1.0f;
                n->width_pct = bits_float(d->value_a);
            } else {
                n->width = resolve_length(m, flags, d->value_a, m->cb_w);
                n->width_pct = 0.0f;
            }
            break;
        case WN_BLOB_PROP_HEIGHT:
            if ((flags & WN_BLOB_DECL_AUTO) != 0u) {
                n->height = -1.0f;
                n->height_pct = 0.0f;
            } else if (unit == WN_BLOB_DECL_UNIT_PCT) {
                n->height = -1.0f;
                n->height_pct = bits_float(d->value_a);
            } else {
                n->height = resolve_length(m, flags, d->value_a, m->cb_h);
                n->height_pct = 0.0f;
            }
            break;
        case WN_BLOB_PROP_GAP:
            n->gap = resolve_length(m, flags, d->value_a, m->cb_w);
            break;
        case WN_BLOB_PROP_ROW_GAP:
            n->row_gap = resolve_length(m, flags, d->value_a, m->cb_h);
            break;
        case WN_BLOB_PROP_COLUMN_GAP:
            n->column_gap = resolve_length(m, flags, d->value_a, m->cb_w);
            break;
        case WN_BLOB_PROP_DISPLAY:
            if (d->value_a <= 2u) {
                m->kind = d->value_a == 2u ? R2_NODE_GRID
                        : d->value_a == 1u ? R2_NODE_FLEX : R2_NODE_BLOCK;
            }
            break;
        case WN_BLOB_PROP_FLEX_DIRECTION:
            n->direction = (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_JUSTIFY_CONTENT:
            n->justify = (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_ALIGN_ITEMS:
            n->align = (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_FLEX_WRAP:
            n->wrap = (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_OVERFLOW:
            n->overflow = d->value_a >= 3u ? R2_OVERFLOW_SCROLL
                                           : (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_TEXT_OVERFLOW:
            if (d->value_a != 0u) {
                n->text_flags |= WN_TEXT_FLAG_ELLIPSIS;
            } else {
                n->text_flags &= ~(unsigned int)WN_TEXT_FLAG_ELLIPSIS;
            }
            m->fields |= WN_CLASS_FIELD_TEXT_OVERFLOW;
            break;
        case WN_BLOB_PROP_OBJECT_FIT:
            n->object_fit = (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_TEXT_ALIGN:
            n->text_align = (int)(int32_t)d->value_a;
            m->fields |= WN_CLASS_FIELD_TEXT_ALIGN;
            break;
        case WN_BLOB_PROP_LINE_HEIGHT:
            if ((flags & WN_BLOB_DECL_NORMAL) != 0u) {
                n->line_height = 0.0f;
            } else if (unit == WN_BLOB_DECL_UNIT_NUMBER) {
                n->line_height = bits_float(d->value_a) * m->font_size;
            } else if (unit == WN_BLOB_DECL_UNIT_PCT) {
                n->line_height = bits_float(d->value_a) * 0.01f * m->font_size;
            } else {
                n->line_height =
                    resolve_length(m, flags, d->value_a, m->font_size);
            }
            m->fields |= WN_CLASS_FIELD_LINE_HEIGHT;
            break;
        case WN_BLOB_PROP_BOX_SIZING:
            n->box_sizing = (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_OPACITY:
            n->opacity = bits_float(d->value_a);
            break;
        case WN_BLOB_PROP_FLEX_GROW:
            n->flex_grow = bits_float(d->value_a);
            break;
        case WN_BLOB_PROP_FLEX_SHRINK:
            n->flex_shrink = bits_float(d->value_a);
            break;
        case WN_BLOB_PROP_FLEX_BASIS: {
            float basis;
            int parent = m->core->parent[m->node];
            if ((flags & WN_BLOB_DECL_AUTO) != 0u) {
                n->flex_basis = -1.0f;
                break;
            }
            basis = parent >= 0 && m->core->nodes[parent].direction == 1
                        ? m->cb_h
                        : m->cb_w;
            n->flex_basis = resolve_length(m, flags, d->value_a, basis);
            break;
        }
        case WN_BLOB_PROP_FONT_SIZE:
            n->font_size = m->font_size;
            m->fields |= WN_CLASS_FIELD_FONT_SIZE;
            break;
        case WN_BLOB_PROP_FONT_WEIGHT:
            n->font_weight = (int)(int32_t)d->value_a;
            m->fields |= WN_CLASS_FIELD_FONT_WEIGHT;
            break;
        case WN_BLOB_PROP_FONT_FAMILY: {
            /* Blob v10: a token override keeps an owned string in the core;
             * every other declaration keeps using the blob pool. */
            uint32_t decl_index = (uint32_t)(d - m->decls);
            const char *family = m->core->decl_text != NULL
                                     ? m->core->decl_text[decl_index]
                                     : NULL;
            n->font_family = family != NULL
                                 ? family
                                 : m->core->doc->strings + d->value_a;
            m->fields |= WN_CLASS_FIELD_FONT_FAMILY;
            break;
        }
        case WN_BLOB_PROP_Z_INDEX:
            n->z_index = (flags & WN_BLOB_DECL_AUTO) != 0u
                             ? R2_Z_INDEX_AUTO
                             : (int)(int32_t)d->value_a;
            break;
        case WN_BLOB_PROP_TOP:
        case WN_BLOB_PROP_RIGHT:
        case WN_BLOB_PROP_BOTTOM:
        case WN_BLOB_PROP_LEFT: {
            int index = (int)(property - WN_BLOB_PROP_TOP);
            unsigned int set = 1u << index;
            unsigned int pct = 1u << (4 + index);
            if ((flags & WN_BLOB_DECL_AUTO) != 0u) {
                n->inset[index] = 0.0f;
                n->inset_mask &= ~(set | pct);
            } else if (unit == WN_BLOB_DECL_UNIT_PCT) {
                n->inset[index] = bits_float(d->value_a);
                n->inset_mask = (n->inset_mask & ~pct) | set | pct;
            } else {
                n->inset[index] =
                    resolve_length(m, flags, d->value_a,
                                   index == 0 || index == 2 ? m->cb_h : m->cb_w);
                n->inset_mask = (n->inset_mask & ~pct) | set;
            }
            break;
        }
        case WN_BLOB_PROP_GRID_COLUMNS:
            n->grid_mode = R2_GRID_AUTO_FILL;
            n->grid_column_px = bits_float(d->value_b);
            break;
        case WN_BLOB_PROP_GRID_AUTO_ROWS:
            n->grid_auto_rows = (flags & WN_BLOB_DECL_AUTO) != 0u
                                    ? -1.0f
                                    : resolve_length(m, flags, d->value_a, m->cb_h);
            break;
        case WN_BLOB_PROP_SHADOW_OFFSET:
            m->shadow_x = bits_float(d->value_a);
            m->shadow_y = bits_float(d->value_b);
            break;
        case WN_BLOB_PROP_SHADOW_SHAPE:
            m->shadow_blur = bits_float(d->value_a);
            m->shadow_spread = bits_float(d->value_b);
            break;
        case WN_BLOB_PROP_SHADOW_COLOR:
            m->shadow_color = (flags & WN_BLOB_DECL_CURRENT_COLOR) != 0u
                                  ? m->current_color
                                  : d->value_a;
            break;
        default:
            break;
        }
    }
    if (important) {
        m->important |= bit;
    }
}

/* ------------------------------------------------------------ recompute */


void wn_class_fill_layout_key(const wn_core *c, int node, WnClassLayoutKey *key)
{
    const UiNode *n = &c->nodes[node];
    memset(key, 0, sizeof(*key));
    key->kind = n->kind;
    key->direction = n->direction;
    key->justify = n->justify;
    key->align = n->align;
    key->wrap = n->wrap;
    key->overflow = n->overflow;
    key->box_sizing = n->box_sizing;
    key->font_weight = n->font_weight;
    key->z_index = n->z_index;
    key->grid_mode = n->grid_mode;
    key->inset_mask = n->inset_mask;
    /* Blob v10 stores this field as int32_t; the value is a 4-bit mask. */
    key->margin_auto = (unsigned)n->margin_auto;
    key->width = n->width;
    key->height = n->height;
    key->width_pct = n->width_pct;
    key->height_pct = n->height_pct;
    memcpy(key->margin, n->margin, sizeof(key->margin));
    memcpy(key->padding, n->padding, sizeof(key->padding));
    memcpy(key->inset, n->inset, sizeof(key->inset));
    key->gap = n->gap;
    key->row_gap = n->row_gap;
    key->column_gap = n->column_gap;
    key->grid_column_px = n->grid_column_px;
    key->grid_auto_rows = n->grid_auto_rows;
    key->font_size = n->font_size;
    key->line_height = n->line_height;
    key->flex_grow = n->flex_grow;
    key->flex_shrink = n->flex_shrink;
    key->flex_basis = n->flex_basis;
    key->opacity = n->opacity;
    key->border_width = n->border_width;
    key->font_family = n->font_family;
}


static int build_order(wn_core *c, const uint32_t *mask)
{
    int count = 0;
    int i;
    for (i = 0; i < c->doc->class_rule_count; ++i) {
        uint32_t id = c->doc->class_rules[i].class_id;
        uint32_t bit = id - 1u;
        if (((mask[bit >> 5] >> (bit & 31u)) & 1u) == 0u) {
            continue;
        }
        if (count >= c->class_order_capacity) {
            break;
        }
        c->class_order[count].specificity = c->doc->class_rules[i].specificity;
        c->class_order[count].index = (uint32_t)i;
        ++count;
    }
    /* Insertion sort by (specificity, RULES index); the active set is small. */
    for (i = 1; i < count; ++i) {
        WnClassRuleOrder item = c->class_order[i];
        int j = i - 1;
        while (j >= 0 &&
               (c->class_order[j].specificity > item.specificity ||
                (c->class_order[j].specificity == item.specificity &&
                 c->class_order[j].index > item.index))) {
            c->class_order[j + 1] = c->class_order[j];
            --j;
        }
        c->class_order[j + 1] = item;
    }
    return count;
}

/* Writes the staged border/shadow/display state into the node. Shared by the
 * class merge and the token overlay so both classify identically. */
static void merge_finalize(WnClassMerge *m)
{
    UiNode *n = m->n;
    float width = 0.0f;
    unsigned int color = m->border_color_base;
    int found = 0;
    int side;
    for (side = 0; side < 4; ++side) {
        if (m->border_style[side] && m->border_w[side] > width) {
            width = m->border_w[side];
        }
    }
    for (side = 0; side < 4; ++side) {
        if (m->border_style[side] && m->border_w[side] > 0.0f) {
            color = m->border_color[side];
            found = 1;
            break;
        }
    }
    n->border_width = width;
    n->border_color = found ? color : m->border_color_base;
    if (m->border_color_set) {
        m->fields |= WN_CLASS_FIELD_BORDER_COLOR;
    }
    n->shadow_x = m->shadow_x;
    n->shadow_y = m->shadow_y;
    n->shadow_blur = m->shadow_blur;
    n->shadow_spread = m->shadow_spread;
    n->shadow_color = m->shadow_color;
    /* A class never turns a replaced/text leaf into a layout container. */
    if (m->base->kind == R2_NODE_BLOCK || m->base->kind == R2_NODE_FLEX ||
        m->base->kind == R2_NODE_GRID) {
        n->kind = m->kind;
    }
}

void wn_class_merge_style(wn_core *c, int node, const UiNode *base)
{
    WnClassMerge m;
    int i;
    memset(&m, 0, sizeof(m));
    m.core = c;
    m.node = node;
    m.n = &c->nodes[node];
    m.base = base;
    m.rules = c->doc->class_rules;
    m.decls = c->doc->class_decls;
    m.order = c->class_order;
    m.order_count = build_order(c, c->class_state[node].mask);
    m.fields = c->class_state[node].fields;
    m.viewport_w = (float)c->width;
    m.viewport_h = (float)c->height;
    m.root_font = root_font_size(c, node, base);
    m.parent_font = parent_font_size(c, node);
    containing_block(c, node, &m.cb_w, &m.cb_h);
    m.font_size = effective_font_size(&m);
    m.current_color = effective_text_color(&m);
    init_borders(&m);
    m.border_color_base = base->border_color;
    m.kind = base->kind;
    m.shadow_x = base->shadow_x;
    m.shadow_y = base->shadow_y;
    m.shadow_blur = base->shadow_blur;
    m.shadow_spread = base->shadow_spread;
    m.shadow_color = base->shadow_color;
    for (i = 0; i < m.order_count; ++i) {
        const WnBlobRule *rule = &m.rules[m.order[i].index];
        uint32_t d;
        for (d = 0; d < rule->decl_count; ++d) {
            apply_decl(&m, &m.decls[rule->decl_offset + d]);
        }
    }
    merge_finalize(&m);
    c->class_state[node].fields = m.fields;
}

/* ---------------------------------------------------------- token overlay */

/* Re-applies only the declarations that reference an overridden token, for the
 * classes present on this node (compiled mask plus runtime mask). The rest of
 * the style stays exactly as the class merge left it, so an unaffected
 * property never changes. Called from the node recompute after the class merge
 * and before the inline geometry overrides. */
void wn_class_apply_token_decls(wn_core *c, int node, const UiNode *base)
{
    WnClassMerge m;
    uint32_t mask[WN_MAX_DOC_CLASS_WORDS];
    UiNode *n;
    int word;
    int i;

    if (c->token_override_count == 0 || c->doc->class_rule_count <= 0) {
        return;
    }
    if (c->token_decl_offsets == NULL || c->token_decl_ids == NULL ||
        c->token_value == NULL || c->decl_effective == NULL ||
        c->class_order == NULL) {
        return;
    }
    n = &c->nodes[node];
    for (word = 0; word < WN_MAX_DOC_CLASS_WORDS; ++word) {
        mask[word] = n->class_mask[word] | c->class_state[node].mask[word];
    }
    memset(&m, 0, sizeof(m));
    m.core = c;
    m.node = node;
    m.n = n;
    m.base = base;
    m.rules = c->doc->class_rules;
    m.decls = c->decl_effective;
    m.order = c->class_order;
    m.order_count = build_order(c, mask);
    m.fields = c->class_state[node].fields;
    m.viewport_w = (float)c->width;
    m.viewport_h = (float)c->height;
    m.root_font = root_font_size(c, node, base);
    m.parent_font = parent_font_size(c, node);
    containing_block(c, node, &m.cb_w, &m.cb_h);
    m.font_size = n->font_size > 0.0f ? n->font_size : WN_CLASS_DEFAULT_FONT;
    m.current_color = wn_core_node_text_color(c, node);
    for (i = 0; i < 4; ++i) {
        m.border_w[i] = n->border_width;
        m.border_style[i] = n->border_width > 0.0f ? 1 : 0;
        m.border_color[i] = n->border_color;
    }
    m.border_color_base = n->border_color;
    m.kind = n->kind;
    m.shadow_x = n->shadow_x;
    m.shadow_y = n->shadow_y;
    m.shadow_blur = n->shadow_blur;
    m.shadow_spread = n->shadow_spread;
    m.shadow_color = n->shadow_color;
    for (i = 0; i < m.order_count; ++i) {
        const WnBlobRule *rule = &m.rules[m.order[i].index];
        uint32_t d;
        for (d = 0; d < (uint32_t)rule->decl_count; ++d) {
            const WnBlobRuleDecl *decl =
                &m.decls[rule->decl_offset + d];
            if (decl->token_id == 0u ||
                c->token_value[decl->token_id - 1u] == NULL) {
                continue;
            }
            if (decl->property == WN_BLOB_PROP_FONT_SIZE) {
                /* Resolve the size before the properties that measure in em. */
                float size = resolve_font_size(&m, decl);
                n->font_size = size;
                m.font_size = size;
                m.fields |= WN_CLASS_FIELD_FONT_SIZE;
                continue;
            }
            apply_decl(&m, decl);
            if (decl->property == WN_BLOB_PROP_COLOR) {
                m.current_color = n->text_color;
            }
        }
    }
    merge_finalize(&m);
    c->class_state[node].fields = m.fields;
}

