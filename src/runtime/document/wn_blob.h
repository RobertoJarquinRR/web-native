#ifndef WN_BLOB_H
#define WN_BLOB_H

#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define WN_BLOB_MAGIC 0x49554E57u /* "WNUI" */
/* Blob v11: identity inside the blob. The public version stays the contract
 * number; the header adds a 16-byte canonical `schema_id` (hash of the format
 * description, not of the file) and a 4-byte compiler `build_id`. The record
 * layout is still v10: fill descriptor, STOPS, aspect-ratio and token
 * references. One reader: a v10 document fails with
 * WN_BLOB_ERROR_VERSION_V10, a v9 with WN_BLOB_ERROR_VERSION_V9, a v8 with
 * WN_BLOB_ERROR_VERSION_V8 and a v7 with WN_BLOB_ERROR_VERSION_V7. A matching
 * version with a different schema fails with WN_BLOB_ERROR_SCHEMA. */
#define WN_BLOB_VERSION 11u
#define WN_BLOB_VERSION_V10 10u
#define WN_BLOB_VERSION_V9 9u
#define WN_BLOB_VERSION_V8 8u
#define WN_BLOB_VERSION_V7 7u
#define WN_BLOB_HEADER_SIZE 52u
#define WN_BLOB_SCHEMA_ID_SIZE 16u

/* Blob v8: fixed class capacity of a document. The per-node mask carries one
 * bit per class id (id - 1); a document with more classes than this is
 * rejected by both the writer and the loader instead of truncating. 448 bits
 * keep the on-disk mask a multiple of 32-bit words (14) with no padding. */
#define WN_BLOB_MAX_CLASSES 448u
#define WN_BLOB_CLASS_MASK_WORDS 14u

/* Blob v7: `<video>` is a first-class node kind. A video node carries box and
 * style like any other node; the media-specific intent travels in the optional
 * section 7. Reusing kind 5 (image) with a video path is explicitly rejected
 * by the contract: identity decides layout, hit-test, state and lifecycle. */
#define WN_BLOB_NODE_VIDEO 6

/* Blob v5: `z_index` uses INT32_MIN as the "auto" sentinel, so every other
 * int32 is a valid explicit CSS `z-index` (negative, zero and positive).
 * An explicit `z-index: -2147483648` is not representable in the blob; the
 * frontend diagnoses it and falls back to auto. */
#define WN_BLOB_Z_INDEX_AUTO INT32_MIN

/* Loader limits: the layout/paint walk is recursive, so a crafted chain would
 * otherwise overflow the stack. Both are rejected before a core is built. */
#define WN_BLOB_MAX_NODES 65536u
#define WN_BLOB_MAX_DEPTH 512

/* The text backend clamps at paint time; reject out-of-range sizes up front so
 * a document cannot claim text it will never draw. */
#define WN_BLOB_MIN_FONT_SIZE 1.0f
#define WN_BLOB_MAX_FONT_SIZE 1024.0f

typedef enum {
    WN_BLOB_SECTION_NODES = 1,
    WN_BLOB_SECTION_NAMES = 2,
    WN_BLOB_SECTION_STRINGS = 3,
    WN_BLOB_SECTION_INPUTS = 4,
    /* Blob v6: optional per-node state styles. Absent when no node has one. */
    WN_BLOB_SECTION_STATES = 5,
    /* Blob v6: optional per-node text extras (ellipsis). Additive section;
     * absent when no text run carries a flag. */
    WN_BLOB_SECTION_TEXT_EXTRAS = 6,
    /* Blob v7: optional per-video media intent. Absent when the document has
     * no kind==video node. */
    WN_BLOB_SECTION_MEDIA = 7,
    /* Blob v8: class model. CLASSES is sorted by name; RULES holds the
     * interpreted declarations per class; TOKENS holds the global custom
     * properties. A v8 writer always emits the three; the loader accepts them
     * absent (a class-free document) but validates any that is present. */
    WN_BLOB_SECTION_CLASSES = 8,
    WN_BLOB_SECTION_RULES = 9,
    WN_BLOB_SECTION_TOKENS = 10,
    /* Blob v10: optional gradient stops (8 bytes each). Absent when no node
     * carries a gradient; a gradient node whose range falls outside the
     * section is rejected by the loader. */
    WN_BLOB_SECTION_STOPS = 11
} wn_blob_section_id;

typedef struct {
    uint32_t id;
    uint32_t offset;
    uint32_t size;
    uint32_t reserved;
} WnBlobSection;

/* Blob v11 header: 52 bytes, little-endian.
 *
 *   magic, version, section_count, file_size, node_count,
 *   viewport_width, viewport_height,
 *   schema_id[16]   canonical format hash (see wn_blob_format.c)
 *   build_id        leading 32 bits of the compiler commit, 0 = unknown
 *   reserved       0
 *
 * The seven leading scalars keep their v10 offsets, so the section table still
 * starts at WN_BLOB_HEADER_SIZE. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t section_count;
    uint32_t file_size;
    uint32_t node_count;
    uint32_t viewport_width;
    uint32_t viewport_height;
    uint8_t schema_id[WN_BLOB_SCHEMA_ID_SIZE];
    uint32_t build_id;
    uint32_t reserved;
} WnBlobHeader;

/* Blob v9 box constraint (min-width/min-height/max-width/max-height).
 *
 * 16 bytes, 4-byte aligned, no pointers:
 *   value      resolved px at compile time (the fallback lane)
 *   pct        percentage number (0..100); 0 means no percentage
 *   rel_value  numeric value in the relative unit (em/rem/vh/vw)
 *   rel_unit   0 none, 1 em, 2 rem, 3 vh, 4 vw
 *   flags      bit 0 = the property was declared; bits 1..7 reserved (0)
 *   reserved   0
 *
 * At most one of pct/rel_unit is non-zero. The runtime prefers the relative
 * lane, then the percentage lane, then value. An undeclared box is all zero.
 * min and max keep their CSS no-bound meaning through flags == 0. */
typedef struct {
    float value;
    float pct;
    float rel_value;
    uint8_t rel_unit;
    uint8_t flags;
    uint16_t reserved;
} WnBlobBoxLength;

#define WN_BLOB_BOX_DECLARED 0x01u
/* Blob v10: the three lanes are one calc() sum (value + pct*basis + rel).
 * With this bit pct and rel_unit may coexist, value may be negative and the
 * loader/reader sum instead of picking a single lane. */
#define WN_BLOB_BOX_CALC     0x02u
#define WN_BLOB_BOX_FLAG_ALL 0x03u
#define WN_BLOB_BOX_UNIT_NONE 0u
#define WN_BLOB_BOX_UNIT_EM   1u
#define WN_BLOB_BOX_UNIT_REM  2u
#define WN_BLOB_BOX_UNIT_VH   3u
#define WN_BLOB_BOX_UNIT_VW   4u

/* Blob v10 fill descriptor (24 bytes, 4-byte aligned, no pointers):
 *
 *   kind         0 solid, 1 linear-gradient, 2 radial-gradient
 *   stop_count   0 for solid; 2..WN_BLOB_MAX_STOPS for a gradient
 *   flags        bit 0 repeating-*, bit 1 circle (radial); bits 2..7 reserved
 *   reserved     0
 *   p0..p3       kind-specific parameters (see docs/blob-v10.md):
 *                linear: p0 = angle in CSS degrees (0 = to top, 90 = to right)
 *                radial: p0,p1 = centre x,y fractions; p2 = radius fraction
 *                        (0 = farthest corner); p3 = 0
 *   stop_offset  first WnBlobStop record inside STOPS (0 when solid)
 *
 * A solid node keeps using the historical `background` ARGB field; the
 * descriptor is then all zero. A gradient node leaves `background` at 0 unless
 * a background-color was also declared. */
#define WN_BLOB_MAX_STOPS 8u
#define WN_BLOB_FILL_SOLID  0u
#define WN_BLOB_FILL_LINEAR 1u
#define WN_BLOB_FILL_RADIAL 2u
#define WN_BLOB_FILL_REPEATING 0x01u
#define WN_BLOB_FILL_CIRCLE    0x02u
#define WN_BLOB_FILL_FLAG_ALL  0x03u

typedef struct {
    uint8_t kind;
    uint8_t stop_count;
    uint8_t flags;
    uint8_t reserved;
    float p0;
    float p1;
    float p2;
    float p3;
    uint32_t stop_offset;
} WnBlobFill;

/* Blob v10 gradient stop: position 0..=1 and ARGB. Records are ordered by
 * position (equal positions are allowed for hard transitions). */
typedef struct {
    float pos;
    uint32_t argb;
} WnBlobStop;

/* Fixed-width on-disk projection of UiNode: every string becomes a byte
 * offset into the strings section (0 means NULL). The field order and width
 * must match the BLOB_NODE struct that the Rust frontend writes. */
typedef struct {
    int32_t parent;
    int32_t kind;
    int32_t direction;
    int32_t justify;
    int32_t align;
    int32_t wrap;
    float width;
    float height;
    float width_pct;
    float height_pct;
    float margin[4];
    float padding[4];
    uint32_t background;
    uint32_t text;
    uint32_t hover_bg;
    uint32_t press_bg;
    uint32_t selected_bg;
    int32_t action;
    float gap;
    float font_size;
    uint32_t text_color;
    int32_t grid_mode;
    float grid_column_px;
    float grid_auto_rows;
    float row_gap;
    float column_gap;
    int32_t overflow;
    float image_width;
    float image_height;
    uint32_t image_src;
    uint32_t image_alt;
    int32_t object_fit;
    float border_width;
    uint32_t border_color;
    float border_radius;
    float shadow_x;
    float shadow_y;
    float shadow_blur;
    float shadow_spread;
    uint32_t shadow_color;
    int32_t text_align;
    float line_height;
    int32_t margin_auto;
    int32_t box_sizing;
    float flex_grow;
    float flex_shrink;
    float flex_basis;
    uint32_t font_family;
    int32_t font_weight;
    float opacity;
    /* Blob v4: positioning. `position` is 0 static, 1 relative, 2 absolute,
     * 3 fixed, 4 sticky. `inset` is top,right,bottom,left; `inset_mask` bit
     * 0..3 marks a declared side and bit 4..7 marks that side as a percentage
     * (value stays a percentage number; the runtime resolves it against the
     * containing block). Mask 0 = all four insets are `auto`. */
    int32_t position;
    float inset[4];
    uint32_t inset_mask;
    /* Blob v5: CSS `z-index`. WN_BLOB_Z_INDEX_AUTO (INT32_MIN) means `auto`;
     * every other int32 is an explicit stacking level. A positioned node
     * (relative/absolute/fixed/sticky) or a static flex/grid item with a value
     * other than auto creates a stacking context; z-index on any other static
     * node is ignored by the runtime, matching CSS. */
    int32_t z_index;
    /* Blob v8: compiled class mask. Class id `c` owns bit `c - 1`; word
     * `w` holds classes `32w + 1 .. 32w + 32` (little-endian words, bit 0
     * first). Bits at or above the CLASSES count are rejected by the loader.
     * 14 words = WN_BLOB_MAX_CLASSES (448) with no implicit padding. */
    uint32_t class_mask[WN_BLOB_CLASS_MASK_WORDS];
    /* Blob v9: min/max box constraints. Order: min-width, max-width,
     * min-height, max-height; 4 * 16 = 64 bytes appended after the mask, so
     * the v8 field offsets (and NODE_BACKGROUND_OFFSET) are unchanged. */
    WnBlobBoxLength min_width;
    WnBlobBoxLength max_width;
    WnBlobBoxLength min_height;
    WnBlobBoxLength max_height;
    /* Blob v10: background fill (solid = all zero) and `aspect-ratio`.
     * `aspect_ratio` is width / height; it is meaningful only when
     * `aspect_flags` has WN_BLOB_ASPECT_DECLARED. Appended at the end, so
     * every earlier offset (including NODE_BACKGROUND_OFFSET) is unchanged. */
    WnBlobFill fill;
    float aspect_ratio;
    uint8_t aspect_flags;
    /* Blob v10 calc(): bits 0/1 mark a width/height whose px and percentage
     * lanes are a sum (see docs/blob-v10.md). Bits 2..7 are reserved (0). */
    uint8_t calc_flags;
    uint8_t aspect_reserved[2];
} WnBlobNode;

#define WN_BLOB_ASPECT_DECLARED 0x01u
#define WN_BLOB_CALC_WIDTH     0x01u
#define WN_BLOB_CALC_HEIGHT    0x02u
#define WN_BLOB_CALC_FLAG_ALL  0x03u

typedef struct {
    int32_t node;
    uint32_t value;       /* strings offset */
    uint32_t placeholder; /* strings offset */
    int32_t max_length;
    int32_t password;
} WnBlobInput;

/* Blob v6 optional states section. A sequence of records:
 *
 *   WnBlobStateRecord { int32 node; uint8 state_count; uint8 initial_state;
 *                        uint8 reserved[2]; }
 *   followed by `state_count` WnBlobStateStyle entries (16 bytes each).
 *
 * Only nodes with at least one non-default state carry a record. The loader
 * validates the node index, the state mask (1..4 unique states), the presence
 * bits and the record boundaries.
 */
typedef struct {
    uint8_t state;       /* 0 hover, 1 press, 2 focus, 3 disabled,
                          * 4 focus-visible, 5 focus-within */
    uint8_t present;     /* bit0 background, bit1 text, bit2 border,
                          * bit3 font-weight (in `reserved`) */
    uint16_t reserved;   /* v6 additive: state font-weight 100..900 */
    uint32_t background; /* ARGB, valid when present bit 0 */
    uint32_t text;       /* ARGB, valid when present bit 1 */
    uint32_t border_color; /* ARGB, valid when present bit 2 */
} WnBlobStateStyle;

typedef struct {
    int32_t node;
    uint8_t state_count;    /* 0..6 style entries */
    uint8_t initial_state;  /* runtime bits seeded at load (disabled = 0x10) */
    uint8_t reserved[2];
    /* WnBlobStateStyle entries follow in the section. */
} WnBlobStateRecord;

/* Blob v6 optional text extras section. A sequence of 8-byte records in
 * strictly increasing node order:
 *
 *   WnBlobTextExtras { int32 node; uint8 flags; uint8 reserved[3]; }
 *
 * Only text nodes with a nonzero flag byte carry a record. Bit 0 marks
 * `text-overflow: ellipsis` on a clipped (`overflow: hidden`) box. */
typedef struct {
    int32_t node;
    uint8_t flags;
    uint8_t reserved[3];
} WnBlobTextExtras;

#define WN_TEXT_FLAG_ELLIPSIS 0x01u

/* Blob v7 optional media section (id 7). A sequence of 16-byte records in
 * strictly increasing node order, one per kind==video node:
 *
 *   WnBlobMediaRecord { int32 node; uint32 src; uint32 poster;
 *                       uint8 flags; uint8 preload; uint8 reserved[2]; }
 *
 * `src` is a strings offset or 0. Offset 0 means "no source yet" (a host-bound
 * player node: the gallery creates the box/poster and the host calls
 * wn_node_media_set_source before open). A non-zero offset must be non-empty
 * and must not contain a scheme (`://`). `poster` is a strings offset or 0.
 * `flags` uses WN_MEDIA_FLAG_* and bits 4..7 are rejected. `preload` is 0
 * none, 1 metadata (default), 2 auto. The section is absent when the document
 * has no video node, every video node has exactly one record, and a record may
 * not target any other kind.
 */
#define WN_MEDIA_FLAG_CONTROLS 0x01u
#define WN_MEDIA_FLAG_AUTOPLAY 0x02u
#define WN_MEDIA_FLAG_LOOP     0x04u
#define WN_MEDIA_FLAG_MUTED    0x08u
#define WN_MEDIA_FLAG_ALL      0x0Fu

#define WN_MEDIA_PRELOAD_NONE     0u
#define WN_MEDIA_PRELOAD_METADATA 1u
#define WN_MEDIA_PRELOAD_AUTO     2u

typedef struct {
    int32_t  node;       /* node index; kind must be 6 */
    uint32_t src;        /* strings offset; mandatory, != 0, non-empty */
    uint32_t poster;     /* strings offset; 0 = no poster */
    uint8_t  flags;      /* WN_MEDIA_FLAG_* */
    uint8_t  preload;    /* 0 none, 1 metadata, 2 auto */
    uint8_t  reserved[2];/* 0 */
} WnBlobMediaRecord;

/* ---- Blob v8 class model ------------------------------------------------ */

/* Typed load failure. The loader records the first failure in a thread-local
 * slot; wn_last_error() keeps the detailed message. The codes cover the v8
 * rules (version rule, class sections, node masks). Older failure paths keep
 * their message-only contract and leave WN_BLOB_ERROR_NONE. */
typedef enum {
    WN_BLOB_ERROR_NONE = 0,
    WN_BLOB_ERROR_MAGIC,
    WN_BLOB_ERROR_VERSION_V9,   /* a v9 document in the v11 reader */
    WN_BLOB_ERROR_VERSION_V8,   /* a v8 document in the v11 reader */
    WN_BLOB_ERROR_VERSION_V7,   /* a v7 document in the v11 reader */
    WN_BLOB_ERROR_VERSION,
    WN_BLOB_ERROR_CLASSES,
    WN_BLOB_ERROR_RULES,
    WN_BLOB_ERROR_TOKENS,
    WN_BLOB_ERROR_NODE_MASK,
    WN_BLOB_ERROR_NODE_BOX,     /* corrupt v9 min/max box */
    WN_BLOB_ERROR_NODE_FILL,    /* corrupt v10 fill descriptor */
    WN_BLOB_ERROR_STOPS,        /* corrupt v10 STOPS section */
    WN_BLOB_ERROR_NODE_RATIO,   /* corrupt v10 aspect-ratio field */
    WN_BLOB_ERROR_DECL_TOKEN,   /* v10 token id outside TOKENS */
    WN_BLOB_ERROR_SCHEMA,       /* v11: same version, different format */
    WN_BLOB_ERROR_VERSION_V10   /* a v10 document in the v11 reader */
} WnBlobError;

WnBlobError wn_blob_last_error(void);

/* Blob v11 identity helpers. The schema id is derived from the canonical
 * format description in wn_blob_format.c; the loader compares it byte for byte
 * after the version check. */
void wn_blob_schema_id(uint8_t out[WN_BLOB_SCHEMA_ID_SIZE]);
/* Lowercase hex of a 16-byte id; `out` needs 33 bytes. */
void wn_blob_schema_id_hex(const uint8_t id[WN_BLOB_SCHEMA_ID_SIZE], char out[33]);
/* Fills magic, version, schema_id, build_id and reserved in a synthetic test
 * header. Fixture builders call this instead of copying the identity fields. */
void wn_blob_header_identity(WnBlobHeader *header);

/* CLASSES section (id 8): one 8-byte record per class, sorted by name
 * (byte-wise strcmp), class ids 1..N in that order. `name` is a strings
 * offset; it must be non-empty and NUL-terminated inside the pool. */
typedef struct {
    uint32_t name;
    uint32_t class_id;
} WnBlobClass;

/* RULES section (id 9): a 16-byte header followed by fixed-size records:
 *
 *   WnBlobRulesHeader (16 bytes)
 *   WnBlobRule rules[rule_count]      (12 bytes each, class_id ascending)
 *   WnBlobRuleDecl decls[decl_count]  (12 bytes each, shared by the rules)
 *
 * A rule attaches a run of interpreted declarations to one class. Records are
 * in ascending class_id; rules of the same class keep source order, so a
 * runtime cascade can apply them sequentially. `specificity` packs the
 * selector specificity as (ids << 8) | (classes << 4) | (types), each nibble
 * clamped to 15; v8 only emits single-class subjects (0x010). */
typedef struct {
    uint32_t class_id;
    uint32_t decl_offset;   /* index into the decl array */
    uint16_t decl_count;    /* >= 1 */
    uint16_t specificity;
} WnBlobRule;

/* One interpreted declaration. `property` is a WN_BLOB_PROP_* id; the
 * meaning of value_a/value_b and the allowed flags depend on it (documented
 * in docs/blob-v8.md). No pointers: strings are pool offsets. */
typedef struct {
    uint16_t property;
    uint16_t flags;
    uint32_t value_a;
    uint32_t value_b;
    uint32_t token_id;      /* Blob v10: 1..=TOKENS count, 0 = none */
} WnBlobRuleDecl;

typedef struct {
    uint32_t rule_count;
    uint32_t decl_count;
    uint32_t reserved[2];
} WnBlobRulesHeader;

/* Declaration flags. Unit bits are meaningful for length properties only. */
#define WN_BLOB_DECL_UNIT_MASK    0x0007u
#define WN_BLOB_DECL_UNIT_PX      0x0000u
#define WN_BLOB_DECL_UNIT_EM      0x0001u
#define WN_BLOB_DECL_UNIT_REM     0x0002u
#define WN_BLOB_DECL_UNIT_VH      0x0003u
#define WN_BLOB_DECL_UNIT_VW      0x0004u
#define WN_BLOB_DECL_UNIT_PCT     0x0005u
#define WN_BLOB_DECL_UNIT_NUMBER  0x0006u
#define WN_BLOB_DECL_AUTO         0x0008u  /* auto / normal keyword value */
#define WN_BLOB_DECL_NORMAL       0x0010u  /* line-height: normal */
#define WN_BLOB_DECL_CURRENT_COLOR 0x0020u /* currentColor / unresolved */
#define WN_BLOB_DECL_IMPORTANT    0x0040u
/* Blob v10: the declaration keeps a token reference (`token_id`). The other
 * declarations store an already-resolved value and leave it at 0. */
#define WN_BLOB_DECL_TOKEN        0x0080u
#define WN_BLOB_DECL_FLAG_MASK    0x00FFu

/* Property ids. Append only: the numbers are a format contract. */
enum {
    WN_BLOB_PROP_NONE = 0,
    WN_BLOB_PROP_BACKGROUND = 1,        /* ARGB                        */
    WN_BLOB_PROP_COLOR = 2,             /* ARGB                        */
    WN_BLOB_PROP_BORDER_TOP_COLOR = 3,  /* ARGB | CURRENT              */
    WN_BLOB_PROP_BORDER_RIGHT_COLOR = 4,
    WN_BLOB_PROP_BORDER_BOTTOM_COLOR = 5,
    WN_BLOB_PROP_BORDER_LEFT_COLOR = 6,
    WN_BLOB_PROP_BORDER_TOP_WIDTH = 7,  /* length                      */
    WN_BLOB_PROP_BORDER_RIGHT_WIDTH = 8,
    WN_BLOB_PROP_BORDER_BOTTOM_WIDTH = 9,
    WN_BLOB_PROP_BORDER_LEFT_WIDTH = 10,
    WN_BLOB_PROP_BORDER_TOP_STYLE = 11, /* enum 0 none, 1 solid        */
    WN_BLOB_PROP_BORDER_RIGHT_STYLE = 12,
    WN_BLOB_PROP_BORDER_BOTTOM_STYLE = 13,
    WN_BLOB_PROP_BORDER_LEFT_STYLE = 14,
    WN_BLOB_PROP_BORDER_RADIUS = 15,    /* length (uniform)            */
    WN_BLOB_PROP_MARGIN_TOP = 16,       /* length | AUTO               */
    WN_BLOB_PROP_MARGIN_RIGHT = 17,
    WN_BLOB_PROP_MARGIN_BOTTOM = 18,
    WN_BLOB_PROP_MARGIN_LEFT = 19,
    WN_BLOB_PROP_PADDING_TOP = 20,      /* length                      */
    WN_BLOB_PROP_PADDING_RIGHT = 21,
    WN_BLOB_PROP_PADDING_BOTTOM = 22,
    WN_BLOB_PROP_PADDING_LEFT = 23,
    WN_BLOB_PROP_WIDTH = 24,            /* length | AUTO               */
    WN_BLOB_PROP_HEIGHT = 25,
    WN_BLOB_PROP_GAP = 26,              /* length                      */
    WN_BLOB_PROP_ROW_GAP = 27,
    WN_BLOB_PROP_COLUMN_GAP = 28,
    WN_BLOB_PROP_DISPLAY = 29,          /* enum 0 block .. 4 inline    */
    WN_BLOB_PROP_FLEX_DIRECTION = 30,   /* enum 0 row, 1 column        */
    WN_BLOB_PROP_JUSTIFY_CONTENT = 31,  /* enum 0 start .. 3 between   */
    WN_BLOB_PROP_ALIGN_ITEMS = 32,      /* enum 0 start .. 3 stretch   */
    WN_BLOB_PROP_FLEX_WRAP = 33,        /* enum 0 nowrap, 1 wrap       */
    WN_BLOB_PROP_OVERFLOW = 34,         /* enum 0 visible .. 3 auto    */
    WN_BLOB_PROP_TEXT_OVERFLOW = 35,    /* enum 0 clip, 1 ellipsis     */
    WN_BLOB_PROP_OBJECT_FIT = 36,       /* enum 0 fill, 1 cover, 2 contain */
    WN_BLOB_PROP_TEXT_ALIGN = 37,       /* enum 0 left, 1 center, 2 right */
    WN_BLOB_PROP_LINE_HEIGHT = 38,      /* length | NUMBER | NORMAL    */
    WN_BLOB_PROP_BOX_SIZING = 39,       /* enum 0 content, 1 border    */
    WN_BLOB_PROP_OPACITY = 40,          /* NUMBER 0..1                 */
    WN_BLOB_PROP_FLEX_GROW = 41,        /* NUMBER >= 0                 */
    WN_BLOB_PROP_FLEX_SHRINK = 42,      /* NUMBER >= 0                 */
    WN_BLOB_PROP_FLEX_BASIS = 43,       /* length | AUTO               */
    WN_BLOB_PROP_FONT_SIZE = 44,        /* length                      */
    WN_BLOB_PROP_FONT_WEIGHT = 45,      /* integer 100..900            */
    WN_BLOB_PROP_FONT_FAMILY = 46,      /* strings offset              */
    WN_BLOB_PROP_Z_INDEX = 47,          /* integer | AUTO              */
    WN_BLOB_PROP_TOP = 48,              /* length | AUTO               */
    WN_BLOB_PROP_RIGHT = 49,
    WN_BLOB_PROP_BOTTOM = 50,
    WN_BLOB_PROP_LEFT = 51,
    WN_BLOB_PROP_GRID_COLUMNS = 52,     /* value_a mode 1, value_b px  */
    WN_BLOB_PROP_GRID_AUTO_ROWS = 53,   /* length | AUTO               */
    WN_BLOB_PROP_SHADOW_OFFSET = 54,    /* value_a x, value_b y (px)   */
    WN_BLOB_PROP_SHADOW_SHAPE = 55,     /* value_a blur, value_b spread */
    WN_BLOB_PROP_SHADOW_COLOR = 56,     /* ARGB | CURRENT              */
    WN_BLOB_PROP_COUNT = 57
};

/* TOKENS section (id 10): one 8-byte record per global custom property, sorted
 * by name. Both offsets point into the strings pool; names start with "--"
 * and the values are already var()-substituted. */
typedef struct {
    uint32_t name;
    uint32_t value;
} WnBlobToken;

struct wn_document;

/* Parse a .wnui image already resident in memory. The buffer is validated
 * exactly like wn_document_load_blob() but is never modified or freed: the
 * document borrows the string pool.
 *
 * Internal loader. Documents are reference counted and wn_core_create()
 * retains the one it is given, so `data` must stay alive and unchanged until
 * the LAST reference is released - not merely until the caller's
 * wn_document_destroy(), which only drops the caller's reference. The builtin
 * document satisfies this with static storage (kBuiltinBlob). */
struct wn_document *wn_document_load_blob_memory(const void *data, size_t size);

#if defined(__cplusplus)
}
#endif

#endif
