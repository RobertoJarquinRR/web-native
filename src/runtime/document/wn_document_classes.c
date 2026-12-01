/*
 * wn_document_classes.c - blob v8 class model.
 *
 * The v11 reader accepts only version 11 (v10/v9/v8/v7 files get typed errors)
 * and validates CLASSES, RULES and TOKENS before a document exists, so a
 * malformed section can never be partially applied. The per-node mask is
 * stored on UiNode by the loader as part of the compiled base; the runtime
 * class cascade lives in core/model/class.c and keeps its own active mask.
 * Blob v10 adds a token reference per declaration (validated here against the
 * TOKENS table) and delegates the fill/STOPS/aspect-ratio rules to
 * wn_blob_v10.c. Blob v11 adds the canonical schema id and build id to the
 * header; the check lives in wn_blob_check_header below.
 */
#include <math.h>
#include <string.h>

#include "webnative.h"
#include "document/wn_document_classes.h"
#include "document/wn_document_format.h"
#include "document/wn_document_internal.h"
#include "wn_internal.h"

_Static_assert(sizeof(WnBlobClass) == 8, "WnBlobClass must stay 8 bytes");
_Static_assert(sizeof(WnBlobRule) == 12, "WnBlobRule must stay 12 bytes");
_Static_assert(sizeof(WnBlobRuleDecl) == 16, "WnBlobRuleDecl must stay 16 bytes");
_Static_assert(sizeof(WnBlobRulesHeader) == 16, "WnBlobRulesHeader must stay 16 bytes");
_Static_assert(sizeof(WnBlobToken) == 8, "WnBlobToken must stay 8 bytes");
_Static_assert(sizeof(WnBlobBoxLength) == 16, "WnBlobBoxLength must stay 16 bytes");
_Static_assert(WN_BLOB_CLASS_MASK_WORDS * 32u == WN_BLOB_MAX_CLASSES,
               "class mask words must cover exactly the class cap");
_Static_assert(WN_MAX_DOC_CLASSES == WN_BLOB_MAX_CLASSES,
               "runtime and blob class caps must agree");
_Static_assert(WN_MAX_DOC_CLASS_WORDS == WN_BLOB_CLASS_MASK_WORDS,
               "UiNode mask and on-disk mask must have the same capacity");

/* Cap on the global token table. Tokens are document-wide custom properties;
 * this is far above any real stylesheet and keeps the section bounded. */
#define WN_BLOB_MAX_TOKENS 1024u

/* Blob v9/v10: one min/max box. A plain box uses exactly one value lane
 * (relative, percentage or px) and every number must be finite and
 * non-negative. The blob v10 calc() flag turns the three lanes into one sum:
 * pct and rel may coexist and the px term may be negative (used-value clamp).
 * A corrupt box rejects the document before layout can divide by a NaN or
 * clamp to a negative size. */
int wn_blob_box_valid(const WnBlobBoxLength *box, const char *what,
                          uint32_t node, const char *origin)
{
    int declared = (box->flags & WN_BLOB_BOX_DECLARED) != 0u;
    int calc = (box->flags & WN_BLOB_BOX_CALC) != 0u;
    if ((box->flags & (uint8_t)(0xFFu ^ WN_BLOB_BOX_FLAG_ALL)) != 0u ||
        box->reserved != 0u) {
        wn_set_error("wn_document_load_blob: %s: node %u %s has invalid flags "
                     "0x%x/reserved %u", origin, node, what,
                     (unsigned)box->flags, (unsigned)box->reserved);
        return 0;
    }
    if (!declared) {
        if (calc || box->value != 0.0f || box->pct != 0.0f ||
            box->rel_value != 0.0f || box->rel_unit != WN_BLOB_BOX_UNIT_NONE) {
            wn_set_error("wn_document_load_blob: %s: node %u %s is not "
                         "declared but carries a value", origin, node, what);
            return 0;
        }
        return 1;
    }
    if (box->rel_unit > WN_BLOB_BOX_UNIT_VW) {
        wn_set_error("wn_document_load_blob: %s: node %u %s has unit %u",
                     origin, node, what, (unsigned)box->rel_unit);
        return 0;
    }
    if (!calc && box->rel_unit != WN_BLOB_BOX_UNIT_NONE && box->pct != 0.0f) {
        wn_set_error("wn_document_load_blob: %s: node %u %s mixes percentage "
                     "and relative lanes", origin, node, what);
        return 0;
    }
    if (!isfinite(box->value) || (!calc && box->value < 0.0f)) {
        wn_set_error("wn_document_load_blob: %s: node %u %s has invalid px %.4f",
                     origin, node, what, (double)box->value);
        return 0;
    }
    if (box->pct != 0.0f && (!isfinite(box->pct) || box->pct < 0.0f)) {
        wn_set_error("wn_document_load_blob: %s: node %u %s has invalid "
                     "percentage %.4f", origin, node, what, (double)box->pct);
        return 0;
    }
    if (box->rel_unit != WN_BLOB_BOX_UNIT_NONE &&
        (!isfinite(box->rel_value) || box->rel_value < 0.0f)) {
        wn_set_error("wn_document_load_blob: %s: node %u %s has invalid "
                     "relative value %.4f", origin, node, what,
                     (double)box->rel_value);
        return 0;
    }
    return 1;
}

/* Blob v9: validate then materialise the four min/max boxes of one node. The
 * loader calls this before any box value can reach layout. */
static void copy_box(UiBoxLength *dst, const WnBlobBoxLength *src)
{
    dst->value = src->value;
    dst->pct = src->pct;
    dst->rel_value = src->rel_value;
    dst->rel_unit = src->rel_unit;
    dst->declared = src->flags & WN_BLOB_BOX_DECLARED;
    dst->calc = src->flags & WN_BLOB_BOX_CALC;
    dst->reserved = 0u;
}

int wn_blob_node_boxes(const WnBlobNode *src, UiNode *dst, uint32_t node,
                       const char *origin)
{
    if (!wn_blob_box_valid(&src->min_width, "min-width", node, origin) ||
        !wn_blob_box_valid(&src->max_width, "max-width", node, origin) ||
        !wn_blob_box_valid(&src->min_height, "min-height", node, origin) ||
        !wn_blob_box_valid(&src->max_height, "max-height", node, origin)) {
        return 0;
    }
    copy_box(&dst->min_width, &src->min_width);
    copy_box(&dst->max_width, &src->max_width);
    copy_box(&dst->min_height, &src->min_height);
    copy_box(&dst->max_height, &src->max_height);
    return 1;
}

int wn_blob_check_header(const WnBlobHeader *header, const char *origin)
{
    wn_blob_error_reset();
    if (header->magic != WN_BLOB_MAGIC) {
        return wn_blob_fail(WN_BLOB_ERROR_MAGIC, origin, "bad magic 0x%08x",
                         (unsigned)header->magic);
    }
    if (header->version == WN_BLOB_VERSION) {
        uint8_t expected[WN_BLOB_SCHEMA_ID_SIZE];
        char document_id[33];
        char expected_id[33];
        wn_blob_schema_id(expected);
        if (memcmp(header->schema_id, expected, sizeof(expected)) == 0) {
            return 1;
        }
        wn_blob_schema_id_hex(header->schema_id, document_id);
        wn_blob_schema_id_hex(expected, expected_id);
        return wn_blob_fail(WN_BLOB_ERROR_SCHEMA, origin,
                            "blob schema %s (build %08x) does not match this "
                            "build's schema %s; the document was compiled with "
                            "a different build of the same format (blob "
                            "version %u)",
                            document_id, (unsigned)header->build_id,
                            expected_id, (unsigned)WN_BLOB_VERSION);
    }
    if (header->version == WN_BLOB_VERSION_V10) {
        return wn_blob_fail(WN_BLOB_ERROR_VERSION_V10, origin,
                         "blob version 10 is not supported by the version 11 "
                         "reader; recompile the document");
    }
    if (header->version == WN_BLOB_VERSION_V9) {
        return wn_blob_fail(WN_BLOB_ERROR_VERSION_V9, origin,
                         "blob version 9 is not supported by the version 11 reader; "
                         "recompile the document");
    }
    if (header->version == WN_BLOB_VERSION_V8) {
        return wn_blob_fail(WN_BLOB_ERROR_VERSION_V8, origin,
                         "blob version 8 is not supported by the version 11 reader; "
                         "recompile the document");
    }
    if (header->version == WN_BLOB_VERSION_V7) {
        return wn_blob_fail(WN_BLOB_ERROR_VERSION_V7, origin,
                         "blob version 7 is not supported by the version 11 reader; "
                         "recompile the document");
    }
    return wn_blob_fail(WN_BLOB_ERROR_VERSION, origin,
                     "unsupported blob version %u (expected %u)",
                     (unsigned)header->version, (unsigned)WN_BLOB_VERSION);
}

/* 0 absent, 1 present and in bounds, -1 present but out of bounds. */
static int class_section(const WnBlobSection *sections, uint32_t count, uint32_t id,
                         uint32_t file_size, const WnBlobSection **out,
                         uint32_t *out_size)
{
    uint32_t i;
    for (i = 0; i < count; ++i) {
        const WnBlobSection *section = &sections[i];
        if (section->id != id) {
            continue;
        }
        if (section->offset > file_size || section->size > file_size - section->offset) {
            return -1;
        }
        *out = section;
        *out_size = section->size;
        return 1;
    }
    return 0;
}

/* A non-zero offset must point inside the pool and reach a NUL before the
 * pool ends. Class and token names/values are never empty. */
static int pool_string_valid(const char *pool, uint32_t pool_size, uint32_t offset)
{
    if (offset == 0u || offset >= pool_size) {
        return 0;
    }
    return memchr(pool + offset, '\0', (size_t)(pool_size - offset)) != NULL;
}

static const char *pool_string(const char *pool, uint32_t pool_size, uint32_t offset)
{
    return pool_string_valid(pool, pool_size, offset) ? pool + offset : NULL;
}

/* ---- declaration validation --------------------------------------------- */

static int prop_is_color(uint16_t property)
{
    return property == WN_BLOB_PROP_BACKGROUND || property == WN_BLOB_PROP_COLOR ||
           (property >= WN_BLOB_PROP_BORDER_TOP_COLOR &&
            property <= WN_BLOB_PROP_BORDER_LEFT_COLOR) ||
           property == WN_BLOB_PROP_SHADOW_COLOR;
}

static int prop_allows_current_color(uint16_t property)
{
    return (property >= WN_BLOB_PROP_BORDER_TOP_COLOR &&
            property <= WN_BLOB_PROP_BORDER_LEFT_COLOR) ||
           property == WN_BLOB_PROP_SHADOW_COLOR;
}

static int prop_is_length(uint16_t property)
{
    return (property >= WN_BLOB_PROP_BORDER_TOP_WIDTH &&
            property <= WN_BLOB_PROP_COLUMN_GAP) ||
           property == WN_BLOB_PROP_LINE_HEIGHT ||
           property == WN_BLOB_PROP_FLEX_BASIS ||
           property == WN_BLOB_PROP_FONT_SIZE ||
           (property >= WN_BLOB_PROP_TOP && property <= WN_BLOB_PROP_GRID_AUTO_ROWS);
}

static int prop_allows_auto(uint16_t property)
{
    return (property >= WN_BLOB_PROP_MARGIN_TOP &&
            property <= WN_BLOB_PROP_MARGIN_LEFT) ||
           property == WN_BLOB_PROP_WIDTH || property == WN_BLOB_PROP_HEIGHT ||
           property == WN_BLOB_PROP_FLEX_BASIS || property == WN_BLOB_PROP_Z_INDEX ||
           (property >= WN_BLOB_PROP_TOP && property <= WN_BLOB_PROP_LEFT) ||
           property == WN_BLOB_PROP_GRID_AUTO_ROWS;
}

static int prop_is_number(uint16_t property)
{
    return property == WN_BLOB_PROP_OPACITY ||
           property == WN_BLOB_PROP_FLEX_GROW ||
           property == WN_BLOB_PROP_FLEX_SHRINK;
}

static int prop_is_enum(uint16_t property)
{
    return property == WN_BLOB_PROP_DISPLAY ||
           property == WN_BLOB_PROP_FLEX_DIRECTION ||
           property == WN_BLOB_PROP_JUSTIFY_CONTENT ||
           property == WN_BLOB_PROP_ALIGN_ITEMS ||
           property == WN_BLOB_PROP_FLEX_WRAP ||
           property == WN_BLOB_PROP_OVERFLOW ||
           property == WN_BLOB_PROP_TEXT_OVERFLOW ||
           property == WN_BLOB_PROP_OBJECT_FIT ||
           property == WN_BLOB_PROP_TEXT_ALIGN ||
           property == WN_BLOB_PROP_BOX_SIZING ||
           (property >= WN_BLOB_PROP_BORDER_TOP_STYLE &&
            property <= WN_BLOB_PROP_BORDER_LEFT_STYLE);
}

static uint32_t enum_max(uint16_t property)
{
    switch (property) {
    case WN_BLOB_PROP_DISPLAY: return 4u;
    case WN_BLOB_PROP_FLEX_DIRECTION: return 1u;
    case WN_BLOB_PROP_JUSTIFY_CONTENT: return 3u;
    case WN_BLOB_PROP_ALIGN_ITEMS: return 3u;
    case WN_BLOB_PROP_FLEX_WRAP: return 1u;
    case WN_BLOB_PROP_OVERFLOW: return 3u;
    case WN_BLOB_PROP_TEXT_OVERFLOW: return 1u;
    case WN_BLOB_PROP_OBJECT_FIT: return 2u;
    case WN_BLOB_PROP_TEXT_ALIGN: return 2u;
    case WN_BLOB_PROP_BOX_SIZING: return 1u;
    default: return 1u; /* border style: none, solid */
    }
}

static int float_bits_finite(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return isfinite(value);
}

static float bits_to_float(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/* Validates one declaration against its property contract. `pool` may be NULL
 * for the font-family check only if the section is not using it. */
static int decl_valid(const WnBlobRuleDecl *decl, const char *pool, uint32_t pool_size,
                      uint32_t index, uint32_t token_count, const char *origin)
{
    uint16_t property = decl->property;
    uint16_t flags = decl->flags;
    uint16_t unit = (uint16_t)(flags & WN_BLOB_DECL_UNIT_MASK);
    uint16_t extra = (uint16_t)(flags & ~WN_BLOB_DECL_FLAG_MASK);

    if (property == 0u || property >= WN_BLOB_PROP_COUNT) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "declaration %u has unknown property %u", index,
                         (unsigned)property);
    }
    if (extra != 0u) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "declaration %u has reserved flags 0x%x", index,
                         (unsigned)extra);
    }
    /* Blob v10: the token bit and the id travel together, and the id must name
     * a row of the TOKENS table. 0 means "compile-time value only". */
    if (((flags & WN_BLOB_DECL_TOKEN) != 0u) != (decl->token_id != 0u)) {
        return wn_blob_fail(WN_BLOB_ERROR_DECL_TOKEN, origin,
                            "declaration %u has token flag/id mismatch (flags "
                            "0x%x, id %u)", index, (unsigned)flags,
                            decl->token_id);
    }
    if (decl->token_id > token_count) {
        return wn_blob_fail(WN_BLOB_ERROR_DECL_TOKEN, origin,
                            "declaration %u references token %u (count %u)", index,
                            decl->token_id, token_count);
    }
    if ((flags & WN_BLOB_DECL_AUTO) != 0u && !prop_allows_auto(property)) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "declaration %u (property %u) carries AUTO", index,
                         (unsigned)property);
    }
    if ((flags & WN_BLOB_DECL_NORMAL) != 0u && property != WN_BLOB_PROP_LINE_HEIGHT) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "declaration %u (property %u) carries NORMAL", index,
                         (unsigned)property);
    }
    if ((flags & WN_BLOB_DECL_CURRENT_COLOR) != 0u && !prop_allows_current_color(property)) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "declaration %u (property %u) carries CURRENT_COLOR", index,
                         (unsigned)property);
    }

    if (prop_is_color(property)) {
        if (unit != 0u || (flags & (WN_BLOB_DECL_AUTO | WN_BLOB_DECL_NORMAL)) != 0u ||
            decl->value_b != 0u) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (color property %u) has flags 0x%x", index,
                             (unsigned)property, (unsigned)flags);
        }
        return 1;
    }
    if (prop_is_enum(property)) {
        if (unit != 0u || (flags & (WN_BLOB_DECL_AUTO | WN_BLOB_DECL_NORMAL)) != 0u ||
            decl->value_a > enum_max(property) || decl->value_b != 0u) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (enum property %u) has value %u/0x%x", index,
                             (unsigned)property, decl->value_a, (unsigned)flags);
        }
        return 1;
    }
    if (prop_is_number(property)) {
        float value;
        if (unit != WN_BLOB_DECL_UNIT_NUMBER || decl->value_b != 0u) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (number property %u) has unit %u", index,
                             (unsigned)property, (unsigned)unit);
        }
        value = bits_to_float(decl->value_a);
        if (!float_bits_finite(decl->value_a)) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (property %u) is not finite", index,
                             (unsigned)property);
        }
        if (property == WN_BLOB_PROP_OPACITY && (value < 0.0f || value > 1.0f)) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u has opacity %.4f (expected 0..1)", index,
                             (double)value);
        }
        if (property != WN_BLOB_PROP_OPACITY && value < 0.0f) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (property %u) is negative", index,
                             (unsigned)property);
        }
        return 1;
    }
    if (property == WN_BLOB_PROP_FONT_WEIGHT) {
        int32_t weight = (int32_t)decl->value_a;
        if (unit != 0u || decl->value_b != 0u || weight < 100 || weight > 900) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u has font-weight %d (expected 100..900, "
                             "flags 0x%x)", index, (int)weight, (unsigned)flags);
        }
        return 1;
    }
    if (property == WN_BLOB_PROP_Z_INDEX) {
        if (unit != 0u || decl->value_b != 0u ||
            (int32_t)decl->value_a == INT32_MIN) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u has invalid z-index 0x%x flags 0x%x", index,
                             decl->value_a, (unsigned)flags);
        }
        return 1;
    }
    if (property == WN_BLOB_PROP_FONT_FAMILY) {
        if ((flags & (uint16_t)~(uint16_t)(WN_BLOB_DECL_IMPORTANT |
                                           WN_BLOB_DECL_TOKEN)) != 0u ||
            decl->value_b != 0u ||
            !pool_string_valid(pool, pool_size, decl->value_a)) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u has an invalid font-family offset %u",
                             index, decl->value_a);
        }
        return 1;
    }
    if (property == WN_BLOB_PROP_GRID_COLUMNS) {
        if ((flags & (uint16_t)~(uint16_t)(WN_BLOB_DECL_IMPORTANT |
                                           WN_BLOB_DECL_TOKEN)) != 0u ||
            decl->value_a != 1u ||
            !float_bits_finite(decl->value_b) || bits_to_float(decl->value_b) < 0.0f) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u has invalid grid columns %u/%u", index,
                             decl->value_a, decl->value_b);
        }
        return 1;
    }
    if (property == WN_BLOB_PROP_SHADOW_OFFSET || property == WN_BLOB_PROP_SHADOW_SHAPE) {
        if ((flags & (uint16_t)~(uint16_t)(WN_BLOB_DECL_IMPORTANT |
                                           WN_BLOB_DECL_TOKEN)) != 0u ||
            !float_bits_finite(decl->value_a) || !float_bits_finite(decl->value_b)) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u has invalid shadow values", index);
        }
        return 1;
    }
    if (prop_is_length(property)) {
        if (property == WN_BLOB_PROP_LINE_HEIGHT) {
            if (unit == WN_BLOB_DECL_UNIT_NUMBER) {
                return float_bits_finite(decl->value_a) ||
                       wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                                 "declaration %u line-height is not finite", index);
            }
            if ((flags & WN_BLOB_DECL_NORMAL) != 0u) {
                return 1;
            }
        } else if (unit == WN_BLOB_DECL_UNIT_NUMBER) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (property %u) uses the NUMBER unit", index,
                             (unsigned)property);
        }
        if (unit > WN_BLOB_DECL_UNIT_PCT) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (property %u) has unit %u", index,
                             (unsigned)property, (unsigned)unit);
        }
        if (decl->value_b != 0u) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "declaration %u (property %u) has a second value", index,
                             (unsigned)property);
        }
        return float_bits_finite(decl->value_a) ||
               wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "declaration %u (property %u) is not finite", index,
                         (unsigned)property);
    }
    return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                     "declaration %u has unsupported property %u", index,
                     (unsigned)property);
}

/* ---- section loading ----------------------------------------------------- */

static int load_classes(const unsigned char *data, const WnBlobSection *section,
                        uint32_t size, const char *pool, uint32_t pool_size,
                        WnBlobClassTable *out, const char *origin)
{
    const WnBlobClass *records;
    uint32_t count;
    uint32_t i;

    if (size % (uint32_t)sizeof(WnBlobClass) != 0u) {
        return wn_blob_fail(WN_BLOB_ERROR_CLASSES, origin,
                         "CLASSES size %u is not a multiple of %u", size,
                         (unsigned)sizeof(WnBlobClass));
    }
    count = size / (uint32_t)sizeof(WnBlobClass);
    if (count > WN_BLOB_MAX_CLASSES) {
        return wn_blob_fail(WN_BLOB_ERROR_CLASSES, origin,
                         "document declares %u classes (max %u)", count,
                         (unsigned)WN_BLOB_MAX_CLASSES);
    }
    records = (const WnBlobClass *)(data + section->offset);
    for (i = 0; i < count; ++i) {
        const char *name = pool_string(pool, pool_size, records[i].name);
        if (records[i].class_id != i + 1u) {
            return wn_blob_fail(WN_BLOB_ERROR_CLASSES, origin,
                             "class %u has id %u (expected %u)", i,
                             records[i].class_id, i + 1u);
        }
        if (name == NULL || name[0] == '\0') {
            return wn_blob_fail(WN_BLOB_ERROR_CLASSES, origin,
                             "class %u has an empty or invalid name offset %u", i,
                             records[i].name);
        }
        if (i > 0u) {
            const char *previous =
                pool_string(pool, pool_size, records[i - 1u].name);
            if (previous == NULL || strcmp(previous, name) >= 0) {
                return wn_blob_fail(WN_BLOB_ERROR_CLASSES, origin,
                                 "CLASSES is not sorted by name at class %u ('%s')",
                                 i, name);
            }
        }
    }
    out->classes = records;
    out->class_count = count;
    out->class_section_size = size;
    return 1;
}

static int load_rules(const unsigned char *data, const WnBlobSection *section,
                      uint32_t size, uint32_t class_count, uint32_t token_count,
                      const char *pool, uint32_t pool_size, WnBlobClassTable *out,
                      const char *origin)
{
    const WnBlobRulesHeader *header;
    const WnBlobRule *rules;
    const WnBlobRuleDecl *decls;
    uint32_t rule_count;
    uint32_t decl_count;
    uint32_t i;

    if (size < (uint32_t)sizeof(WnBlobRulesHeader)) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "RULES size %u is smaller than the header", size);
    }
    header = (const WnBlobRulesHeader *)(data + section->offset);
    rule_count = header->rule_count;
    decl_count = header->decl_count;
    if (header->reserved[0] != 0u || header->reserved[1] != 0u) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "RULES header has non-zero reserved fields");
    }
    if (rule_count > 0u && class_count == 0u) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "RULES is present without CLASSES");
    }
    if ((uint64_t)sizeof(WnBlobRulesHeader) +
            (uint64_t)rule_count * sizeof(WnBlobRule) +
            (uint64_t)decl_count * sizeof(WnBlobRuleDecl) != size) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "RULES counts %u rules / %u declarations do not match size %u",
                         rule_count, decl_count, size);
    }
    rules = (const WnBlobRule *)(data + section->offset + sizeof(WnBlobRulesHeader));
    decls = (const WnBlobRuleDecl *)(rules + rule_count);
    for (i = 0; i < rule_count; ++i) {
        const WnBlobRule *rule = &rules[i];
        if (rule->class_id == 0u || rule->class_id > class_count) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "rule %u references class %u (count %u)", i,
                             rule->class_id, class_count);
        }
        if (i > 0u && rule->class_id < rules[i - 1u].class_id) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "RULES is not sorted by class id at rule %u", i);
        }
        if (rule->decl_count == 0u ||
            rule->decl_offset > decl_count ||
            rule->decl_count > decl_count - rule->decl_offset) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "rule %u has an out-of-range declaration run "
                             "(offset %u, count %u, total %u)", i,
                             rule->decl_offset, (unsigned)rule->decl_count,
                             decl_count);
        }
        if ((rule->specificity & ~0x0FFFu) != 0u) {
            return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                             "rule %u has reserved specificity bits 0x%x", i,
                             (unsigned)rule->specificity);
        }
    }
    for (i = 0; i < decl_count; ++i) {
        if (!decl_valid(&decls[i], pool, pool_size, i, token_count, origin)) {
            return 0;
        }
    }
    out->rules = rules;
    out->rule_count = rule_count;
    out->decls = decls;
    out->decl_count = decl_count;
    out->rules_section_size = size;
    return 1;
}

static int load_tokens(const unsigned char *data, const WnBlobSection *section,
                       uint32_t size, const char *pool, uint32_t pool_size,
                       WnBlobClassTable *out, const char *origin)
{
    const WnBlobToken *records;
    uint32_t count;
    uint32_t i;

    if (size % (uint32_t)sizeof(WnBlobToken) != 0u) {
        return wn_blob_fail(WN_BLOB_ERROR_TOKENS, origin,
                         "TOKENS size %u is not a multiple of %u", size,
                         (unsigned)sizeof(WnBlobToken));
    }
    count = size / (uint32_t)sizeof(WnBlobToken);
    if (count > WN_BLOB_MAX_TOKENS) {
        return wn_blob_fail(WN_BLOB_ERROR_TOKENS, origin,
                         "document declares %u tokens (max %u)", count,
                         (unsigned)WN_BLOB_MAX_TOKENS);
    }
    records = (const WnBlobToken *)(data + section->offset);
    for (i = 0; i < count; ++i) {
        const char *name = pool_string(pool, pool_size, records[i].name);
        const char *value = pool_string(pool, pool_size, records[i].value);
        if (name == NULL || strncmp(name, "--", 2) != 0 || name[2] == '\0') {
            return wn_blob_fail(WN_BLOB_ERROR_TOKENS, origin,
                             "token %u has an invalid name offset %u", i,
                             records[i].name);
        }
        if (value == NULL || value[0] == '\0') {
            return wn_blob_fail(WN_BLOB_ERROR_TOKENS, origin,
                             "token %u has an empty or invalid value offset %u", i,
                             records[i].value);
        }
        if (i > 0u) {
            const char *previous = pool_string(pool, pool_size, records[i - 1u].name);
            if (previous == NULL || strcmp(previous, name) >= 0) {
                return wn_blob_fail(WN_BLOB_ERROR_TOKENS, origin,
                                 "TOKENS is not sorted by name at token %u ('%s')", i,
                                 name);
            }
        }
    }
    out->tokens = records;
    out->token_count = count;
    out->token_section_size = size;
    return 1;
}

static int check_node_masks(const WnBlobNode *nodes, uint32_t node_count,
                            uint32_t class_count, const char *origin)
{
    uint32_t i;
    for (i = 0; i < node_count; ++i) {
        uint32_t word;
        for (word = 0; word < WN_BLOB_CLASS_MASK_WORDS; ++word) {
            uint32_t value = nodes[i].class_mask[word];
            if (value == 0u) {
                continue;
            }
            if (class_count == 0u ||
                word * 32u >= class_count ||
                (word * 32u + 32u > class_count &&
                 (value >> (class_count - word * 32u)) != 0u)) {
                return wn_blob_fail(WN_BLOB_ERROR_NODE_MASK, origin,
                                 "node %u class mask word %u (0x%08x) references a "
                                 "class outside the %u declared", i, word, value,
                                 class_count);
            }
        }
    }
    return 1;
}

int wn_blob_load_class_table(wn_document *document, const unsigned char *data,
                             const WnBlobHeader *header, const WnBlobSection *sections,
                             const WnBlobNode *nodes, const char *pool,
                             uint32_t pool_size, const char *origin)
{
    const WnBlobSection *classes_section = NULL;
    const WnBlobSection *rules_section = NULL;
    const WnBlobSection *tokens_section = NULL;
    uint32_t classes_size = 0;
    uint32_t rules_size = 0;
    uint32_t tokens_size = 0;
    WnBlobClassTable table;
    int found;

    memset(&table, 0, sizeof(table));
    table.strings = pool;
    table.strings_size = pool_size;

    found = class_section(sections, header->section_count, WN_BLOB_SECTION_CLASSES,
                          header->file_size, &classes_section, &classes_size);
    if (found < 0) {
        return wn_blob_fail(WN_BLOB_ERROR_CLASSES, origin,
                         "CLASSES section is outside the file");
    }
    if (found > 0 && !load_classes(data, classes_section, classes_size, pool, pool_size,
                                   &table, origin)) {
        return 0;
    }
    /* Blob v10: TOKENS is loaded before RULES so a declaration's token id can
     * be range-checked in the same pass. The on-disk section order is
     * unchanged (CLASSES, RULES, TOKENS). */
    found = class_section(sections, header->section_count, WN_BLOB_SECTION_TOKENS,
                          header->file_size, &tokens_section, &tokens_size);
    if (found < 0) {
        return wn_blob_fail(WN_BLOB_ERROR_TOKENS, origin,
                         "TOKENS section is outside the file");
    }
    if (found > 0 && !load_tokens(data, tokens_section, tokens_size, pool, pool_size,
                                  &table, origin)) {
        return 0;
    }
    found = class_section(sections, header->section_count, WN_BLOB_SECTION_RULES,
                          header->file_size, &rules_section, &rules_size);
    if (found < 0) {
        return wn_blob_fail(WN_BLOB_ERROR_RULES, origin,
                         "RULES section is outside the file");
    }
    if (found > 0 && !load_rules(data, rules_section, rules_size, table.class_count,
                                 table.token_count, pool, pool_size, &table, origin)) {
        return 0;
    }
    if (!check_node_masks(nodes, header->node_count, table.class_count, origin)) {
        return 0;
    }
    document->classes = table.classes;
    document->class_count = (int)table.class_count;
    document->class_rules = table.rules;
    document->class_rule_count = (int)table.rule_count;
    document->class_decls = table.decls;
    document->class_decl_count = (int)table.decl_count;
    document->tokens = table.tokens;
    document->token_count = (int)table.token_count;
    document->strings = table.strings;
    document->strings_size = table.strings_size;
    document->class_section_size = table.class_section_size;
    document->rules_section_size = table.rules_section_size;
    document->token_section_size = table.token_section_size;
    return 1;
}

/* ---- read-only API ------------------------------------------------------- */

uint32_t wn_document_class_count(const wn_document *document)
{
    if (document == NULL || document->class_count < 0) {
        return 0;
    }
    return (uint32_t)document->class_count;
}

const char *wn_document_class_name(const wn_document *document, uint32_t class_id)
{
    if (document == NULL || document->classes == NULL || class_id == 0u) {
        return NULL;
    }
    if (class_id > (uint32_t)document->class_count) {
        return NULL;
    }
    return pool_string(document->strings, document->strings_size,
                       document->classes[class_id - 1u].name);
}

uint32_t wn_document_class_id(const wn_document *document, const char *name)
{
    uint32_t low;
    uint32_t high;
    if (document == NULL || document->classes == NULL || name == NULL || name[0] == '\0') {
        return 0;
    }
    low = 0u;
    high = (uint32_t)document->class_count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2u;
        const char *candidate =
            pool_string(document->strings, document->strings_size,
                        document->classes[mid].name);
        int order;
        if (candidate == NULL) {
            return 0;
        }
        order = strcmp(name, candidate);
        if (order == 0) {
            return mid + 1u;
        }
        if (order < 0) {
            high = mid;
        } else {
            low = mid + 1u;
        }
    }
    return 0;
}
