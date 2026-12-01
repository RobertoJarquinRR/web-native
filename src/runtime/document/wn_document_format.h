/*
 * wn_document_format.h - POD tables the runtime uses for every document.
 *
 * The blob loader builds these from a .wnui file; the builtin document is an
 * embedded .wnui blob parsed by the same loader. Historical type names are
 * kept so the rest of the core does not change.
 */
#ifndef WN_DOCUMENT_FORMAT_H
#define WN_DOCUMENT_FORMAT_H

#include <stdint.h>

/* Blob v5: CSS `z-index`. INT32_MIN means `auto`. Any other int32 is an
 * explicit stacking level (negative, zero or positive). */
#define R2_Z_INDEX_AUTO INT32_MIN

/* Blob v8: compiled class mask capacity. One bit per class id (id - 1); the
 * document's CLASSES count is the number of valid bits. 448 classes = 14
 * 32-bit words. A blob with more classes is rejected at load (and the writer
 * refuses to emit it). The compiled mask is part of the base style; the
 * runtime toggles live in a separate per-slot overlay (core/model/class.c). */
#define WN_MAX_DOC_CLASS_WORDS 14
#define WN_MAX_DOC_CLASSES (WN_MAX_DOC_CLASS_WORDS * 32)

/* The runtime always carries the E1/CSS style extras. Blob v3 writes every
 * field for every node, so a page that does not use them gets the same
 * defaults the old header-less builds used (text_align 0, line_height 0,
 * margin_auto 0, box_sizing 0, flex_grow 0, flex_shrink 1, flex_basis -1,
 * opacity 1). */
#define UI_STYLE_EXTRAS 1

typedef enum {
    R2_NODE_BLOCK,
    R2_NODE_FLEX,
    R2_NODE_TEXT,
    R2_NODE_GRID,
    R2_NODE_IMAGE,
    R2_NODE_INPUT,
    /* Blob v7: `<video>/<audio>` replaced element (see docs/media-v1.md).
     * Must stay 6: the blob node kind, the Rust writer and the loader share
     * this number. */
    R2_NODE_VIDEO
} NodeKind;

typedef enum {
    JUSTIFY_START,
    JUSTIFY_CENTER,
    JUSTIFY_END,
    JUSTIFY_SPACE_BETWEEN
} Justify;

typedef enum {
    ALIGN_START,
    ALIGN_CENTER,
    ALIGN_END,
    ALIGN_STRETCH
} Align;

typedef enum { ACTION_NONE = 0, ACTION_SELECT = 1 } Action;
typedef enum { R2_GRID_NONE = 0, R2_GRID_AUTO_FILL = 1 } GridMode;
typedef enum {
    R2_OVERFLOW_VISIBLE = 0,
    R2_OVERFLOW_HIDDEN = 1,
    R2_OVERFLOW_SCROLL = 2
} OverflowMode;
typedef enum {
    R2_OBJECT_FIT_FILL = 0,
    R2_OBJECT_FIT_COVER = 1,
    R2_OBJECT_FIT_CONTAIN = 2
} ObjectFit;
typedef enum {
    R2_POSITION_STATIC = 0,
    R2_POSITION_RELATIVE = 1,
    R2_POSITION_ABSOLUTE = 2,
    R2_POSITION_FIXED = 3,
    R2_POSITION_STICKY = 4
} PositionMode;

/* Blob v6: per-state color overrides, keyed by the node. The order matches the
 * blob state codes. The runtime chooses fields by the state priority documented
 * in docs/wnui-format.md: disabled > press > hover > focus-visible > focus >
 * focus-within > base. */
enum {
    R2_STATE_STYLE_HOVER = 0,
    R2_STATE_STYLE_PRESS = 1,
    R2_STATE_STYLE_FOCUS = 2,
    R2_STATE_STYLE_DISABLED = 3,
    /* Additive v6 entries (state_count max is 6; the 16-byte record did not
     * change). */
    R2_STATE_STYLE_FOCUS_VISIBLE = 4,
    R2_STATE_STYLE_FOCUS_WITHIN = 5,
    R2_STATE_STYLE_COUNT = 6
};

/* Presence bits of one UiStateStyle. A zero bit means "keep the base value". */
enum {
    R2_STATE_FIELD_BACKGROUND = 1u << 0,
    R2_STATE_FIELD_TEXT = 1u << 1,
    R2_STATE_FIELD_BORDER = 1u << 2,
    /* Additive v6: the weight lives in the record's reserved u16. */
    R2_STATE_FIELD_FONT_WEIGHT = 1u << 3
};

typedef struct {
    unsigned char state;       /* R2_STATE_STYLE_* */
    unsigned char present;     /* R2_STATE_FIELD_* bits */
    unsigned short reserved;   /* v6 additive: state font-weight (100..900) */
    unsigned int background;   /* 0xAARRGGBB */
    unsigned int text;
    unsigned int border_color; /* uniform recolor of the visible border */
} UiStateStyle;

/* Blob v9: one min/max box constraint, mirroring WnBlobBoxLength. */
typedef struct {
    float value;                /* resolved px fallback or calc() px term */
    float pct;                  /* percentage number, 0 none */
    float rel_value;            /* numeric value in rel_unit */
    unsigned char rel_unit;     /* 0 none, 1 em, 2 rem, 3 vh, 4 vw */
    unsigned char declared;     /* 1 when the property was declared */
    unsigned char calc;         /* blob v10: the lanes are a sum */
    unsigned char reserved;     /* 0 */
} UiBoxLength;

/* Blob v10: background fill descriptor, mirroring WnBlobFill. `kind` 0 is a
 * solid background (the historical `background` ARGB field) and leaves every
 * other member zero. A gradient carries `stop_count` records that start at
 * `stop_offset` in the document's borrowed STOPS table. */
typedef struct {
    unsigned char kind;        /* WN_BLOB_FILL_* */
    unsigned char stop_count;  /* 0 solid, 2..8 gradient */
    unsigned char flags;       /* WN_BLOB_FILL_REPEATING/_CIRCLE */
    unsigned char reserved;    /* 0 */
    float p0, p1, p2, p3;      /* kind-specific, see wn_blob.h */
    unsigned int stop_offset;  /* index into wn_document.stops */
} UiFill;

typedef struct {
    int parent;                 /* -1 root */
    int kind;
    int direction;              /* 0 row, 1 column */
    int justify, align, wrap;
    float width, height;        /* px, -1 auto */
    float width_pct, height_pct;/* 0 none, resolved at runtime */
    float margin[4], padding[4];/* top,right,bottom,left */
    unsigned int background;    /* 0xAARRGGBB, 0 none */
    const char *text;           /* NODE_TEXT only */
    unsigned int hover_bg, press_bg, selected_bg;
    int action;
    /* R2 extensions (documented in README) */
    float gap;                  /* main-axis gap, px */
    float font_size;            /* text nodes, build-time metric */
    unsigned int text_color;    /* text nodes, 0xAARRGGBB */
    /* ui-tree/2: grid, scroll and images */
    int grid_mode;              /* R2_GRID_* */
    float grid_column_px;       /* repeat(auto-fill, <px>) */
    float grid_auto_rows;       /* px, -1 auto */
    float row_gap, column_gap;  /* resolved gaps, px */
    int overflow;               /* R2_OVERFLOW_* */
    float image_width, image_height; /* intrinsic px, 0 unknown */
    const char *image_src;      /* local path, NODE_IMAGE only */
    const char *image_alt;
    int object_fit;             /* R2_OBJECT_FIT_* */
    /* CSS core v1: rounded background, uniform border, first shadow. */
    float border_width;         /* px, 0 none */
    unsigned int border_color;  /* 0xAARRGGBB, 0 none */
    float border_radius;        /* uniform px, 0 square */
    float shadow_x, shadow_y;   /* first non-inset shadow offset, px */
    float shadow_blur, shadow_spread;
    unsigned int shadow_color;  /* 0xAARRGGBB, 0 none */
    /* E1: text alignment, line box, auto margins and box model. */
    int text_align;             /* 0 left, 1 center, 2 right */
    float line_height;          /* px, 0 = font metrics */
    int margin_auto;            /* bit0 top, 1 right, 2 bottom, 3 left */
    int box_sizing;             /* 0 content-box (CSS default), 1 border-box */
    float flex_grow;            /* >= 0 */
    float flex_shrink;          /* >= 0, default 1 */
    float flex_basis;           /* px, -1 = auto */
    const char *font_family;    /* text nodes, CSS family */
    int font_weight;            /* text nodes, 100..900 */
    /* Blob v3: CSS group opacity in [0, 1], 1 = opaque. A node below 1 is a
     * group: the runtime renders its subtree into an offscreen layer and
     * composites it once. Not inherited. */
    float opacity;
    /* Blob v4: positioning. `position` is R2_POSITION_*; `inset` is
     * top,right,bottom,left; `inset_mask` bit 0..3 marks a declared side and
     * bit 4..7 marks a percentage value. `relative` offsets after normal flow;
     * `absolute` leaves the flow and resolves against the nearest positioned
     * ancestor (or the root); `fixed` leaves the flow, always resolves against
     * the viewport and ignores ancestor scroll; `sticky` stays in flow and
     * shifts inside the nearest scroll container. */
    int position;
    float inset[4];
    unsigned int inset_mask;
    /* Blob v5: CSS `z-index`; R2_Z_INDEX_AUTO means `auto`. A positioned node
     * with an explicit value is a stacking context (paint order only, no
     * offscreen texture). A static flex/grid item with an explicit value is
     * one too; z-index on any other static node is ignored. */
    int z_index;
    /* Blob v6: optional state style table for this node (borrowed from the
     * document; `state_style_count` is 0 when the node has none). A clone
     * copies the pointer, which stays valid while the document is alive. */
    const UiStateStyle *state_styles;
    unsigned char state_style_count;
    /* Blob v6: runtime state bits the node starts with (HTML `disabled`). */
    unsigned char initial_state;
    /* Blob v6 optional `text_extras` flags (bit 0 = ellipsis). */
    unsigned int text_flags;
    /* Blob v7 optional media intent for kind==R2_NODE_VIDEO. The strings are
     * borrowed from the document (mapping or caller buffer) and stay valid
     * while the document is alive. Non-video nodes leave all four at zero. */
    const char *media_src;
    const char *media_poster;
    unsigned char media_flags;   /* WN_MEDIA_FLAG_* */
    unsigned char media_preload; /* WN_MEDIA_PRELOAD_* */
    /* Blob v8: the classes compiled on this node as a bitset. Bit `c - 1` is
     * class id `c`; only the first `wn_document_class_count(doc)` bits can be
     * set. Nothing applies it to rendering yet (step 2). */
    uint32_t class_mask[WN_MAX_DOC_CLASS_WORDS];
    /* Blob v9: CSS min/max box constraints. Percentages resolve against the
     * containing block content box; em/rem/vh/vw against the node/root font
     * size and the viewport; value is the compile-time px fallback. An
     * undeclared box means "no bound" (CSS auto/none). */
    UiBoxLength min_width;
    UiBoxLength max_width;
    UiBoxLength min_height;
    UiBoxLength max_height;
    /* Blob v10: background fill and `aspect-ratio` (width / height). The
     * gradient stops live in the document (borrowed), indexed by
     * `fill.stop_offset`. Neither field is painted or laid out yet: the
     * behaviour waves consume them. */
    UiFill fill;
    float aspect_ratio;
    unsigned char aspect_declared;
    /* Blob v10 calc(): WN_CALC_* bits; width/height store a px term plus a
     * percentage that layout adds (value may be negative in that sum). */
    unsigned char calc_flags;
} UiNode;

#define WN_CALC_WIDTH  0x01u
#define WN_CALC_HEIGHT 0x02u

typedef struct {
    int32_t node;               /* UiNode id (NODE_INPUT) */
    const char *value;          /* initial value */
    const char *placeholder;    /* empty = none */
    int32_t max_length;         /* 0 = no limit (cap 255) */
    int32_t password;           /* reserved */
} UiInput;

#endif
