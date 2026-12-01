/*
 * class_internal.h - private surface shared by the class cascade units.
 *
 * class.c owns the per-slot overlay, the compiled/clone base and the public
 * entry points. class_apply.c owns the declaration merge and value resolution.
 */
#ifndef WN_CLASS_INTERNAL_H
#define WN_CLASS_INTERNAL_H

#include "core/wn_core_internal.h"

#define WN_CLASS_DEFAULT_FONT 16.0f
#define WN_CLASS_PROP_BIT(p) (1ull << ((p) - 1u))
#define WN_CLASS_INSET_X_BITS ((1u << 1) | (1u << 3) | (1u << 5) | (1u << 7))
#define WN_CLASS_INSET_Y_BITS ((1u << 0) | (1u << 2) | (1u << 4) | (1u << 6))

/* Layout-relevant projection of UiNode: a toggle relayouts only when one of
 * these values changes. Colours, radius, shadow, object-fit, text-align and
 * the ellipsis flag stay on the paint-only path. */
typedef struct {
    int kind;
    int direction;
    int justify;
    int align;
    int wrap;
    int overflow;
    int box_sizing;
    int font_weight;
    int z_index;
    int grid_mode;
    unsigned int inset_mask;
    unsigned int margin_auto;
    float width;
    float height;
    float width_pct;
    float height_pct;
    float margin[4];
    float padding[4];
    float inset[4];
    float gap;
    float row_gap;
    float column_gap;
    float grid_column_px;
    float grid_auto_rows;
    float font_size;
    float line_height;
    float flex_grow;
    float flex_shrink;
    float flex_basis;
    float opacity;
    float border_width;
    const char *font_family;
} WnClassLayoutKey;

void wn_class_fill_layout_key(const wn_core *c, int node, WnClassLayoutKey *key);
/* Applies the active class rules of one node over its already reset base and
 * inherited fields, then records the overlay's property presence bits. */
void wn_class_merge_style(wn_core *c, int node, const UiNode *base);
/* Blob v10 tokens: re-applies the token-referencing declarations of the
 * classes present on the node (compiled mask plus runtime mask) over the
 * style the class merge just produced. A no-op while no token is overridden.
 * Inline geometry is applied afterwards, so the host keeps priority. */
void wn_class_apply_token_decls(wn_core *c, int node, const UiNode *base);


#endif /* WN_CLASS_INTERNAL_H */
